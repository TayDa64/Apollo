import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

import {
  computeStripeWebhookSignature,
  generateLicenseKey,
  isValidLicenseKeyFormat,
  verifyEntitlementToken,
} from "../src/crypto.ts";
import { handleRequest } from "../src/index.ts";
import { OFFLINE_GRACE_SECONDS } from "../src/license.ts";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WORKER_ROOT = path.resolve(__dirname, "..");

const TEST_WEBHOOK_SECRET = "whsec_unit_test_secret_not_real_0123456789";
const TEST_STRIPE_SECRET = "sk_test_unit_mock_not_real_0123456789";
const TEST_SIGNING_SECRET = "apollo_unit_test_signing_secret_32bytes_min_0123456789";
const BASE_TIME_SEC = 1797500000; // Deterministic epoch timestamp for offline/replay tests

/**
 * In-memory Cloudflare KVNamespace mock.
 */
class MockKVNamespace {
  constructor() {
    this.store = new Map();
  }

  async get(key) {
    return this.store.has(key) ? this.store.get(key) : null;
  }

  async put(key, value) {
    this.store.set(key, String(value));
  }

  async delete(key) {
    this.store.delete(key);
  }
}

/**
 * In-memory Cloudflare R2Bucket mock supporting head(), get(), streaming ReadableStream bodies,
 * httpMetadata, httpEtag, and byte Range slices.
 */
class MockR2Bucket {
  constructor() {
    this.objects = new Map();
  }

  seed(key, data, contentType = "application/octet-stream") {
    const bytes =
      typeof data === "string"
        ? new TextEncoder().encode(data)
        : data instanceof Uint8Array
          ? data
          : new Uint8Array(data);
    this.objects.set(key, {
      key,
      bytes,
      contentType,
      etag: `etag-${key}-${bytes.byteLength}`,
    });
  }

  #makeMetadata(entry, range) {
    return {
      key: entry.key,
      size: entry.bytes.byteLength,
      etag: entry.etag,
      httpEtag: `"${entry.etag}"`,
      range,
      writeHttpMetadata(headers) {
        if (entry.contentType) {
          headers.set("Content-Type", entry.contentType);
        }
      },
    };
  }

  async head(key) {
    const entry = this.objects.get(key);
    if (!entry) {
      return null;
    }
    return this.#makeMetadata(entry, undefined);
  }

  async get(key, options = {}) {
    const entry = this.objects.get(key);
    if (!entry) {
      return null;
    }

    let slice = entry.bytes;
    let resolvedRange;

    if (options && options.range && typeof options.range === "object") {
      const r = options.range;
      if (typeof r.offset === "number") {
        const end = typeof r.length === "number" ? r.offset + r.length : entry.bytes.byteLength;
        slice = entry.bytes.subarray(r.offset, Math.min(end, entry.bytes.byteLength));
        resolvedRange = { offset: r.offset, length: slice.byteLength };
      } else if (typeof r.suffix === "number") {
        const start = Math.max(0, entry.bytes.byteLength - r.suffix);
        slice = entry.bytes.subarray(start);
        resolvedRange = { offset: start, length: slice.byteLength };
      }
    }

    const meta = this.#makeMetadata(entry, resolvedRange);
    return {
      ...meta,
      body: new ReadableStream({
        start(controller) {
          controller.enqueue(slice);
          controller.close();
        },
      }),
      async text() {
        return new TextDecoder().decode(slice);
      },
      async json() {
        return JSON.parse(new TextDecoder().decode(slice));
      },
      async arrayBuffer() {
        return slice.buffer.slice(slice.byteOffset, slice.byteOffset + slice.byteLength);
      },
    };
  }
}

function createTestEnv(overrides = {}) {
  return {
    APOLLO_LICENSES: new MockKVNamespace(),
    APOLLO_DOWNLOADS: new MockR2Bucket(),
    ENVIRONMENT: "sandbox",
    SITE_ORIGIN: "https://likulabs-apollo.pages.dev",
    ALLOWED_ORIGINS: "https://likulabs-apollo.pages.dev,https://apollo.likulabs.cloud",
    ENABLE_AUTOMATIC_TAX: "false",
    STRIPE_PRODUCT_ID: "prod_VpSZxbrPOmAjHA",
    STRIPE_PRICE_PRO_MONTHLY: "price_1UnnerRV6rqYeqQEZ7Mk8DPT",
    STRIPE_PRICE_PRO_ANNUAL: "price_1UnnerRV6rqYeqQEI1KciYnV",
    STRIPE_PRICE_FOUNDER_LIFETIME: "price_1UnnerRV6rqYeqQEGhZSJJKa",
    MODEL_PACK_OBJECT_KEY: "Apollo-Offline-Models-v1.0.0.zip",
    MODEL_PACK_MANIFEST_KEY: "model_pack_manifest.json",
    SPONSOR_FEED_OBJECT_KEY: "sponsor_feed_v1.json",
    STRIPE_SECRET_KEY: TEST_STRIPE_SECRET,
    STRIPE_WEBHOOK_SECRET: TEST_WEBHOOK_SECRET,
    LICENSE_SIGNING_SECRET: TEST_SIGNING_SECRET,
    ...overrides,
  };
}

function makeRequest(pathname, init = {}) {
  return new Request(`https://apollo-license-api.liku408.workers.dev${pathname}`, init);
}

async function sendSignedWebhook(env, eventObj, options = {}) {
  const nowSec = options.nowEpochSec ?? BASE_TIME_SEC;
  const sigTimestamp = options.sigTimestamp ?? nowSec;
  const rawBody = JSON.stringify(eventObj);
  const sigSecret = options.secret ?? TEST_WEBHOOK_SECRET;
  const signatureHeader =
    options.signatureHeader !== undefined
      ? options.signatureHeader
      : await computeStripeWebhookSignature(rawBody, sigSecret, sigTimestamp);

  const headers = new Headers({ "Content-Type": "application/json" });
  if (signatureHeader !== null) {
    headers.set("Stripe-Signature", signatureHeader);
  }

  return handleRequest(
    makeRequest("/webhooks/stripe", { method: "POST", headers, body: rawBody }),
    env,
    undefined,
    { nowEpochSec: nowSec },
  );
}

test("G23B-01.1: GET /health and strict CORS middleware", async () => {
  const env = createTestEnv();

  const res = await handleRequest(
    makeRequest("/health", {
      method: "GET",
      headers: { Origin: "https://likulabs-apollo.pages.dev" },
    }),
    env,
  );
  assert.equal(res.status, 200);
  assert.equal(res.headers.get("Access-Control-Allow-Origin"), "https://likulabs-apollo.pages.dev");
  assert.equal(res.headers.get("Vary"), "Origin");
  const body = await res.json();
  assert.deepEqual(body, {
    ok: true,
    service: "apollo-license-api",
    version: "1.0.0",
    mode: "sandbox",
  });

  // Allowed production custom domain & localhost origins
  for (const origin of [
    "https://apollo.likulabs.cloud",
    "https://apollo.likulabs.com",
    "https://likulabs.com",
    "https://www.likulabs.com",
    "http://localhost:5173",
    "http://127.0.0.1:8787",
  ]) {
    const preflight = await handleRequest(
      makeRequest("/v1/license/activate", { method: "OPTIONS", headers: { Origin: origin } }),
      env,
    );
    assert.equal(preflight.status, 204, `Expected 204 preflight for ${origin}`);
    assert.equal(preflight.headers.get("Access-Control-Allow-Origin"), origin);
  }

  // Disallowed spoofed origins must be blocked cleanly
  for (const badOrigin of [
    "https://evil.example.com",
    "https://likulabs-apollo.pages.dev.evil.com",
    "http://localhost.evil.com:3000",
  ]) {
    const preflight = await handleRequest(
      makeRequest("/v1/checkout/session", { method: "OPTIONS", headers: { Origin: badOrigin } }),
      env,
    );
    assert.equal(preflight.status, 403, `Expected 403 preflight for ${badOrigin}`);
    assert.equal(preflight.headers.get("Access-Control-Allow-Origin"), null);

    const getRes = await handleRequest(
      makeRequest("/health", { method: "GET", headers: { Origin: badOrigin } }),
      env,
    );
    assert.equal(getRes.status, 200);
    assert.equal(getRes.headers.get("Access-Control-Allow-Origin"), null);
  }
});

