/**
 * Stripe Checkout, Billing Portal, and Webhook fulfillment logic for Apollo License API.
 * Uses pure Fetch + Web Crypto HMAC-SHA256 verification (zero Stripe SDK dependency).
 */

import {
  isValidEmail,
  maskLicenseKey,
  normalizeEmail,
  verifyStripeWebhookSignature,
} from "./crypto.ts";
import type {
  EntitlementBillingType,
  EntitlementPlanTier,
  LicenseKeyPrefix,
} from "./crypto.ts";
import {
  MAX_DEVICES_DEFAULT,
  customerKvKey,
  eventKvKey,
  findLicenseKeyByStripeRefs,
  getLicenseRecord,
  getSessionMapping,
  mintUniqueLicenseKey,
  paymentIntentKvKey,
  putLicenseRecord,
  sessionKvKey,
  subscriptionKvKey,
} from "./license.ts";
import type {
  LicenseRecord,
  LicenseStatus,
  ServiceResult,
  SessionMappingRecord,
  WorkerEnv,
} from "./license.ts";

export type ApolloPlanKey =
  | "apollo_pro_monthly"
  | "apollo_pro_annual"
  | "apollo_founder_lifetime";

export interface PlanSpec {
  plan: ApolloPlanKey;
  priceId: string;
  mode: "subscription" | "payment";
  planTier: EntitlementPlanTier;
  billingType: EntitlementBillingType;
  keyPrefix: LicenseKeyPrefix;
  maxDevices: number;
  excludesApiCredits: boolean;
}

export interface StripeFetchOptions {
  fetchImpl?: typeof fetch;
  nowEpochSec?: number;
}

const DEFAULT_STRIPE_PRODUCT_ID = "prod_VpSZxbrPOmAjHA";
const DEFAULT_PRICE_PRO_MONTHLY = "price_1UnnerRV6rqYeqQEZ7Mk8DPT";
const DEFAULT_PRICE_PRO_ANNUAL = "price_1UnnerRV6rqYeqQEI1KciYnV";
const DEFAULT_PRICE_FOUNDER_LIFETIME = "price_1UnnerRV6rqYeqQEGhZSJJKa";
const DEFAULT_SITE_ORIGIN = "https://likulabs-apollo.pages.dev";
const DEFAULT_STRIPE_API_BASE = "https://api.stripe.com";
const WEBHOOK_EVENT_DEDUP_TTL_SEC = 90 * 86400;

export function resolvePlanCatalog(env: WorkerEnv): Record<ApolloPlanKey, PlanSpec> {
  return {
    apollo_pro_monthly: {
      plan: "apollo_pro_monthly",
      priceId: env.STRIPE_PRICE_PRO_MONTHLY || DEFAULT_PRICE_PRO_MONTHLY,
      mode: "subscription",
      planTier: "pro",
      billingType: "monthly",
      keyPrefix: "PRO",
      maxDevices: MAX_DEVICES_DEFAULT,
      excludesApiCredits: true,
    },
    apollo_pro_annual: {
      plan: "apollo_pro_annual",
      priceId: env.STRIPE_PRICE_PRO_ANNUAL || DEFAULT_PRICE_PRO_ANNUAL,
      mode: "subscription",
      planTier: "pro",
      billingType: "annual",
      keyPrefix: "PRO",
      maxDevices: MAX_DEVICES_DEFAULT,
      excludesApiCredits: true,
    },
    apollo_founder_lifetime: {
      plan: "apollo_founder_lifetime",
      priceId: env.STRIPE_PRICE_FOUNDER_LIFETIME || DEFAULT_PRICE_FOUNDER_LIFETIME,
      mode: "payment",
      planTier: "pro",
      billingType: "lifetime_v1",
      keyPrefix: "FND",
      maxDevices: MAX_DEVICES_DEFAULT,
      excludesApiCredits: true,
    },
  };
}

export function isApolloPlanKey(raw: unknown): raw is ApolloPlanKey {
  return (
    raw === "apollo_pro_monthly" ||
    raw === "apollo_pro_annual" ||
    raw === "apollo_founder_lifetime"
  );
}

export function resolvePlanSpec(env: WorkerEnv, planKey: unknown): PlanSpec | null {
  if (!isApolloPlanKey(planKey)) {
    return null;
  }
  return resolvePlanCatalog(env)[planKey];
}

export function resolvePlanByPriceId(env: WorkerEnv, priceId: unknown): PlanSpec | null {
  if (typeof priceId !== "string" || !priceId.trim()) {
    return null;
  }
  const catalog = resolvePlanCatalog(env);
  for (const spec of Object.values(catalog)) {
    if (spec.priceId === priceId.trim()) {
      return spec;
    }
  }
  return null;
}

function resolveSiteOrigin(env: WorkerEnv): string {
  return (env.SITE_ORIGIN || DEFAULT_SITE_ORIGIN).replace(/\/+$/g, "");
}

function resolveStripeApiBase(env: WorkerEnv): string {
  return (env.STRIPE_API_BASE || DEFAULT_STRIPE_API_BASE).replace(/\/+$/g, "");
}

function isAutomaticTaxEnabled(env: WorkerEnv): boolean {
  return (env.ENABLE_AUTOMATIC_TAX ?? "false").trim().toLowerCase() === "true";
}

function isSafeReturnUrl(candidate: string, env: WorkerEnv): boolean {
  try {
    const parsed = new URL(candidate);
    if (parsed.protocol === "https:") {
      const allowed = new Set<string>([
        "https://likulabs-apollo.pages.dev",
        "https://apollo.likulabs.cloud",
        "https://apollo.likulabs.com",
        resolveSiteOrigin(env),
      ]);
      for (const item of (env.ALLOWED_ORIGINS || "").split(",")) {
        const trimmed = item.trim();
        if (trimmed) {
          allowed.add(trimmed.replace(/\/+$/g, ""));
        }
      }
      return allowed.has(parsed.origin);
    }
    if (
      parsed.protocol === "http:" &&
      (parsed.hostname === "localhost" || parsed.hostname === "127.0.0.1")
    ) {
      return true;
    }
    return false;
  } catch {
    return false;
  }
}

interface StripeErrorEnvelope {
  error?: {
    message?: string;
    type?: string;
    code?: string;
  };
}

interface StripeCheckoutSessionResponse extends StripeErrorEnvelope {
  id?: string;
  url?: string;
}

interface StripeBillingPortalResponse extends StripeErrorEnvelope {
  id?: string;
  url?: string;
}

/**
 * POST /v1/checkout/session
 * Creates a Stripe Checkout Session for Apollo Pro Monthly, Pro Annual, or Founder's Lifetime.
 */