test("G23B-01.2: POST /v1/checkout/session maps sandbox prices & gates automatic_tax cleanly", async () => {
  const capturedCalls = [];
  const mockFetch = async (url, init) => {
    capturedCalls.push({ url, method: init.method, body: new URLSearchParams(init.body) });
    return new Response(
      JSON.stringify({
        id: `cs_test_${capturedCalls.length}`,
        url: `https://checkout.stripe.com/c/pay/cs_test_${capturedCalls.length}`,
      }),
      { status: 200, headers: { "Content-Type": "application/json" } },
    );
  };

  // Sandbox default: ENABLE_AUTOMATIC_TAX = "false"
  const envSandbox = createTestEnv({ ENABLE_AUTOMATIC_TAX: "false" });
  const monthlyRes = await handleRequest(
    makeRequest("/v1/checkout/session", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ plan: "apollo_pro_monthly", email: "Producer@LikuLabs.cloud" }),
    }),
    envSandbox,
    undefined,
    { fetchImpl: mockFetch },
  );
  assert.equal(monthlyRes.status, 200);
  const monthlyJson = await monthlyRes.json();
  assert.equal(monthlyJson.ok, true);
  assert.equal(monthlyJson.mode, "subscription");
  assert.equal(monthlyJson.automatic_tax_enabled, false);
  assert.equal(capturedCalls[0].url, "https://api.stripe.com/v1/checkout/sessions");
  assert.equal(capturedCalls[0].body.get("mode"), "subscription");
  assert.equal(capturedCalls[0].body.get("line_items[0][price]"), "price_1UnnerRV6rqYeqQEZ7Mk8DPT");
  assert.equal(
    capturedCalls[0].body.get("success_url"),
    "https://likulabs-apollo.pages.dev/success.html?session_id={CHECKOUT_SESSION_ID}",
  );
  assert.equal(capturedCalls[0].body.get("cancel_url"), "https://likulabs-apollo.pages.dev/#pricing");
  assert.equal(capturedCalls[0].body.get("customer_email"), "producer@likulabs.cloud");
  assert.equal(capturedCalls[0].body.get("automatic_tax[enabled]"), null);

  // Founder's Holiday Lifetime with live automatic_tax enabled & apollo.likulabs.com SITE_ORIGIN
  const envLive = createTestEnv({
    ENVIRONMENT: "production",
    ENABLE_AUTOMATIC_TAX: "true",
    SITE_ORIGIN: "https://apollo.likulabs.com",
  });
  const founderRes = await handleRequest(
    makeRequest("/v1/checkout/session", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ plan: "apollo_founder_lifetime" }),
    }),
    envLive,
    undefined,
    { fetchImpl: mockFetch },
  );
  assert.equal(founderRes.status, 200);
  const founderJson = await founderRes.json();
  assert.equal(founderJson.mode, "payment");
  assert.equal(founderJson.automatic_tax_enabled, true);
  assert.equal(capturedCalls[1].body.get("mode"), "payment");
  assert.equal(capturedCalls[1].body.get("line_items[0][price]"), "price_1UnnerRV6rqYeqQEGhZSJJKa");
  assert.equal(capturedCalls[1].body.get("customer_creation"), "always");
  assert.equal(capturedCalls[1].body.get("automatic_tax[enabled]"), "true");
  assert.equal(
    capturedCalls[1].body.get("success_url"),
    "https://apollo.likulabs.com/success.html?session_id={CHECKOUT_SESSION_ID}",
  );
  assert.equal(capturedCalls[1].body.get("cancel_url"), "https://apollo.likulabs.com/#pricing");

  // Annual price mapping
  const annualRes = await handleRequest(
    makeRequest("/v1/checkout/session", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ plan: "apollo_pro_annual" }),
    }),
    envSandbox,
    undefined,
    { fetchImpl: mockFetch },
  );
  assert.equal(annualRes.status, 200);
  assert.equal(capturedCalls[2].body.get("line_items[0][price]"), "price_1UnnerRV6rqYeqQEI1KciYnV");

  // Unknown plan rejected with 400
  const invalidRes = await handleRequest(
    makeRequest("/v1/checkout/session", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ plan: "apollo_unknown_tier" }),
    }),
    envSandbox,
    undefined,
    { fetchImpl: mockFetch },
  );
  assert.equal(invalidRes.status, 400);
});