export async function createCheckoutSession(
  env: WorkerEnv,
  input: { plan?: unknown; email?: unknown },
  options: StripeFetchOptions = {},
): Promise<ServiceResult> {
  const spec = resolvePlanSpec(env, input.plan);
  if (!spec) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_plan",
        allowed_plans: ["apollo_pro_monthly", "apollo_pro_annual", "apollo_founder_lifetime"],
        message: "Unknown checkout plan.",
      },
    };
  }

  let customerEmail: string | undefined;
  if (input.email !== undefined && input.email !== null && input.email !== "") {
    if (typeof input.email !== "string" || !isValidEmail(input.email)) {
      return {
        status: 400,
        body: {
          ok: false,
          error: "invalid_email",
          message: "Provided email address is invalid.",
        },
      };
    }
    customerEmail = normalizeEmail(input.email);
  }

  const secretKey = env.STRIPE_SECRET_KEY;
  if (!secretKey) {
    return {
      status: 503,
      body: {
        ok: false,
        error: "stripe_not_configured",
        message: "Stripe secret key is not configured on this worker.",
      },
    };
  }

  const siteOrigin = resolveSiteOrigin(env);
  const autoTax = isAutomaticTaxEnabled(env);
  const productId = env.STRIPE_PRODUCT_ID || DEFAULT_STRIPE_PRODUCT_ID;

  const form = new URLSearchParams();
  form.set("mode", spec.mode);
  form.set("line_items[0][price]", spec.priceId);
  form.set("line_items[0][quantity]", "1");
  form.set("success_url", `${siteOrigin}/success.html?session_id={CHECKOUT_SESSION_ID}`);
  form.set("cancel_url", `${siteOrigin}/#pricing`);
  form.set("allow_promotion_codes", "true");
  form.set("metadata[apollo_plan]", spec.plan);
  form.set("metadata[apollo_plan_tier]", spec.planTier);
  form.set("metadata[apollo_billing_type]", spec.billingType);
  form.set("metadata[apollo_product]", productId);

  if (spec.mode === "subscription") {
    form.set("subscription_data[metadata][apollo_plan]", spec.plan);
    form.set("subscription_data[metadata][apollo_billing_type]", spec.billingType);
  } else {
    form.set("customer_creation", "always");
    form.set("payment_intent_data[metadata][apollo_plan]", spec.plan);
    form.set("payment_intent_data[metadata][apollo_billing_type]", spec.billingType);
  }

  if (customerEmail) {
    form.set("customer_email", customerEmail);
  }

  if (autoTax) {
    form.set("automatic_tax[enabled]", "true");
    form.set("billing_address_collection", "auto");
  }

  const fetchImpl = options.fetchImpl ?? fetch;
  const response = await fetchImpl(`${resolveStripeApiBase(env)}/v1/checkout/sessions`, {
    method: "POST",
    headers: {
      Authorization: `Bearer ${secretKey}`,
      "Content-Type": "application/x-www-form-urlencoded",
    },
    body: form.toString(),
  });

  const payload = (await response.json()) as StripeCheckoutSessionResponse;
  if (!response.ok || !payload.id || !payload.url) {
    console.error(
      JSON.stringify({
        message: "stripe_checkout_session_failed",
        status: response.status,
        stripe_error: payload.error?.message ?? "unknown",
        plan: spec.plan,
      }),
    );
    return {
      status: 502,
      body: {
        ok: false,
        error: "stripe_checkout_failed",
        message: payload.error?.message || "Failed to create Stripe Checkout session.",
      },
    };
  }

  return {
    status: 200,
    body: {
      ok: true,
      session_id: payload.id,
      url: payload.url,
      checkout_url: payload.url,
      plan: spec.plan,
      mode: spec.mode,
      automatic_tax_enabled: autoTax,
    },
  };
}

/**
 * POST /v1/billing/portal
 * Creates a Stripe Billing Portal session for the customer associated with a license_key (or session_id).
 */
export async function createBillingPortalSession(
  env: WorkerEnv,
  input: { license_key?: unknown; session_id?: unknown; return_url?: unknown },
  options: StripeFetchOptions = {},
): Promise<ServiceResult> {
  const secretKey = env.STRIPE_SECRET_KEY;
  if (!secretKey) {
    return {
      status: 503,
      body: {
        ok: false,
        error: "stripe_not_configured",
        message: "Stripe secret key is not configured on this worker.",
      },
    };
  }

  let record: LicenseRecord | null = null;
  if (typeof input.license_key === "string" && input.license_key.trim()) {
    record = await getLicenseRecord(env, input.license_key);
  } else if (typeof input.session_id === "string" && input.session_id.trim()) {
    const mapping = await getSessionMapping(env, input.session_id);
    if (mapping) {
      record = await getLicenseRecord(env, mapping.license_key);
    }
  } else {
    return {
      status: 400,
      body: {
        ok: false,
        error: "license_key_required",
        message: "Provide license_key to open the billing portal.",
      },
    };
  }

  if (!record) {
    return {
      status: 404,
      body: {
        ok: false,
        error: "license_not_found",
        message: "License record not found.",
      },
    };
  }

  if (!record.stripe_customer_id) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "billing_portal_unavailable",
        message: "No Stripe customer record is linked to this license.",
      },
    };
  }

  const defaultReturnUrl = `${resolveSiteOrigin(env)}/support.html`;
  const returnUrl =
    typeof input.return_url === "string" && isSafeReturnUrl(input.return_url, env)
      ? input.return_url
      : defaultReturnUrl;

  const form = new URLSearchParams();
  form.set("customer", record.stripe_customer_id);
  form.set("return_url", returnUrl);

  const fetchImpl = options.fetchImpl ?? fetch;
  const response = await fetchImpl(`${resolveStripeApiBase(env)}/v1/billing_portal/sessions`, {
    method: "POST",
    headers: {
      Authorization: `Bearer ${secretKey}`,
      "Content-Type": "application/x-www-form-urlencoded",
    },
    body: form.toString(),
  });

  const payload = (await response.json()) as StripeBillingPortalResponse;
  if (!response.ok || !payload.url) {
    console.error(
      JSON.stringify({
        message: "stripe_billing_portal_failed",
        status: response.status,
        stripe_error: payload.error?.message ?? "unknown",
        license_key_masked: maskLicenseKey(record.license_key),
      }),
    );
    return {
      status: 502,
      body: {
        ok: false,
        error: "stripe_portal_failed",
        message: payload.error?.message || "Failed to create Stripe Billing Portal session.",
      },
    };
  }

  return {
    status: 200,
    body: {
      ok: true,
      url: payload.url,
      portal_url: payload.url,
    },
  };
}