test("G23B-01.3: Stripe webhook HMAC validation, replay guard (<=300s), and event idempotency", async () => {
  const env = createTestEnv();

  const checkoutEvent = {
    id: "evt_pro_monthly_001",
    type: "checkout.session.completed",
    data: {
      object: {
        id: "cs_test_monthly_001",
        mode: "subscription",
        customer: "cus_monthly_001",
        subscription: "sub_monthly_001",
        customer_details: { email: "beatmaker@example.com" },
        metadata: { apollo_plan: "apollo_pro_monthly" },
      },
    },
  };

  // Pending lookup before webhook completes returns 202
  const pendingRes = await handleRequest(
    makeRequest("/v1/checkout/result?session_id=cs_test_monthly_001"),
    env,
  );
  assert.equal(pendingRes.status, 202);
  assert.equal((await pendingRes.json()).pending, true);

  // Missing signature header -> 400
  const missingSig = await sendSignedWebhook(env, checkoutEvent, { signatureHeader: null });
  assert.equal(missingSig.status, 400);

  // Wrong secret -> 400 signature_mismatch
  const wrongSecret = await sendSignedWebhook(env, checkoutEvent, { secret: "whsec_wrong_secret" });
  assert.equal(wrongSecret.status, 400);
  assert.equal((await wrongSecret.json()).reason, "signature_mismatch");

  // Expired timestamp (301s old) -> 400 timestamp_out_of_tolerance
  const expiredRes = await sendSignedWebhook(env, checkoutEvent, {
    nowEpochSec: BASE_TIME_SEC,
    sigTimestamp: BASE_TIME_SEC - 301,
  });
  assert.equal(expiredRes.status, 400);
  assert.equal((await expiredRes.json()).reason, "timestamp_out_of_tolerance");

  // Future timestamp (301s ahead) -> 400 timestamp_out_of_tolerance
  const futureRes = await sendSignedWebhook(env, checkoutEvent, {
    nowEpochSec: BASE_TIME_SEC,
    sigTimestamp: BASE_TIME_SEC + 301,
  });
  assert.equal(futureRes.status, 400);
  assert.equal((await futureRes.json()).reason, "timestamp_out_of_tolerance");

  // Valid signature -> 200 and mints APOLLO-PRO-... key
  const validRes = await sendSignedWebhook(env, checkoutEvent);
  assert.equal(validRes.status, 200);
  const validJson = await validRes.json();
  assert.equal(validJson.ok, true);
  assert.equal(validJson.duplicate, false);
  assert.equal(validJson.action, "license_minted");

  // Checkout result lookup returns minted Pro key
  const resultRes = await handleRequest(
    makeRequest("/v1/checkout/result?session_id=cs_test_monthly_001"),
    env,
  );
  assert.equal(resultRes.status, 200);
  const resultJson = await resultRes.json();
  assert.equal(resultJson.ok, true);
  assert.match(resultJson.license_key, /^APOLLO-PRO-[0-9A-HJ-NP-TV-Z]{4}-[0-9A-HJ-NP-TV-Z]{4}-[0-9A-HJ-NP-TV-Z]{4}$/);
  assert.equal(resultJson.plan_tier, "pro");
  assert.equal(resultJson.billing_type, "monthly");
  assert.equal(resultJson.max_devices, 3);
  assert.equal(resultJson.excludes_api_credits, true);
  assert.equal(resultJson.customer_portal_available, true);
  assert.equal(resultJson.email_masked, "be***@example.com");

  // Re-sending exact same webhook event.id must be idempotent and keep the same key
  const dupRes = await sendSignedWebhook(env, checkoutEvent);
  assert.equal(dupRes.status, 200);
  const dupJson = await dupRes.json();
  assert.equal(dupJson.duplicate, true);

  const resultAfterDup = await (
    await handleRequest(makeRequest("/v1/checkout/result?session_id=cs_test_monthly_001"), env)
  ).json();
  assert.equal(resultAfterDup.license_key, resultJson.license_key);

  // Verify Crockford key entropy format across 50 generated keys (zero I/L/O/U)
  const seen = new Set();
  for (let i = 0; i < 50; i += 1) {
    const k = generateLicenseKey(i % 2 === 0 ? "PRO" : "FND");
    assert.equal(isValidLicenseKeyFormat(k), true);
    assert.equal(/[ILOU]/.test(k.slice(11)), false, `Ambiguous char in ${k}`);
    seen.add(k);
  }
  assert.equal(seen.size, 50);
});

test("G23B-01.4: Founder Lifetime minting, Billing Portal, and charge.refunded revocation", async () => {
  const env = createTestEnv();

  const founderEvent = {
    id: "evt_founder_001",
    type: "checkout.session.completed",
    data: {
      object: {
        id: "cs_test_founder_001",
        mode: "payment",
        customer: "cus_founder_001",
        payment_intent: "pi_founder_001",
        customer_details: { email: "founder@example.com" },
        metadata: { apollo_plan: "apollo_founder_lifetime" },
      },
    },
  };

  const mintRes = await sendSignedWebhook(env, founderEvent);
  assert.equal(mintRes.status, 200);

  const checkoutResult = await (
    await handleRequest(makeRequest("/v1/checkout/result?session_id=cs_test_founder_001"), env)
  ).json();
  assert.match(checkoutResult.license_key, /^APOLLO-FND-[0-9A-HJ-NP-TV-Z]{4}-[0-9A-HJ-NP-TV-Z]{4}-[0-9A-HJ-NP-TV-Z]{4}$/);
  assert.equal(checkoutResult.plan_tier, "pro");
  assert.equal(checkoutResult.billing_type, "lifetime_v1");
  assert.equal(checkoutResult.excludes_api_credits, true);
  assert.equal(checkoutResult.customer_portal_available, true);

  // Billing portal creation (also verifies open-redirect guard on return_url)
  let capturedPortalBody = null;
  const portalRes = await handleRequest(
    makeRequest("/v1/billing/portal", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        license_key: checkoutResult.license_key,
        return_url: "https://phishing.example.com/steal",
      }),
    }),
    env,
    undefined,
    {
      fetchImpl: async (_url, init) => {
        capturedPortalBody = new URLSearchParams(init.body);
        return new Response(
          JSON.stringify({ id: "bps_123", url: "https://billing.stripe.com/p/session/bps_123" }),
          { status: 200, headers: { "Content-Type": "application/json" } },
        );
      },
    },
  );
  assert.equal(portalRes.status, 200);
  const portalJson = await portalRes.json();
  assert.equal(portalJson.url, "https://billing.stripe.com/p/session/bps_123");
  assert.equal(capturedPortalBody.get("customer"), "cus_founder_001");
  assert.equal(
    capturedPortalBody.get("return_url"),
    "https://likulabs-apollo.pages.dev/support.html",
  );

  // Billing portal accepts https://apollo.likulabs.com return_url via default allowlist
  let capturedComPortalBody = null;
  const comPortalRes = await handleRequest(
    makeRequest("/v1/billing/portal", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        license_key: checkoutResult.license_key,
        return_url: "https://apollo.likulabs.com/support.html",
      }),
    }),
    env,
    undefined,
    {
      fetchImpl: async (_url, init) => {
        capturedComPortalBody = new URLSearchParams(init.body);
        return new Response(
          JSON.stringify({ id: "bps_124", url: "https://billing.stripe.com/p/session/bps_124" }),
          { status: 200, headers: { "Content-Type": "application/json" } },
        );
      },
    },
  );
  assert.equal(comPortalRes.status, 200);
  assert.equal(
    capturedComPortalBody.get("return_url"),
    "https://apollo.likulabs.com/support.html",
  );

  // Activate Founder license on a PC
  const actRes = await handleRequest(
    makeRequest("/v1/license/activate", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        license_key: checkoutResult.license_key,
        machine_id: "win11-studio-rig-01",
        app_version: "1.0.0",
      }),
    }),
    env,
    undefined,
    { nowEpochSec: BASE_TIME_SEC },
  );
  assert.equal(actRes.status, 200);
  const actToken = await actRes.json();
  assert.equal(actToken.billing_type, "lifetime_v1");
  assert.equal(actToken.excludes_api_credits, true);
  assert.equal(actToken.sponsors_enabled, false);

  // Refund revokes the Founder's Lifetime license
  const refundRes = await sendSignedWebhook(env, {
    id: "evt_founder_refund_001",
    type: "charge.refunded",
    data: {
      object: {
        id: "ch_founder_001",
        payment_intent: "pi_founder_001",
        customer: "cus_founder_001",
        refunded: true,
      },
    },
  });
  assert.equal(refundRes.status, 200);

  const verifyAfterRefund = await handleRequest(
    makeRequest("/v1/license/verify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        license_key: checkoutResult.license_key,
        machine_id: "win11-studio-rig-01",
      }),
    }),
    env,
    undefined,
    { nowEpochSec: BASE_TIME_SEC + 60 },
  );
  assert.equal(verifyAfterRefund.status, 403);
  assert.equal((await verifyAfterRefund.json()).error, "revoked");
});

test("G23B-01.5: Max-3-device enforcement, idempotent re-activation, deactivation, 30-day signed offline token & revocation", async () => {
  const env = createTestEnv();

  await sendSignedWebhook(env, {
    id: "evt_pro_annual_001",
    type: "checkout.session.completed",
    data: {
      object: {
        id: "cs_test_annual_001",
        mode: "subscription",
        customer: "cus_annual_001",
        subscription: "sub_annual_001",
        metadata: { apollo_plan: "apollo_pro_annual" },
      },
    },
  });

  const { license_key: key } = await (
    await handleRequest(makeRequest("/v1/checkout/result?session_id=cs_test_annual_001"), env)
  ).json();

  const activate = (machineId, nowEpochSec = BASE_TIME_SEC) =>
    handleRequest(
      makeRequest("/v1/license/activate", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ license_key: key, machine_id: machineId, app_version: "1.0.0" }),
      }),
      env,
      undefined,
      { nowEpochSec },
    );

  // Activate 3 distinct PCs
  const r1 = await activate("pc-alpha-0001");
  assert.equal(r1.status, 200);
  const t1 = await r1.json();
  assert.equal(t1.schema_version, 1);
  assert.equal(t1.contract, "entitlement_v1");
  assert.equal(t1.plan_tier, "pro");
  assert.equal(t1.billing_type, "annual");
  assert.equal(t1.active_devices, 1);
  assert.equal(t1.max_devices, 3);
  assert.equal(t1.issued_at, BASE_TIME_SEC);
  assert.equal(t1.offline_grace_until, BASE_TIME_SEC + OFFLINE_GRACE_SECONDS);

  // Cryptographically verify signed 30-day offline token
  assert.deepEqual(
    await verifyEntitlementToken(t1, TEST_SIGNING_SECRET, BASE_TIME_SEC + 29 * 86400),
    { valid: true, expired: false },
  );
  assert.equal(
    (await verifyEntitlementToken(t1, TEST_SIGNING_SECRET, BASE_TIME_SEC + OFFLINE_GRACE_SECONDS + 1))
      .expired,
    true,
  );
  assert.equal(
    (await verifyEntitlementToken({ ...t1, plan_tier: "studio" }, TEST_SIGNING_SECRET)).valid,
    false,
  );
  assert.equal(
    (await verifyEntitlementToken({ ...t1, offline_grace_until: t1.offline_grace_until + 1 }, TEST_SIGNING_SECRET))
      .valid,
    false,
  );
  assert.equal(
    (await verifyEntitlementToken(t1, "wrong_signing_secret")).valid,
    false,
  );

  assert.equal((await (await activate("pc-beta-0002")).json()).active_devices, 2);
  assert.equal((await (await activate("pc-gamma-0003")).json()).active_devices, 3);

  // Idempotent re-activation on already-bound PC must succeed and stay at 3/3
  const reAct = await activate("pc-beta-0002", BASE_TIME_SEC + 120);
  assert.equal(reAct.status, 200);
  assert.equal((await reAct.json()).active_devices, 3);

  // 4th distinct PC rejected with 409 and active_devices/max_devices counts
  const r4Blocked = await activate("pc-delta-0004");
  assert.equal(r4Blocked.status, 409);
  const blockedJson = await r4Blocked.json();
  assert.equal(blockedJson.error, "device_limit_reached");
  assert.equal(blockedJson.active_devices, 3);
  assert.equal(blockedJson.max_devices, 3);

  // Deactivate pc-alpha-0001 -> frees 1 slot -> pc-delta-0004 succeeds
  const deactRes = await handleRequest(
    makeRequest("/v1/license/deactivate", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ license_key: key, machine_id: "pc-alpha-0001" }),
    }),
    env,
  );
  assert.equal(deactRes.status, 200);
  const deactJson = await deactRes.json();
  assert.equal(deactJson.removed, true);
  assert.equal(deactJson.active_devices, 2);

  const r4Allowed = await activate("pc-delta-0004", BASE_TIME_SEC + 300);
  assert.equal(r4Allowed.status, 200);
  assert.equal((await r4Allowed.json()).active_devices, 3);

  // Deactivated PC cannot verify anymore
  const verifyUnbound = await handleRequest(
    makeRequest("/v1/license/verify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ license_key: key, machine_id: "pc-alpha-0001" }),
    }),
    env,
  );
  assert.equal(verifyUnbound.status, 403);
  assert.equal((await verifyUnbound.json()).error, "device_not_bound");

  // Bound PC refreshes 30-day offline grace window cleanly
  const refreshTime = BASE_TIME_SEC + 10 * 86400;
  const verifyBound = await handleRequest(
    makeRequest("/v1/license/verify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ license_key: key, machine_id: "pc-delta-0004" }),
    }),
    env,
    undefined,
    { nowEpochSec: refreshTime },
  );
  assert.equal(verifyBound.status, 200);
  const refreshedToken = await verifyBound.json();
  assert.equal(refreshedToken.issued_at, refreshTime);
  assert.equal(refreshedToken.offline_grace_until, refreshTime + OFFLINE_GRACE_SECONDS);
  assert.equal((await verifyEntitlementToken(refreshedToken, TEST_SIGNING_SECRET, refreshTime)).valid, true);

  // Subscription past_due -> 403 past_due; invoice.paid -> active again; deleted -> 403 revoked
  await sendSignedWebhook(env, {
    id: "evt_sub_past_due",
    type: "customer.subscription.updated",
    data: { object: { id: "sub_annual_001", customer: "cus_annual_001", status: "past_due" } },
  });
  const pastDueVerify = await handleRequest(
    makeRequest("/v1/license/verify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ license_key: key, machine_id: "pc-delta-0004" }),
    }),
    env,
  );
  assert.equal(pastDueVerify.status, 403);
  assert.equal((await pastDueVerify.json()).error, "past_due");

  await sendSignedWebhook(env, {
    id: "evt_invoice_paid",
    type: "invoice.paid",
    data: { object: { id: "in_001", subscription: "sub_annual_001", customer: "cus_annual_001" } },
  });
  const restoredVerify = await handleRequest(
    makeRequest("/v1/license/verify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ license_key: key, machine_id: "pc-delta-0004" }),
    }),
    env,
  );
  assert.equal(restoredVerify.status, 200);

  await sendSignedWebhook(env, {
    id: "evt_sub_deleted",
    type: "customer.subscription.deleted",
    data: { object: { id: "sub_annual_001", customer: "cus_annual_001", status: "canceled" } },
  });
  const revokedVerify = await handleRequest(
    makeRequest("/v1/license/verify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ license_key: key, machine_id: "pc-delta-0004" }),
    }),
    env,
  );
  assert.equal(revokedVerify.status, 403);
  assert.equal((await revokedVerify.json()).error, "revoked");
});