interface StripeWebhookEvent {
  id?: string;
  type?: string;
  data?: {
    object?: Record<string, unknown>;
  };
}

function asString(value: unknown): string | undefined {
  return typeof value === "string" && value.trim() ? value.trim() : undefined;
}

function asNumber(value: unknown): number | undefined {
  return typeof value === "number" && Number.isFinite(value) ? value : undefined;
}

function extractStringId(value: unknown): string | undefined {
  if (typeof value === "string" && value.trim()) {
    return value.trim();
  }
  if (value && typeof value === "object" && "id" in value) {
    return asString((value as { id?: unknown }).id);
  }
  return undefined;
}

function mapStripeSubscriptionStatus(rawStatus: string | undefined): LicenseStatus {
  switch ((rawStatus ?? "").toLowerCase()) {
    case "active":
    case "trialing":
      return "active";
    case "past_due":
    case "unpaid":
      return "past_due";
    case "canceled":
    case "incomplete_expired":
      return "canceled";
    default:
      return "active";
  }
}

function resolvePlanFromCheckoutSession(
  env: WorkerEnv,
  sessionObj: Record<string, unknown>,
): PlanSpec {
  const metadata =
    sessionObj.metadata && typeof sessionObj.metadata === "object"
      ? (sessionObj.metadata as Record<string, unknown>)
      : {};

  const fromMeta = resolvePlanSpec(env, metadata.apollo_plan ?? metadata.plan);
  if (fromMeta) {
    return fromMeta;
  }

  const priceIdFromMeta = asString(metadata.price_id);
  const fromPriceMeta = resolvePlanByPriceId(env, priceIdFromMeta);
  if (fromPriceMeta) {
    return fromPriceMeta;
  }

  const lineItems = sessionObj.line_items as
    | { data?: Array<{ price?: { id?: unknown } }> }
    | undefined;
  const firstPriceId = lineItems?.data?.[0]?.price?.id;
  const fromLineItem = resolvePlanByPriceId(env, firstPriceId);
  if (fromLineItem) {
    return fromLineItem;
  }

  const catalog = resolvePlanCatalog(env);
  if (asString(sessionObj.mode) === "payment") {
    return catalog.apollo_founder_lifetime;
  }
  return catalog.apollo_pro_monthly;
}

/**
 * POST /webhooks/stripe
 * Verifies Stripe-Signature HMAC-SHA256 (<= 300s tolerance), deduplicates event.id in KV,
 * and processes checkout.session.completed, customer.subscription.updated, invoice.paid,
 * customer.subscription.deleted, and charge.refunded.
 */