test("G23B-01.6: POST /v1/waitlist validation and KV storage", async () => {
  const env = createTestEnv();

  const studioRes = await handleRequest(
    makeRequest("/v1/waitlist", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ email: "Artist@Studio.FM", tier: "studio" }),
    }),
    env,
    undefined,
    { nowEpochSec: BASE_TIME_SEC },
  );
  assert.equal(studioRes.status, 200);
  const studioJson = await studioRes.json();
  assert.equal(studioJson.ok, true);
  assert.equal(studioJson.tier, "studio");
  assert.equal(studioJson.email, "artist@studio.fm");
  const storedStudio = JSON.parse(await env.APOLLO_LICENSES.get("waitlist:studio:artist@studio.fm"));
  assert.equal(storedStudio.tier, "studio");

  const devRes = await handleRequest(
    makeRequest("/v1/waitlist", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ email: "dev@likulabs.cloud", tier: "developer" }),
    }),
    env,
    undefined,
    { nowEpochSec: BASE_TIME_SEC },
  );
  assert.equal(devRes.status, 200);
  assert.notEqual(await env.APOLLO_LICENSES.get("waitlist:developer:dev@likulabs.cloud"), null);

  const badTier = await handleRequest(
    makeRequest("/v1/waitlist", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ email: "dev@likulabs.cloud", tier: "enterprise" }),
    }),
    env,
  );
  assert.equal(badTier.status, 400);

  const badEmail = await handleRequest(
    makeRequest("/v1/waitlist", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ email: "not-an-email", tier: "studio" }),
    }),
    env,
  );
  assert.equal(badEmail.status, 400);
});

test("G23B-01.7: R2 licensed model pack streaming, Range resumable downloads, and manifest guard", async () => {
  const env = createTestEnv();

  // Seed mock R2 with deterministic 100-byte model archive and manifest
  const archivePayload = "0123456789".repeat(10);
  env.APOLLO_DOWNLOADS.seed("Apollo-Offline-Models-v1.0.0.zip", archivePayload, "application/zip");
  env.APOLLO_DOWNLOADS.seed(
    "model_pack_manifest.json",
    JSON.stringify({ version: "1.0.0", files: [{ path: "gemma4.gguf", size: 100 }] }),
    "application/json",
  );

  // Mint an active license via webhook
  await sendSignedWebhook(env, {
    id: "evt_dl_001",
    type: "checkout.session.completed",
    data: {
      object: {
        id: "cs_test_dl_001",
        mode: "payment",
        customer: "cus_dl_001",
        payment_intent: "pi_dl_001",
        metadata: { apollo_plan: "apollo_founder_lifetime" },
      },
    },
  });
  const { license_key: validKey } = await (
    await handleRequest(makeRequest("/v1/checkout/result?session_id=cs_test_dl_001"), env)
  ).json();

  // Missing header -> 401
  const noKeyRes = await handleRequest(makeRequest("/v1/downloads/model-pack"), env);
  assert.equal(noKeyRes.status, 401);

  // Unknown key -> 403
  const badKeyRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: { "X-Apollo-License-Key": "APOLLO-PRO-AAAA-BBBB-CCCC" },
    }),
    env,
  );
  assert.equal(badKeyRes.status, 403);

  // HEAD request -> 200 with Accept-Ranges and total Content-Length
  const headRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      method: "HEAD",
      headers: { "X-Apollo-License-Key": validKey },
    }),
    env,
  );
  assert.equal(headRes.status, 200);
  assert.equal(headRes.headers.get("Accept-Ranges"), "bytes");
  assert.equal(headRes.headers.get("Content-Length"), "100");
  assert.equal(headRes.headers.get("Content-Type"), "application/zip");

  // Full GET -> 200 streaming exact payload
  const fullRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: { "X-Apollo-License-Key": validKey },
    }),
    env,
  );
  assert.equal(fullRes.status, 200);
  assert.equal(await fullRes.text(), archivePayload);

  // Explicit byte Range -> 206 Partial Content
  const rangeRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: {
        "X-Apollo-License-Key": validKey,
        Range: "bytes=10-29",
      },
    }),
    env,
  );
  assert.equal(rangeRes.status, 206);
  assert.equal(rangeRes.headers.get("Content-Range"), "bytes 10-29/100");
  assert.equal(rangeRes.headers.get("Content-Length"), "20");
  assert.equal(await rangeRes.text(), archivePayload.slice(10, 30));

  // Open-ended resumable Range -> 206 Partial Content to EOF
  const resumeRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: {
        "X-Apollo-License-Key": validKey,
        Range: "bytes=85-",
      },
    }),
    env,
  );
  assert.equal(resumeRes.status, 206);
  assert.equal(resumeRes.headers.get("Content-Range"), "bytes 85-99/100");
  assert.equal(await resumeRes.text(), archivePayload.slice(85));

  // Suffix Range -> last 12 bytes
  const suffixRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: {
        "X-Apollo-License-Key": validKey,
        Range: "bytes=-12",
      },
    }),
    env,
  );
  assert.equal(suffixRes.status, 206);
  assert.equal(suffixRes.headers.get("Content-Range"), "bytes 88-99/100");
  assert.equal(await suffixRes.text(), archivePayload.slice(-12));

  // Unsatisfiable Range -> 416
  const badRangeRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: {
        "X-Apollo-License-Key": validKey,
        Range: "bytes=500-600",
      },
    }),
    env,
  );
  assert.equal(badRangeRes.status, 416);
  assert.equal(badRangeRes.headers.get("Content-Range"), "bytes */100");

  // Manifest query (?manifest=1) -> 200 JSON from R2
  const manifestRes = await handleRequest(
    makeRequest("/v1/downloads/model-pack?manifest=1", {
      headers: { "X-Apollo-License-Key": validKey },
    }),
    env,
  );
  assert.equal(manifestRes.status, 200);
  const manifestJson = await manifestRes.json();
  assert.equal(manifestJson.version, "1.0.0");

  // Revoke via refund -> download blocked with 403 revoked
  await sendSignedWebhook(env, {
    id: "evt_dl_refund",
    type: "charge.refunded",
    data: { object: { id: "ch_dl", payment_intent: "pi_dl_001", refunded: true } },
  });
  const blockedAfterRefund = await handleRequest(
    makeRequest("/v1/downloads/model-pack", {
      headers: { "X-Apollo-License-Key": validKey },
    }),
    env,
  );
  assert.equal(blockedAfterRefund.status, 403);
  assert.equal((await blockedAfterRefund.json()).error, "revoked");
});

test("G23B-01.8: GET /v1/sponsor-feed matches SponsorFeedTypes.h contract (fallback + R2 override)", async () => {
  const env = createTestEnv();

  // Built-in fallback when R2 has no sponsor_feed_v1.json yet
  const fallbackRes = await handleRequest(makeRequest("/v1/sponsor-feed"), env);
  assert.equal(fallbackRes.status, 200);
  assert.equal(fallbackRes.headers.get("X-Apollo-Feed-Source"), "fallback");
  const feed = await fallbackRes.json();

  assert.equal(feed.schema_version, "sponsor_feed_v1");
  assert.ok(Array.isArray(feed.allowed_click_hosts) && feed.allowed_click_hosts.length > 0);
  assert.ok(feed.allowed_click_hosts.includes("apollo.likulabs.com"));
  assert.ok(Array.isArray(feed.slots) && feed.slots.length >= 7);

  const allowedDisclosure = new Set([
    "Sponsored",
    "Ad",
    "Paid Advertisement",
    "Sponsored - Apollo may earn a commission",
    "Apollo Studio",
  ]);
  const allowedNetworks = new Set(["direct", "carbon", "ethicalads", "house"]);

  for (const slot of feed.slots) {
    assert.ok(slot.id && slot.sponsor_name && slot.headline);
    assert.ok(allowedNetworks.has(slot.network), `Invalid network: ${slot.network}`);
    assert.equal(slot.creative_type, "native_card");
    assert.ok(allowedDisclosure.has(slot.disclosure_label), `Non-compliant label: ${slot.disclosure_label}`);
    assert.ok(slot.min_view_ms >= 1000, `min_view_ms below IAB floor: ${slot.min_view_ms}`);
    assert.ok(slot.rotation_seconds >= 30, `rotation_seconds below 30s floor: ${slot.rotation_seconds}`);
    assert.ok(slot.click_url.startsWith("https://"), `Unsafe click_url: ${slot.click_url}`);
    const host = new URL(slot.click_url).hostname.toLowerCase();
    const hostAllowed = feed.allowed_click_hosts.some(
      (allowed) => host === allowed || host.endsWith(`.${allowed}`),
    );
    assert.equal(hostAllowed, true, `Click host ${host} not in allowed_click_hosts`);
    // Ensure pure ASCII compatibility with JUCE fonts
    assert.equal(/[^\x20-\x7e]/.test(`${slot.headline} ${slot.body} ${slot.cta_label}`), false);
  }

  // R2 override takes precedence when valid sponsor_feed_v1.json is present
  const r2CustomFeed = {
    schema_version: "sponsor_feed_v1",
    feed_version: "1.1.0",
    publisher: "LikuLabs",
    allowed_click_hosts: ["likulabs-apollo.pages.dev"],
    slots: [
      {
        id: "r2_live_slot",
        network: "house",
        creative_type: "native_card",
        sponsor_name: "Apollo Pro",
        headline: "Live R2 Feed Card",
        body: "Served straight from Cloudflare R2 binding.",
        cta_label: "Upgrade ->",
        click_url: "https://likulabs-apollo.pages.dev/#pricing",
        disclosure_label: "Apollo Studio",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 24,
        weight: 100,
      },
    ],
  };
  env.APOLLO_DOWNLOADS.seed("sponsor_feed_v1.json", JSON.stringify(r2CustomFeed), "application/json");

  const r2Res = await handleRequest(makeRequest("/v1/sponsor-feed"), env);
  assert.equal(r2Res.status, 200);
  assert.equal(r2Res.headers.get("X-Apollo-Feed-Source"), "r2");
  const r2Json = await r2Res.json();
  assert.equal(r2Json.slots[0].id, "r2_live_slot");
});

test("G23B-01.9: wrangler.jsonc locks exact Cloudflare/Stripe resource IDs with ZERO committed secrets", () => {
  const raw = readFileSync(path.join(WORKER_ROOT, "wrangler.jsonc"), "utf8");

  // Guard against accidental secret leaks anywhere in wrangler.jsonc
  assert.equal(/sk_live_|sk_test_|whsec_|rk_live_|rk_test_/.test(raw), false);

  // Strip // line comments (outside string literals) and parse JSON
  const stripped = raw
    .split(/\r?\n/)
    .filter((line) => !line.trimStart().startsWith("//"))
    .join("\n");
  const cfg = JSON.parse(stripped);

  assert.equal(cfg.name, "apollo-license-api");
  assert.equal(cfg.account_id, "0432c91c8a84c15d48ae6cecb37b00ca");
  assert.equal(cfg.main, "src/index.ts");
  assert.equal(cfg.observability.enabled, true);
  assert.equal(cfg.observability.logs.enabled, true);
  assert.equal(cfg.observability.traces.enabled, true);

  assert.deepEqual(cfg.kv_namespaces, [
    { binding: "APOLLO_LICENSES", id: "bf057c854c194d1897bdf0eb9c9d2713" },
  ]);
  assert.deepEqual(cfg.r2_buckets, [
    { binding: "APOLLO_DOWNLOADS", bucket_name: "apollo-downloads" },
  ]);
  assert.deepEqual(cfg.routes, [
    { pattern: "api.likulabs.com", custom_domain: true },
  ]);

  assert.equal(cfg.vars.SITE_ORIGIN, "https://apollo.likulabs.com");
  assert.equal(
    cfg.vars.ALLOWED_ORIGINS,
    "https://likulabs-apollo.pages.dev,https://apollo.likulabs.cloud,https://apollo.likulabs.com,https://likulabs.com,https://www.likulabs.com",
  );
  assert.equal(cfg.vars.ENVIRONMENT, "production");
  assert.equal(cfg.vars.STRIPE_PRODUCT_ID, "prod_VqwLghwO6BIqIe");
  assert.equal(cfg.vars.STRIPE_PRICE_PRO_MONTHLY, "price_1UpESiRi1Ut8a9igTmhvv52C");
  assert.equal(cfg.vars.STRIPE_PRICE_PRO_ANNUAL, "price_1UpETHRi1Ut8a9igHKKd4a7x");
  assert.equal(cfg.vars.STRIPE_PRICE_FOUNDER_LIFETIME, "price_1UpETVRi1Ut8a9igxjkITnhX");
  assert.equal(cfg.vars.ENABLE_AUTOMATIC_TAX, "false");

  // Confirm secret keys are NEVER present inside vars
  assert.equal("STRIPE_SECRET_KEY" in cfg.vars, false);
  assert.equal("STRIPE_WEBHOOK_SECRET" in cfg.vars, false);
  assert.equal("LICENSE_SIGNING_SECRET" in cfg.vars, false);
});