export async function handleStripeWebhook(
  env: WorkerEnv,
  rawBody: string,
  signatureHeader: string | null,
  nowEpochSec: number = Math.floor(Date.now() / 1000),
): Promise<ServiceResult> {
  const webhookSecret = env.STRIPE_WEBHOOK_SECRET;
  if (!webhookSecret) {
    return {
      status: 503,
      body: {
        ok: false,
        error: "webhook_secret_not_configured",
        message: "Stripe webhook signing secret is not configured.",
      },
    };
  }

  const verify = await verifyStripeWebhookSignature(
    rawBody,
    signatureHeader,
    webhookSecret,
    nowEpochSec,
    300,
  );
  if (!verify.valid) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_signature",
        reason: verify.reason ?? "signature_verification_failed",
      },
    };
  }

  let event: StripeWebhookEvent;
  try {
    event = JSON.parse(rawBody) as StripeWebhookEvent;
  } catch {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_json",
        message: "Webhook body is not valid JSON.",
      },
    };
  }

  const eventId = asString(event.id);
  const eventType = asString(event.type);
  const dataObj = event.data?.object;
  if (!eventId || !eventType || !dataObj || typeof dataObj !== "object") {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_event_payload",
        message: "Webhook payload is missing required id, type, or data.object fields.",
      },
    };
  }

  // Idempotency guard: deduplicate Stripe retries by event.id in KV.
  const dedupKey = eventKvKey(eventId);
  const alreadyProcessed = await env.APOLLO_LICENSES.get(dedupKey);
  if (alreadyProcessed !== null) {
    return {
      status: 200,
      body: {
        ok: true,
        received: true,
        duplicate: true,
        event_id: eventId,
        event_type: eventType,
      },
    };
  }

  const now = Math.floor(nowEpochSec);
  let action = "ignored";
  let affectedKeyMasked: string | undefined;

  if (eventType === "checkout.session.completed") {
    const sessionId = asString(dataObj.id);
    if (!sessionId) {
      return {
        status: 400,
        body: { ok: false, error: "missing_checkout_session_id" },
      };
    }

    const existingMapping = await getSessionMapping(env, sessionId);
    if (existingMapping) {
      action = "already_minted";
      affectedKeyMasked = maskLicenseKey(existingMapping.license_key);
    } else {
      const spec = resolvePlanFromCheckoutSession(env, dataObj);
      const licenseKey = await mintUniqueLicenseKey(env, spec.keyPrefix);
      const customerId = extractStringId(dataObj.customer);
      const subscriptionId = extractStringId(dataObj.subscription);
      const paymentIntentId = extractStringId(dataObj.payment_intent);
      const customerDetails =
        dataObj.customer_details && typeof dataObj.customer_details === "object"
          ? (dataObj.customer_details as Record<string, unknown>)
          : {};
      const rawEmail = asString(customerDetails.email) ?? asString(dataObj.customer_email);
      const customerEmail = rawEmail && isValidEmail(rawEmail) ? normalizeEmail(rawEmail) : undefined;

      const record: LicenseRecord = {
        license_key: licenseKey,
        plan: spec.plan,
        plan_tier: spec.planTier,
        billing_type: spec.billingType,
        status: "active",
        max_devices: spec.maxDevices,
        devices: [],
        excludes_api_credits: spec.excludesApiCredits,
        stripe_session_id: sessionId,
        stripe_customer_id: customerId,
        stripe_subscription_id: subscriptionId,
        stripe_payment_intent_id: paymentIntentId,
        customer_email: customerEmail,
        created_at: now,
        updated_at: now,
      };

      const sessionMapping: SessionMappingRecord = {
        session_id: sessionId,
        license_key: licenseKey,
        plan: spec.plan,
        plan_tier: spec.planTier,
        billing_type: spec.billingType,
        created_at: now,
      };

      const writes: Promise<void>[] = [
        putLicenseRecord(env, record),
        env.APOLLO_LICENSES.put(sessionKvKey(sessionId), JSON.stringify(sessionMapping)),
      ];
      if (subscriptionId) {
        writes.push(env.APOLLO_LICENSES.put(subscriptionKvKey(subscriptionId), licenseKey));
      }
      if (paymentIntentId) {
        writes.push(env.APOLLO_LICENSES.put(paymentIntentKvKey(paymentIntentId), licenseKey));
      }
      if (customerId) {
        writes.push(env.APOLLO_LICENSES.put(customerKvKey(customerId), licenseKey));
      }
      await Promise.all(writes);

      action = "license_minted";
      affectedKeyMasked = maskLicenseKey(licenseKey);
    }
  } else if (eventType === "customer.subscription.updated") {
    const subscriptionId = extractStringId(dataObj.id);
    const customerId = extractStringId(dataObj.customer);
    const licenseKey = await findLicenseKeyByStripeRefs(env, { subscriptionId, customerId });
    if (licenseKey) {
      const record = await getLicenseRecord(env, licenseKey);
      if (record) {
        record.status = mapStripeSubscriptionStatus(asString(dataObj.status));
        const periodEnd = asNumber(dataObj.current_period_end);
        if (periodEnd !== undefined) {
          record.current_period_end = periodEnd;
        }
        record.updated_at = now;
        await putLicenseRecord(env, record);
        action = `subscription_status_${record.status}`;
        affectedKeyMasked = maskLicenseKey(record.license_key);
      }
    }
  } else if (eventType === "invoice.paid") {
    const parentObj =
      dataObj.parent && typeof dataObj.parent === "object"
        ? (dataObj.parent as Record<string, unknown>)
        : undefined;
    const subDetails =
      parentObj?.subscription_details && typeof parentObj.subscription_details === "object"
        ? (parentObj.subscription_details as Record<string, unknown>)
        : undefined;
    const subscriptionId =
      extractStringId(dataObj.subscription) ?? extractStringId(subDetails?.subscription);
    const customerId = extractStringId(dataObj.customer);
    const licenseKey = await findLicenseKeyByStripeRefs(env, { subscriptionId, customerId });
    if (licenseKey) {
      const record = await getLicenseRecord(env, licenseKey);
      if (record && record.status !== "revoked") {
        record.status = "active";
        record.updated_at = now;
        await putLicenseRecord(env, record);
        action = "invoice_paid_refreshed";
        affectedKeyMasked = maskLicenseKey(record.license_key);
      }
    }
  } else if (eventType === "customer.subscription.deleted") {
    const subscriptionId = extractStringId(dataObj.id);
    const customerId = extractStringId(dataObj.customer);
    const licenseKey = await findLicenseKeyByStripeRefs(env, { subscriptionId, customerId });
    if (licenseKey) {
      const record = await getLicenseRecord(env, licenseKey);
      if (record) {
        record.status = "revoked";
        record.revoked_at = now;
        record.revoked_reason = "subscription_deleted";
        record.updated_at = now;
        await putLicenseRecord(env, record);
        action = "license_revoked";
        affectedKeyMasked = maskLicenseKey(record.license_key);
      }
    }
  } else if (eventType === "charge.refunded") {
    const paymentIntentId = extractStringId(dataObj.payment_intent);
    const subscriptionId = extractStringId(dataObj.subscription);
    const customerId = extractStringId(dataObj.customer);
    const explicitlyNotRefunded = dataObj.refunded === false;

    if (!explicitlyNotRefunded) {
      const licenseKey = await findLicenseKeyByStripeRefs(env, {
        paymentIntentId,
        subscriptionId,
        customerId,
      });
      if (licenseKey) {
        const record = await getLicenseRecord(env, licenseKey);
        if (record) {
          record.status = "revoked";
          record.revoked_at = now;
          record.revoked_reason = "charge_refunded";
          record.updated_at = now;
          await putLicenseRecord(env, record);
          action = "license_revoked_refund";
          affectedKeyMasked = maskLicenseKey(record.license_key);
        }
      }
    }
  }

  await env.APOLLO_LICENSES.put(
    dedupKey,
    JSON.stringify({
      event_id: eventId,
      event_type: eventType,
      action,
      processed_at: now,
    }),
    { expirationTtl: WEBHOOK_EVENT_DEDUP_TTL_SEC },
  );

  console.log(
    JSON.stringify({
      message: "stripe_webhook_processed",
      event_id: eventId,
      event_type: eventType,
      action,
      license_key_masked: affectedKeyMasked ?? null,
    }),
  );

  return {
    status: 200,
    body: {
      ok: true,
      received: true,
      duplicate: false,
      event_id: eventId,
      event_type: eventType,
      action,
      license_key_masked: affectedKeyMasked ?? null,
    },
  };
}