test("G23E-B1.1: GET/HEAD /v1/manifest fallback schema, CORS, Cache-Control, and R2 override normalization", async () => {
  const env = createTestEnv();

  // 1. Built-in fallback when manifest.json is not yet uploaded to private R2
  const fallbackRes = await handleRequest(
    makeRequest("/v1/manifest", {
      method: "GET",
      headers: { Origin: "https://likulabs-apollo.pages.dev" },
    }),
    env,
  );
  assert.equal(fallbackRes.status, 200);
  assert.equal(fallbackRes.headers.get("Content-Type"), "application/json; charset=utf-8");
  assert.equal(fallbackRes.headers.get("Cache-Control"), "public, max-age=120");
  assert.equal(fallbackRes.headers.get("Access-Control-Allow-Origin"), "https://likulabs-apollo.pages.dev");
  assert.equal(fallbackRes.headers.get("Vary"), "Origin");
  assert.equal(fallbackRes.headers.get("X-Apollo-Manifest-Source"), "fallback");

  const fallbackRawText = await fallbackRes.text();
  assert.equal(fallbackRawText.includes(".r2.dev"), false, "Private R2 bucket must never expose .r2.dev URLs");
  const fallback = JSON.parse(fallbackRawText);

  assert.deepEqual(fallback, {
    schema_version: 1,
    latest_version: "1.0.0",
    download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
    sha256: "PENDING_RELEASE_BUILD",
    size_bytes: 0,
    release_notes: "Apollo v1.0.0 Holiday Launch Release",
    core: {
      version: "1.0.0",
      filename: "ApolloSetup-v1.0.0.exe",
      download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
      estimated_size_mb: 350,
      installed_size_mb: 950,
      size_bytes: 0,
      sha256: "PENDING_RELEASE_BUILD",
      min_os: "Windows 10 (21H2+) / Windows 11 64-bit",
    },
    model_pack: {
      version: "1.0.0",
      filename: "Apollo-Offline-Models-v1.0.0.zip",
      download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/model-pack",
      estimated_size_gb: 12.7,
      size_bytes: 0,
      sha256: "PENDING_MODEL_PACK_BUILD",
      requires_license: true,
    },
  });

  // HEAD /v1/manifest returns matching headers with empty body
  const headRes = await handleRequest(
    makeRequest("/v1/manifest", {
      method: "HEAD",
      headers: { Origin: "https://apollo.likulabs.cloud" },
    }),
    env,
  );
  assert.equal(headRes.status, 200);
  assert.equal(headRes.headers.get("Cache-Control"), "public, max-age=120");
  assert.equal(headRes.headers.get("Access-Control-Allow-Origin"), "https://apollo.likulabs.cloud");
  assert.equal(headRes.headers.get("Content-Length"), String(new TextEncoder().encode(fallbackRawText).byteLength));
  assert.equal(await headRes.text(), "");

  // Non-GET/HEAD method -> 405
  const postRes = await handleRequest(makeRequest("/v1/manifest", { method: "POST" }), env);
  assert.equal(postRes.status, 405);

  // 2. R2 override with nested core/model_pack ensures top-level UpdateManager.h fields are always present
  const validShaCore = "a".repeat(64);
  const validShaModel = "b".repeat(64);
  env.APOLLO_DOWNLOADS.seed(
    "manifest.json",
    JSON.stringify({
      schema_version: 1,
      released_at: "2026-12-25T00:00:00Z",
      release_notes: "Apollo v1.1.0 Performance & Auto-Updater Release",
      core: {
        version: "1.1.0",
        filename: "ApolloSetup-v1.1.0.exe",
        download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
        size_bytes: 371234567,
        sha256: validShaCore,
      },
      model_pack: {
        version: "1.1.0",
        size_bytes: 13636521165,
        sha256: validShaModel,
        requires_license: true,
      },
    }),
    "application/json",
  );

  const r2NestedRes = await handleRequest(makeRequest("/v1/manifest"), env);
  assert.equal(r2NestedRes.status, 200);
  assert.equal(r2NestedRes.headers.get("Cache-Control"), "public, max-age=120");
  assert.equal(r2NestedRes.headers.get("X-Apollo-Manifest-Source"), "r2");
  const r2Nested = await r2NestedRes.json();
  assert.equal(r2Nested.latest_version, "1.1.0");
  assert.equal(r2Nested.download_url, "https://apollo-license-api.liku408.workers.dev/v1/downloads/core");
  assert.equal(r2Nested.sha256, validShaCore);
  assert.equal(r2Nested.size_bytes, 371234567);
  assert.equal(r2Nested.release_notes, "Apollo v1.1.0 Performance & Auto-Updater Release");
  assert.equal(r2Nested.released_at, "2026-12-25T00:00:00Z");
  assert.equal(r2Nested.core.filename, "ApolloSetup-v1.1.0.exe");
  assert.equal(r2Nested.core.estimated_size_mb, 350);
  assert.equal(r2Nested.core.installed_size_mb, 950);
  assert.equal(r2Nested.model_pack.sha256, validShaModel);
  assert.equal(r2Nested.model_pack.requires_license, true);

  // 3. R2 override with flat updater JSON synthesizes nested core & model_pack cleanly
  const flatSha = "c".repeat(64);
  env.APOLLO_DOWNLOADS.seed(
    "manifest.json",
    JSON.stringify({
      latest_version: "1.2.0",
      download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
      sha256: flatSha,
      size_bytes: 388000000,
      release_notes: "Apollo v1.2.0 Flat Manifest",
    }),
    "application/json",
  );
  const r2FlatRes = await handleRequest(makeRequest("/v1/manifest"), env);
  assert.equal(r2FlatRes.status, 200);
  assert.equal(r2FlatRes.headers.get("X-Apollo-Manifest-Source"), "r2");
  const r2Flat = await r2FlatRes.json();
  assert.equal(r2Flat.latest_version, "1.2.0");
  assert.equal(r2Flat.core.version, "1.2.0");
  assert.equal(r2Flat.core.sha256, flatSha);
  assert.equal(r2Flat.core.size_bytes, 388000000);
  assert.equal(r2Flat.model_pack.requires_license, true);

  // 4. Corrupted JSON in R2 gracefully falls back to built-in manifest
  env.APOLLO_DOWNLOADS.seed("manifest.json", "{not valid json", "application/json");
  const corruptRes = await handleRequest(makeRequest("/v1/manifest"), env);
  assert.equal(corruptRes.status, 200);
  assert.equal(corruptRes.headers.get("X-Apollo-Manifest-Source"), "fallback");
  assert.equal((await corruptRes.json()).latest_version, "1.0.0");
});

test("G23E-B1.2: GET/HEAD /v1/downloads/core public private-R2 streaming (200/206/416/404), sanitization & model-pack 401 gate", async () => {
  const env = createTestEnv();

  // Seed paid Bundle 2 model pack in the same private R2 bucket
  env.APOLLO_DOWNLOADS.seed("Apollo-Offline-Models-v1.0.0.zip", "SECRET_PAID_MODEL_BYTES", "application/zip");

  // 1. Clean 404 JSON when Core installer is not yet uploaded (public, NO license header)
  const missingGet = await handleRequest(makeRequest("/v1/downloads/core"), env);
  assert.equal(missingGet.status, 404);
  const missingJson = await missingGet.json();
  assert.equal(missingJson.ok, false);
  assert.equal(missingJson.error, "core_installer_not_uploaded");
  assert.equal(typeof missingJson.detail, "string");
  assert.ok(missingJson.detail.length > 0);

  const missingHead = await handleRequest(makeRequest("/v1/downloads/core", { method: "HEAD" }), env);
  assert.equal(missingHead.status, 404);
  assert.equal((await missingHead.json()).error, "core_installer_not_uploaded");

  // 2. Seed Core installer binary (120 bytes) and verify public HEAD, 200, 206, 416 without any license key
  const installerPayload = "MZ_APOLLO_SETUP_BINARY_BLOCK_".repeat(4) + "END!";
  assert.equal(installerPayload.length, 120);
  env.APOLLO_DOWNLOADS.seed("ApolloSetup-v1.0.0.exe", installerPayload, "application/octet-stream");

  const headRes = await handleRequest(
    makeRequest("/v1/downloads/core", {
      method: "HEAD",
      headers: { Origin: "https://likulabs-apollo.pages.dev" },
    }),
    env,
  );
  assert.equal(headRes.status, 200);
  assert.equal(headRes.headers.get("Content-Type"), "application/vnd.microsoft.portable-executable");
  assert.equal(headRes.headers.get("Content-Disposition"), 'attachment; filename="ApolloSetup-v1.0.0.exe"');
  assert.equal(headRes.headers.get("Accept-Ranges"), "bytes");
  assert.equal(headRes.headers.get("Cache-Control"), "public, max-age=300");
  assert.equal(headRes.headers.get("Content-Length"), "120");
  assert.ok(headRes.headers.get("ETag"));
  assert.equal(headRes.headers.get("Access-Control-Allow-Origin"), "https://likulabs-apollo.pages.dev");
  assert.equal(await headRes.text(), "");

  // Full 200 GET stream (public, no X-Apollo-License-Key)
  const fullRes = await handleRequest(makeRequest("/v1/downloads/core"), env);
  assert.equal(fullRes.status, 200);
  assert.equal(fullRes.headers.get("Content-Type"), "application/vnd.microsoft.portable-executable");
  assert.equal(fullRes.headers.get("Content-Disposition"), 'attachment; filename="ApolloSetup-v1.0.0.exe"');
  assert.equal(fullRes.headers.get("Accept-Ranges"), "bytes");
  assert.equal(fullRes.headers.get("Cache-Control"), "public, max-age=300");
  assert.equal(fullRes.headers.get("Content-Length"), "120");
  assert.ok(fullRes.headers.get("ETag"));
  assert.equal(await fullRes.text(), installerPayload);

  // 206 Partial Content explicit Range
  const rangeRes = await handleRequest(
    makeRequest("/v1/downloads/core", { headers: { Range: "bytes=0-19" } }),
    env,
  );
  assert.equal(rangeRes.status, 206);
  assert.equal(rangeRes.headers.get("Content-Type"), "application/vnd.microsoft.portable-executable");
  assert.equal(rangeRes.headers.get("Content-Disposition"), 'attachment; filename="ApolloSetup-v1.0.0.exe"');
  assert.equal(rangeRes.headers.get("Accept-Ranges"), "bytes");
  assert.equal(rangeRes.headers.get("Cache-Control"), "public, max-age=300");
  assert.equal(rangeRes.headers.get("Content-Range"), "bytes 0-19/120");
  assert.equal(rangeRes.headers.get("Content-Length"), "20");
  assert.ok(rangeRes.headers.get("ETag"));
  assert.equal(await rangeRes.text(), installerPayload.slice(0, 20));

  // 206 Partial Content open-ended resumable Range
  const resumeRes = await handleRequest(
    makeRequest("/v1/downloads/core", { headers: { Range: "bytes=100-" } }),
    env,
  );
  assert.equal(resumeRes.status, 206);
  assert.equal(resumeRes.headers.get("Content-Range"), "bytes 100-119/120");
  assert.equal(resumeRes.headers.get("Content-Length"), "20");
  assert.equal(await resumeRes.text(), installerPayload.slice(100));

  // 206 Partial Content suffix Range
  const suffixRes = await handleRequest(
    makeRequest("/v1/downloads/core", { headers: { Range: "bytes=-15" } }),
    env,
  );
  assert.equal(suffixRes.status, 206);
  assert.equal(suffixRes.headers.get("Content-Range"), "bytes 105-119/120");
  assert.equal(suffixRes.headers.get("Content-Length"), "15");
  assert.equal(await suffixRes.text(), installerPayload.slice(-15));

  // 416 Unsatisfiable Range
  const badRangeRes = await handleRequest(
    makeRequest("/v1/downloads/core", { headers: { Range: "bytes=999-1200" } }),
    env,
  );
  assert.equal(badRangeRes.status, 416);
  assert.equal(badRangeRes.headers.get("Content-Range"), "bytes */120");
  assert.equal(badRangeRes.headers.get("Accept-Ranges"), "bytes");

  // 405 Method Not Allowed
  const postCore = await handleRequest(makeRequest("/v1/downloads/core", { method: "POST" }), env);
  assert.equal(postCore.status, 405);

  // 3. Dynamic filename resolution via env.CORE_INSTALLER_R2_KEY and R2 manifest.core.filename
  const envCustomKey = createTestEnv({ CORE_INSTALLER_R2_KEY: "ApolloSetup-v1.0.5.exe" });
  envCustomKey.APOLLO_DOWNLOADS.seed("ApolloSetup-v1.0.5.exe", "MZ_V105_PAYLOAD");
  const customKeyRes = await handleRequest(makeRequest("/v1/downloads/core"), envCustomKey);
  assert.equal(customKeyRes.status, 200);
  assert.equal(customKeyRes.headers.get("Content-Disposition"), 'attachment; filename="ApolloSetup-v1.0.5.exe"');
  assert.equal(await customKeyRes.text(), "MZ_V105_PAYLOAD");

  // R2 manifest.core.filename overrides default cleanly
  env.APOLLO_DOWNLOADS.seed("ApolloSetup-v1.1.0.exe", "MZ_V110_PAYLOAD");
  env.APOLLO_DOWNLOADS.seed(
    "manifest.json",
    JSON.stringify({ core: { version: "1.1.0", filename: "ApolloSetup-v1.1.0.exe" } }),
    "application/json",
  );
  const manifestCoreRes = await handleRequest(makeRequest("/v1/downloads/core"), env);
  assert.equal(manifestCoreRes.status, 200);
  assert.equal(manifestCoreRes.headers.get("Content-Disposition"), 'attachment; filename="ApolloSetup-v1.1.0.exe"');
  assert.equal(await manifestCoreRes.text(), "MZ_V110_PAYLOAD");

  // 4. Strict filename sanitization blocks path traversal (`..`, `/`, `\`) and Bundle 2 smuggling
  for (const unsafeFilename of [
    "../Apollo-Offline-Models-v1.0.0.zip",
    "releases/v1.0.0/ApolloSetup-v1.0.0.exe",
    "..\\ApolloSetup-v1.0.0.exe",
    "Apollo-Offline-Models-v1.0.0.zip",
    'bad.exe"; filename="pwn.exe',
  ]) {
    env.APOLLO_DOWNLOADS.seed(
      "manifest.json",
      JSON.stringify({ core: { filename: unsafeFilename } }),
      "application/json",
    );
    const safeFallbackRes = await handleRequest(makeRequest("/v1/downloads/core"), env);
    assert.equal(safeFallbackRes.status, 200, `Expected safe fallback for unsafe filename: ${unsafeFilename}`);
    assert.equal(
      safeFallbackRes.headers.get("Content-Disposition"),
      'attachment; filename="ApolloSetup-v1.0.0.exe"',
    );
    assert.equal(await safeFallbackRes.text(), installerPayload);
  }

  // Unsafe env.CORE_INSTALLER_R2_KEY is also rejected safely
  const envBadKey = createTestEnv({ CORE_INSTALLER_R2_KEY: "../Apollo-Offline-Models-v1.0.0.zip" });
  envBadKey.APOLLO_DOWNLOADS.seed("Apollo-Offline-Models-v1.0.0.zip", "SECRET_PAID_MODEL_BYTES");
  envBadKey.APOLLO_DOWNLOADS.seed("ApolloSetup-v1.0.0.exe", installerPayload);
  const safeEnvRes = await handleRequest(makeRequest("/v1/downloads/core"), envBadKey);
  assert.equal(safeEnvRes.status, 200);
  assert.equal(safeEnvRes.headers.get("Content-Disposition"), 'attachment; filename="ApolloSetup-v1.0.0.exe"');
  assert.equal(await safeEnvRes.text(), installerPayload);

  // 5. Verify /v1/downloads/model-pack STILL strictly rejects unauthenticated requests with 401
  const unauthModelGet = await handleRequest(makeRequest("/v1/downloads/model-pack"), env);
  assert.equal(unauthModelGet.status, 401);
  assert.equal((await unauthModelGet.json()).error, "license_key_required");

  const unauthModelHead = await handleRequest(
    makeRequest("/v1/downloads/model-pack", { method: "HEAD" }),
    env,
  );
  assert.equal(unauthModelHead.status, 401);
  assert.equal((await unauthModelHead.json()).error, "license_key_required");

  const unauthModelManifest = await handleRequest(
    makeRequest("/v1/downloads/model-pack?manifest=1"),
    env,
  );
  assert.equal(unauthModelManifest.status, 401);
  assert.equal((await unauthModelManifest.json()).error, "license_key_required");
});
