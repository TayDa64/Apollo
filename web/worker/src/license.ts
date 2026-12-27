/**
 * License lifecycle, 30-day signed offline entitlements, waitlist capture,
 * download authorization, and sponsor_feed_v1 contract helpers.
 */

import {
  generateLicenseKey,
  isValidEmail,
  isValidLicenseKeyFormat,
  maskEmail,
  normalizeEmail,
  normalizeLicenseKey,
  signEntitlementToken,
} from "./crypto.ts";
import type {
  EntitlementBillingType,
  EntitlementPlanTier,
  LicenseKeyPrefix,
  SignedEntitlementToken,
} from "./crypto.ts";

export const MAX_DEVICES_DEFAULT = 3;
export const OFFLINE_GRACE_DAYS = 30;
export const OFFLINE_GRACE_SECONDS = OFFLINE_GRACE_DAYS * 86400;

export type LicenseStatus = "active" | "past_due" | "canceled" | "revoked";
export type WaitlistTier = "studio" | "developer";

export interface KVPutOptionsLike {
  expiration?: number;
  expirationTtl?: number;
  metadata?: Record<string, unknown>;
}

export interface KVNamespaceLike {
  get(key: string): Promise<string | null>;
  put(key: string, value: string, options?: KVPutOptionsLike): Promise<void>;
  delete(key: string): Promise<void>;
}

export type R2RangeLike =
  | { offset: number; length?: number }
  | { offset?: number; length: number }
  | { suffix: number };

export interface R2GetOptionsLike {
  range?: R2RangeLike | Headers;
}

export interface R2ObjectLike {
  readonly key: string;
  readonly size: number;
  readonly etag: string;
  readonly httpEtag: string;
  readonly range?: R2RangeLike;
  writeHttpMetadata(headers: Headers): void;
}

export interface R2ObjectBodyLike extends R2ObjectLike {
  readonly body: ReadableStream<Uint8Array>;
  text(): Promise<string>;
  json<T = unknown>(): Promise<T>;
  arrayBuffer(): Promise<ArrayBuffer>;
}

export interface R2BucketLike {
  head(key: string): Promise<R2ObjectLike | null>;
  get(key: string, options?: R2GetOptionsLike): Promise<R2ObjectBodyLike | null>;
}

export interface WorkerExecutionContext {
  waitUntil(promise: Promise<unknown>): void;
  passThroughOnException?(): void;
}

export interface WorkerEnv {
  APOLLO_LICENSES: KVNamespaceLike;
  APOLLO_DOWNLOADS: R2BucketLike;
  ENVIRONMENT?: string;
  SITE_ORIGIN?: string;
  ALLOWED_ORIGINS?: string;
  ENABLE_AUTOMATIC_TAX?: string;
  STRIPE_PRODUCT_ID?: string;
  STRIPE_PRICE_PRO_MONTHLY?: string;
  STRIPE_PRICE_PRO_ANNUAL?: string;
  STRIPE_PRICE_FOUNDER_LIFETIME?: string;
  MODEL_PACK_OBJECT_KEY?: string;
  MODEL_PACK_MANIFEST_KEY?: string;
  CORE_INSTALLER_R2_KEY?: string;
  RELEASE_MANIFEST_OBJECT_KEY?: string;
  SPONSOR_FEED_OBJECT_KEY?: string;
  STRIPE_API_BASE?: string;
  STRIPE_SECRET_KEY?: string;
  STRIPE_WEBHOOK_SECRET?: string;
  LICENSE_SIGNING_SECRET?: string;
}

export interface DeviceBinding {
  machine_id: string;
  app_version: string;
  activated_at: number;
  last_verified_at: number;
}

export interface LicenseRecord {
  license_key: string;
  plan: string;
  plan_tier: EntitlementPlanTier;
  billing_type: EntitlementBillingType;
  status: LicenseStatus;
  max_devices: number;
  devices: DeviceBinding[];
  excludes_api_credits: boolean;
  stripe_session_id?: string;
  stripe_customer_id?: string;
  stripe_subscription_id?: string;
  stripe_payment_intent_id?: string;
  customer_email?: string;
  current_period_end?: number;
  created_at: number;
  updated_at: number;
  revoked_at?: number;
  revoked_reason?: string;
}

export interface SessionMappingRecord {
  session_id: string;
  license_key: string;
  plan: string;
  plan_tier: EntitlementPlanTier;
  billing_type: EntitlementBillingType;
  created_at: number;
}

export interface WaitlistRecord {
  email: string;
  tier: WaitlistTier;
  created_at: number;
  source: "web";
}

export interface ServiceResult<T = Record<string, unknown>> {
  status: number;
  body: T;
}

export interface EntitlementResponseBody extends SignedEntitlementToken {
  ok: true;
  status: "active";
  sponsors_enabled: boolean;
  allow_byok_override: boolean;
}

export interface SponsorSlotV1 {
  id: string;
  network: "direct" | "carbon" | "ethicalads" | "house";
  creative_type: "native_card" | "webview_html";
  sponsor_name: string;
  headline: string;
  body: string;
  cta_label: string;
  click_url: string;
  disclosure_label: "Sponsored" | "Ad" | "Paid Advertisement" | "Apollo Studio";
  min_view_ms: number;
  rotation_seconds: number;
  max_impressions_per_day: number;
  weight: number;
}

export interface SponsorFeedV1 {
  schema_version: "sponsor_feed_v1";
  feed_version: string;
  publisher: string;
  updated_at: string;
  allowed_click_hosts: string[];
  slots: SponsorSlotV1[];
}

export interface ReleaseCoreManifestV1 {
  version: string;
  filename: string;
  download_url: string;
  estimated_size_mb: number;
  installed_size_mb: number;
  size_bytes: number;
  sha256: string;
  min_os: string;
  [key: string]: unknown;
}

export interface ReleaseModelPackManifestV1 {
  version: string;
  filename: string;
  download_url: string;
  estimated_size_gb: number;
  size_bytes: number;
  sha256: string;
  requires_license: boolean;
  [key: string]: unknown;
}

export interface ReleaseManifestV1 {
  schema_version: number | string;
  latest_version: string;
  download_url: string;
  sha256: string;
  size_bytes: number;
  release_notes: string;
  released_at?: string;
  core: ReleaseCoreManifestV1;
  model_pack: ReleaseModelPackManifestV1;
  [key: string]: unknown;
}

export const DEFAULT_WORKER_ORIGIN = "https://apollo-license-api.liku408.workers.dev";
export const DEFAULT_CORE_INSTALLER_KEY = "ApolloSetup-v1.0.0.exe";
export const DEFAULT_RELEASE_MANIFEST_KEY = "manifest.json";

export function licenseKvKey(licenseKey: string): string {
  return `lic:${normalizeLicenseKey(licenseKey)}`;
}

export function sessionKvKey(sessionId: string): string {
  return `sess:${sessionId.trim()}`;
}

export function subscriptionKvKey(subscriptionId: string): string {
  return `sub:${subscriptionId.trim()}`;
}

export function paymentIntentKvKey(paymentIntentId: string): string {
  return `pi:${paymentIntentId.trim()}`;
}

export function customerKvKey(customerId: string): string {
  return `cust:${customerId.trim()}`;
}

export function eventKvKey(eventId: string): string {
  return `evt:${eventId.trim()}`;
}

export function waitlistKvKey(tier: WaitlistTier, email: string): string {
  return `waitlist:${tier}:${normalizeEmail(email)}`;
}

export function isValidMachineId(raw: unknown): raw is string {
  if (typeof raw !== "string") {
    return false;
  }
  const trimmed = raw.trim();
  return /^[\x21-\x7e]{4,128}$/.test(trimmed);
}

export function sanitizeAppVersion(raw: unknown): string {
  if (typeof raw !== "string") {
    return "1.0.0";
  }
  const trimmed = raw.trim();
  if (!trimmed || trimmed.length > 64 || !/^[\x21-\x7e]+$/.test(trimmed)) {
    return "1.0.0";
  }
  return trimmed;
}

export async function getLicenseRecord(
  env: WorkerEnv,
  rawLicenseKey: string,
): Promise<LicenseRecord | null> {
  if (!isValidLicenseKeyFormat(rawLicenseKey)) {
    return null;
  }
  const raw = await env.APOLLO_LICENSES.get(licenseKvKey(rawLicenseKey));
  if (!raw) {
    return null;
  }
  try {
    const parsed = JSON.parse(raw) as LicenseRecord;
    if (!parsed || typeof parsed.license_key !== "string" || !Array.isArray(parsed.devices)) {
      return null;
    }
    return parsed;
  } catch {
    return null;
  }
}

export async function putLicenseRecord(env: WorkerEnv, record: LicenseRecord): Promise<void> {
  await env.APOLLO_LICENSES.put(licenseKvKey(record.license_key), JSON.stringify(record));
}

export async function getSessionMapping(
  env: WorkerEnv,
  sessionId: string,
): Promise<SessionMappingRecord | null> {
  const trimmed = sessionId.trim();
  if (!trimmed) {
    return null;
  }
  const raw = await env.APOLLO_LICENSES.get(sessionKvKey(trimmed));
  if (!raw) {
    return null;
  }
  try {
    const parsed = JSON.parse(raw) as SessionMappingRecord;
    if (!parsed || typeof parsed.license_key !== "string") {
      return null;
    }
    return parsed;
  } catch {
    return null;
  }
}

export async function mintUniqueLicenseKey(
  env: WorkerEnv,
  prefix: LicenseKeyPrefix,
): Promise<string> {
  for (let attempt = 0; attempt < 5; attempt += 1) {
    const candidate = generateLicenseKey(prefix);
    const existing = await env.APOLLO_LICENSES.get(licenseKvKey(candidate));
    if (existing === null) {
      return candidate;
    }
  }
  throw new Error("Failed to mint a collision-free license key after 5 attempts");
}

export async function findLicenseKeyByStripeRefs(
  env: WorkerEnv,
  refs: {
    subscriptionId?: string | null;
    paymentIntentId?: string | null;
    customerId?: string | null;
  },
): Promise<string | null> {
  if (refs.subscriptionId) {
    const key = await env.APOLLO_LICENSES.get(subscriptionKvKey(refs.subscriptionId));
    if (key) {
      return normalizeLicenseKey(key);
    }
  }
  if (refs.paymentIntentId) {
    const key = await env.APOLLO_LICENSES.get(paymentIntentKvKey(refs.paymentIntentId));
    if (key) {
      return normalizeLicenseKey(key);
    }
  }
  if (refs.customerId) {
    const key = await env.APOLLO_LICENSES.get(customerKvKey(refs.customerId));
    if (key) {
      return normalizeLicenseKey(key);
    }
  }
  return null;
}

async function buildSignedEntitlementResponse(
  env: WorkerEnv,
  record: LicenseRecord,
  machineId: string,
  nowEpochSec: number,
): Promise<ServiceResult<EntitlementResponseBody | Record<string, unknown>>> {
  const signingSecret = env.LICENSE_SIGNING_SECRET;
  if (!signingSecret) {
    return {
      status: 503,
      body: {
        ok: false,
        error: "signing_secret_not_configured",
        message: "License signing secret is not configured on this worker.",
      },
    };
  }

  const issuedAt = Math.floor(nowEpochSec);
  const offlineGraceUntil = issuedAt + OFFLINE_GRACE_SECONDS;

  const signed = await signEntitlementToken(
    {
      schema_version: 1,
      contract: "entitlement_v1",
      license_key: record.license_key,
      plan_tier: record.plan_tier,
      billing_type: record.billing_type,
      max_devices: record.max_devices,
      active_devices: record.devices.length,
      machine_id: machineId,
      issued_at: issuedAt,
      offline_grace_until: offlineGraceUntil,
      excludes_api_credits: record.excludes_api_credits,
    },
    signingSecret,
  );

  return {
    status: 200,
    body: {
      ok: true,
      status: "active",
      sponsors_enabled: record.plan_tier === "free",
      allow_byok_override: true,
      ...signed,
    },
  };
}

/**
 * POST /v1/license/activate
 * Validates active status, enforces max_devices <= 3 (idempotent if machine_id already bound),
 * persists in KV, and returns a signed 30-day offline entitlement_v1 token.
 */
export async function activateLicense(
  env: WorkerEnv,
  input: { license_key?: unknown; machine_id?: unknown; app_version?: unknown },
  nowEpochSec: number = Math.floor(Date.now() / 1000),
): Promise<ServiceResult<Record<string, unknown> | EntitlementResponseBody>> {
  if (typeof input.license_key !== "string" || !isValidLicenseKeyFormat(input.license_key)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_license_key_format",
        message: "Expected license key formatted like APOLLO-PRO-XXXX-XXXX-XXXX.",
      },
    };
  }
  if (!isValidMachineId(input.machine_id)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_machine_id",
        message: "A valid machine_id (4-128 printable ASCII characters) is required.",
      },
    };
  }

  const normalizedKey = normalizeLicenseKey(input.license_key);
  const machineId = input.machine_id.trim();
  const appVersion = sanitizeAppVersion(input.app_version);
  const now = Math.floor(nowEpochSec);

  const record = await getLicenseRecord(env, normalizedKey);
  if (!record) {
    return {
      status: 404,
      body: {
        ok: false,
        error: "license_not_found",
        message: "License key not found.",
      },
    };
  }

  if (record.status === "revoked" || record.status === "canceled") {
    return {
      status: 403,
      body: {
        ok: false,
        error: "revoked",
        status: record.status,
        message: "This license has been canceled or revoked.",
      },
    };
  }

  if (record.status === "past_due") {
    return {
      status: 403,
      body: {
        ok: false,
        error: "past_due",
        status: record.status,
        message: "Subscription payment is past due. Please update billing details.",
      },
    };
  }

  const maxDevices = Math.min(Math.max(record.max_devices || MAX_DEVICES_DEFAULT, 1), MAX_DEVICES_DEFAULT);
  record.max_devices = maxDevices;

  const existing = record.devices.find((d) => d.machine_id === machineId);
  if (existing) {
    existing.app_version = appVersion;
    existing.last_verified_at = now;
    record.updated_at = now;
    await putLicenseRecord(env, record);
    return buildSignedEntitlementResponse(env, record, machineId, now);
  }

  if (record.devices.length >= maxDevices) {
    return {
      status: 409,
      body: {
        ok: false,
        error: "device_limit_reached",
        active_devices: record.devices.length,
        max_devices: maxDevices,
        message: `Device limit reached (${record.devices.length}/${maxDevices}). Deactivate another PC in Apollo Settings first.`,
      },
    };
  }

  record.devices.push({
    machine_id: machineId,
    app_version: appVersion,
    activated_at: now,
    last_verified_at: now,
  });
  record.updated_at = now;
  await putLicenseRecord(env, record);

  return buildSignedEntitlementResponse(env, record, machineId, now);
}

/**
 * POST /v1/license/verify
 * Refreshes the 30-day signed offline entitlement_v1 token if license is active and machine_id is bound.
 * Returns 403 `revoked` if canceled or refunded.
 */
export async function verifyLicense(
  env: WorkerEnv,
  input: { license_key?: unknown; machine_id?: unknown; app_version?: unknown },
  nowEpochSec: number = Math.floor(Date.now() / 1000),
): Promise<ServiceResult<Record<string, unknown> | EntitlementResponseBody>> {
  if (typeof input.license_key !== "string" || !isValidLicenseKeyFormat(input.license_key)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_license_key_format",
        message: "Expected license key formatted like APOLLO-PRO-XXXX-XXXX-XXXX.",
      },
    };
  }
  if (!isValidMachineId(input.machine_id)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_machine_id",
        message: "A valid machine_id is required.",
      },
    };
  }

  const normalizedKey = normalizeLicenseKey(input.license_key);
  const machineId = input.machine_id.trim();
  const now = Math.floor(nowEpochSec);

  const record = await getLicenseRecord(env, normalizedKey);
  if (!record) {
    return {
      status: 404,
      body: {
        ok: false,
        error: "license_not_found",
        message: "License key not found.",
      },
    };
  }

  if (record.status === "revoked" || record.status === "canceled") {
    return {
      status: 403,
      body: {
        ok: false,
        error: "revoked",
        status: record.status,
        message: "This license has been canceled or revoked.",
      },
    };
  }

  if (record.status === "past_due") {
    return {
      status: 403,
      body: {
        ok: false,
        error: "past_due",
        status: record.status,
        message: "Subscription payment is past due.",
      },
    };
  }

  const bound = record.devices.find((d) => d.machine_id === machineId);
  if (!bound) {
    return {
      status: 403,
      body: {
        ok: false,
        error: "device_not_bound",
        active_devices: record.devices.length,
        max_devices: record.max_devices,
        message: "This device is not currently activated on this license.",
      },
    };
  }

  bound.last_verified_at = now;
  if (typeof input.app_version === "string" && input.app_version.trim()) {
    bound.app_version = sanitizeAppVersion(input.app_version);
  }
  record.updated_at = now;
  await putLicenseRecord(env, record);

  return buildSignedEntitlementResponse(env, record, machineId, now);
}

/**
 * POST /v1/license/deactivate
 * Removes machine_id from bound devices so the user can move the license to another PC.
 */
export async function deactivateLicense(
  env: WorkerEnv,
  input: { license_key?: unknown; machine_id?: unknown },
  nowEpochSec: number = Math.floor(Date.now() / 1000),
): Promise<ServiceResult> {
  if (typeof input.license_key !== "string" || !isValidLicenseKeyFormat(input.license_key)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_license_key_format",
        message: "Expected license key formatted like APOLLO-PRO-XXXX-XXXX-XXXX.",
      },
    };
  }
  if (!isValidMachineId(input.machine_id)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_machine_id",
        message: "A valid machine_id is required.",
      },
    };
  }

  const normalizedKey = normalizeLicenseKey(input.license_key);
  const machineId = input.machine_id.trim();
  const now = Math.floor(nowEpochSec);

  const record = await getLicenseRecord(env, normalizedKey);
  if (!record) {
    return {
      status: 404,
      body: {
        ok: false,
        error: "license_not_found",
        message: "License key not found.",
      },
    };
  }

  const prevCount = record.devices.length;
  record.devices = record.devices.filter((d) => d.machine_id !== machineId);
  const removed = record.devices.length < prevCount;

  if (removed) {
    record.updated_at = now;
    await putLicenseRecord(env, record);
  }

  return {
    status: 200,
    body: {
      ok: true,
      deactivated: true,
      removed,
      license_key: record.license_key,
      machine_id: machineId,
      active_devices: record.devices.length,
      max_devices: record.max_devices,
    },
  };
}

/**
 * GET /v1/checkout/result?session_id=...
 * Looks up the minted license key created by the Stripe webhook for the Checkout Session.
 */
export async function getCheckoutResult(
  env: WorkerEnv,
  sessionId: string | null,
): Promise<ServiceResult> {
  const trimmed = (sessionId ?? "").trim();
  if (!trimmed || !/^[A-Za-z0-9_-]{8,128}$/.test(trimmed)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_session_id",
        message: "A valid Stripe Checkout session_id query parameter is required.",
      },
    };
  }

  const mapping = await getSessionMapping(env, trimmed);
  if (!mapping) {
    return {
      status: 202,
      body: {
        ok: false,
        pending: true,
        status: "pending",
        session_id: trimmed,
        message: "Checkout payment is still being finalized. Retry in a moment.",
      },
    };
  }

  const record = await getLicenseRecord(env, mapping.license_key);
  if (!record) {
    return {
      status: 404,
      body: {
        ok: false,
        error: "license_not_found",
        session_id: trimmed,
      },
    };
  }

  return {
    status: 200,
    body: {
      ok: true,
      status: "ready",
      session_id: trimmed,
      license_key: record.license_key,
      license_status: record.status,
      plan: record.plan,
      plan_tier: record.plan_tier,
      billing_type: record.billing_type,
      max_devices: record.max_devices,
      active_devices: record.devices.length,
      excludes_api_credits: record.excludes_api_credits,
      customer_portal_available: Boolean(record.stripe_customer_id),
      email_masked: maskEmail(record.customer_email),
    },
  };
}

/**
 * POST /v1/waitlist
 * Validates email and tier ("studio" | "developer") and stores cleanly in KV.
 */
export async function subscribeWaitlist(
  env: WorkerEnv,
  input: { email?: unknown; tier?: unknown },
  nowEpochSec: number = Math.floor(Date.now() / 1000),
): Promise<ServiceResult> {
  const tierRaw = typeof input.tier === "string" ? input.tier.trim().toLowerCase() : "";
  if (tierRaw !== "studio" && tierRaw !== "developer") {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_waitlist_tier",
        allowed_tiers: ["studio", "developer"],
        message: 'Waitlist tier must be "studio" or "developer".',
      },
    };
  }

  if (typeof input.email !== "string" || !isValidEmail(input.email)) {
    return {
      status: 400,
      body: {
        ok: false,
        error: "invalid_email",
        message: "Please provide a valid email address.",
      },
    };
  }

  const email = normalizeEmail(input.email);
  const tier: WaitlistTier = tierRaw;
  const key = waitlistKvKey(tier, email);
  const existing = await env.APOLLO_LICENSES.get(key);

  const record: WaitlistRecord = {
    email,
    tier,
    created_at: Math.floor(nowEpochSec),
    source: "web",
  };
  await env.APOLLO_LICENSES.put(key, JSON.stringify(record));

  return {
    status: 200,
    body: {
      ok: true,
      status: "subscribed",
      already_subscribed: existing !== null,
      tier,
      email,
    },
  };
}

/**
 * Validates `X-Apollo-License-Key` header for R2 Model Pack downloads.
 */
export async function validateDownloadLicense(
  env: WorkerEnv,
  rawHeaderKey: string | null,
): Promise<{ authorized: true; record: LicenseRecord } | { authorized: false; error: ServiceResult }> {
  if (!rawHeaderKey || !rawHeaderKey.trim()) {
    return {
      authorized: false,
      error: {
        status: 401,
        body: {
          ok: false,
          error: "license_key_required",
          message: "Provide an active Apollo Pro or Founder key in the X-Apollo-License-Key header.",
        },
      },
    };
  }

  if (!isValidLicenseKeyFormat(rawHeaderKey)) {
    return {
      authorized: false,
      error: {
        status: 403,
        body: {
          ok: false,
          error: "invalid_license_key_format",
          message: "License key format is invalid.",
        },
      },
    };
  }

  const record = await getLicenseRecord(env, rawHeaderKey);
  if (!record) {
    return {
      authorized: false,
      error: {
        status: 403,
        body: {
          ok: false,
          error: "license_not_found",
          message: "License key not recognized.",
        },
      },
    };
  }

  if (record.status !== "active") {
    return {
      authorized: false,
      error: {
        status: 403,
        body: {
          ok: false,
          error: record.status === "past_due" ? "past_due" : "revoked",
          status: record.status,
          message: "License is not active for offline model pack downloads.",
        },
      },
    };
  }

  if (record.plan_tier !== "pro" && record.plan_tier !== "studio") {
    return {
      authorized: false,
      error: {
        status: 403,
        body: {
          ok: false,
          error: "plan_not_eligible",
          plan_tier: record.plan_tier,
          message: "Apollo Pro or Studio license is required for offline model pack downloads.",
        },
      },
    };
  }

  return { authorized: true, record };
}

/**
 * Built-in fallback `sponsor_feed_v1` matching `juce/Source/Application/SponsorFeedTypes.h` 100%.
 * Pure ASCII, HTTPS click URLs on allowlisted hosts, FTC-compliant disclosure labels,
 * min_view_ms >= 1000, rotation_seconds >= 30.
 */
export function buildDefaultSponsorFeed(): SponsorFeedV1 {
  return {
    schema_version: "sponsor_feed_v1",
    feed_version: "1.0.0",
    publisher: "LikuLabs",
    updated_at: "2026-12-17T00:00:00Z",
    allowed_click_hosts: [
      "likulabs-apollo.pages.dev",
      "apollo.likulabs.cloud",
      "apollo.likulabs.com",
      "likulabs.com",
      "pluginboutique.com",
      "splice.com",
      "sweetwater.com",
      "native-instruments.com",
      "distrokid.com",
      "landr.com",
    ],
    slots: [
      {
        id: "house_apollo_pro_holiday",
        network: "house",
        creative_type: "native_card",
        sponsor_name: "Apollo Pro",
        headline: "Go Ad-Free + Unlock Offline Gemma 4 & ACE-Step Models",
        body: "Upgrade to Apollo Pro ($9/mo, $79/yr) or Founder's Holiday Lifetime ($99) for zero sponsor cards, 12.7 GB offline models, and 3-PC licensing.",
        cta_label: "View Apollo Pro ->",
        click_url:
          "https://apollo.likulabs.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_apollo_pro_holiday#pricing",
        disclosure_label: "Apollo Studio",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 24,
        weight: 140,
      },
      {
        id: "house_apollo_studio_waitlist",
        network: "house",
        creative_type: "native_card",
        sponsor_name: "Apollo Studio",
        headline: "Unified Apollo API Credits - Early Access Waitlist",
        body: "Join the Apollo Studio ($24/mo) waitlist for Ad-Free Pro plus pooled monthly routing across OpenAI, Anthropic, xAI, and Google.",
        cta_label: "Join Waitlist ->",
        click_url:
          "https://apollo.likulabs.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_apollo_studio_waitlist#pricing",
        disclosure_label: "Apollo Studio",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 24,
        weight: 110,
      },
      {
        id: "partner_plugin_boutique",
        network: "direct",
        creative_type: "native_card",
        sponsor_name: "Plugin Boutique",
        headline: "Explore VST3 Synths, Mix Tools & Studio Deals",
        body: "Discover curated mixing plugins, virtual instruments, and producer bundles ready for your DAW.",
        cta_label: "Browse Plugins ->",
        click_url:
          "https://www.pluginboutique.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=partner_plugin_boutique",
        disclosure_label: "Sponsored",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 6,
        weight: 100,
      },
      {
        id: "partner_splice",
        network: "direct",
        creative_type: "native_card",
        sponsor_name: "Splice",
        headline: "Royalty-Free Drums, Loops & Vocal One-Shots",
        body: "Layer studio-recorded samples and percussion textures alongside your Apollo MIDI and stems.",
        cta_label: "Explore Sounds ->",
        click_url:
          "https://splice.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=partner_splice",
        disclosure_label: "Sponsored",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 6,
        weight: 100,
      },
      {
        id: "partner_sweetwater",
        network: "direct",
        creative_type: "native_card",
        sponsor_name: "Sweetwater",
        headline: "Studio Monitors, Audio Interfaces & MIDI Controllers",
        body: "Upgrade your monitoring chain and tactile hardware with dedicated pro-audio support.",
        cta_label: "Shop Studio Gear ->",
        click_url:
          "https://www.sweetwater.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=partner_sweetwater",
        disclosure_label: "Sponsored",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 6,
        weight: 100,
      },
      {
        id: "partner_native_instruments",
        network: "direct",
        creative_type: "native_card",
        sponsor_name: "Native Instruments",
        headline: "Komplete Instruments, Expansions & Kontrol Keyboards",
        body: "Expand your palette with flagship sampled acoustic ensembles, analog synths, and studio effects.",
        cta_label: "Explore Komplete ->",
        click_url:
          "https://www.native-instruments.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=partner_native_instruments",
        disclosure_label: "Sponsored",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 6,
        weight: 100,
      },
      {
        id: "partner_distrokid",
        network: "direct",
        creative_type: "native_card",
        sponsor_name: "DistroKid",
        headline: "Release Your Apollo Tracks to Spotify & Apple Music",
        body: "Upload finished masters to major streaming platforms quickly while keeping 100% of your royalties.",
        cta_label: "Distribute Music ->",
        click_url:
          "https://distrokid.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=partner_distrokid",
        disclosure_label: "Sponsored",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 6,
        weight: 100,
      },
      {
        id: "partner_landr",
        network: "direct",
        creative_type: "native_card",
        sponsor_name: "LANDR",
        headline: "Instant Mastering, Samples & Studio Collaboration",
        body: "Polish your stereo mixes for streaming loudness and reference your bounced Apollo stems in seconds.",
        cta_label: "Explore LANDR ->",
        click_url:
          "https://www.landr.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=partner_landr",
        disclosure_label: "Sponsored",
        min_view_ms: 1000,
        rotation_seconds: 30,
        max_impressions_per_day: 6,
        weight: 100,
      },
    ],
  };
}

/**
 * Loads `sponsor_feed_v1.json` from R2 if present and valid; otherwise serves the built-in fallback.
 */
export async function getSponsorFeed(
  env: WorkerEnv,
): Promise<{ feed: SponsorFeedV1; source: "r2" | "fallback" }> {
  const objectKey = (env.SPONSOR_FEED_OBJECT_KEY || "sponsor_feed_v1.json").trim();
  try {
    const obj = await env.APOLLO_DOWNLOADS.get(objectKey);
    if (obj) {
      const text = await obj.text();
      const parsed = JSON.parse(text) as Partial<SponsorFeedV1>;
      if (
        parsed &&
        parsed.schema_version === "sponsor_feed_v1" &&
        Array.isArray(parsed.slots) &&
        parsed.slots.length > 0
      ) {
        return { feed: parsed as SponsorFeedV1, source: "r2" };
      }
    }
  } catch (err) {
    console.error(
      JSON.stringify({
        message: "sponsor_feed_r2_fallback",
        object_key: objectKey,
        error: err instanceof Error ? err.message : String(err),
      }),
    );
  }
  return { feed: buildDefaultSponsorFeed(), source: "fallback" };
}

function isPlainRecord(value: unknown): value is Record<string, unknown> {
  return Boolean(value) && typeof value === "object" && !Array.isArray(value);
}

function asNonEmptyString(value: unknown): string | null {
  if (typeof value !== "string") {
    return null;
  }
  const trimmed = value.trim();
  return trimmed.length > 0 ? trimmed : null;
}

function asNonNegativeInt(value: unknown): number | null {
  if (typeof value !== "number" || !Number.isFinite(value) || value < 0) {
    return null;
  }
  return Math.floor(value);
}

function asPositiveNumber(value: unknown): number | null {
  if (typeof value !== "number" || !Number.isFinite(value) || value <= 0) {
    return null;
  }
  return value;
}

/**
 * Strictly validates that an R2 filename / object key is a single safe path segment
 * with no directory traversal (`..`), slashes (`/` or `\`), whitespace, or header-breaking chars.
 */
export function sanitizeSinglePathSegment(raw: unknown): string | null {
  if (typeof raw !== "string") {
    return null;
  }
  const trimmed = raw.trim();
  if (!trimmed || trimmed.includes("..") || trimmed.includes("/") || trimmed.includes("\\")) {
    return null;
  }
  if (!/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/.test(trimmed)) {
    return null;
  }
  return trimmed;
}

function isProtectedModelPackKey(candidate: string, env: WorkerEnv): boolean {
  const normalized = candidate.toLowerCase();
  const protectedKeys = new Set<string>([
    "apollo-offline-models-v1.0.0.zip",
    "model_pack_manifest.json",
  ]);
  for (const configured of [env.MODEL_PACK_OBJECT_KEY, env.MODEL_PACK_MANIFEST_KEY]) {
    if (configured) {
      const trimmed = configured.trim().toLowerCase();
      if (trimmed) {
        protectedKeys.add(trimmed);
        const basename = trimmed.split("/").pop();
        if (basename) {
          protectedKeys.add(basename);
        }
      }
    }
  }
  return protectedKeys.has(normalized);
}

/**
 * Built-in fallback release manifest served by `GET /v1/manifest` before `manifest.json`
 * is uploaded to the private `apollo-downloads` R2 bucket.
 * Compatible with both Apollo Desktop `UpdateManager.h` (top-level fields) and
 * `likulabs-apollo.pages.dev` (`core` and `model_pack` sections).
 */
export function buildDefaultReleaseManifest(): ReleaseManifestV1 {
  return {
    schema_version: 1,
    latest_version: "1.0.0",
    download_url: `${DEFAULT_WORKER_ORIGIN}/v1/downloads/core`,
    sha256: "PENDING_RELEASE_BUILD",
    size_bytes: 0,
    release_notes: "Apollo v1.0.0 Holiday Launch Release",
    core: {
      version: "1.0.0",
      filename: DEFAULT_CORE_INSTALLER_KEY,
      download_url: `${DEFAULT_WORKER_ORIGIN}/v1/downloads/core`,
      estimated_size_mb: 350,
      installed_size_mb: 950,
      size_bytes: 0,
      sha256: "PENDING_RELEASE_BUILD",
      min_os: "Windows 10 (21H2+) / Windows 11 64-bit",
    },
    model_pack: {
      version: "1.0.0",
      filename: "Apollo-Offline-Models-v1.0.0.zip",
      download_url: `${DEFAULT_WORKER_ORIGIN}/v1/downloads/model-pack`,
      estimated_size_gb: 12.7,
      size_bytes: 0,
      sha256: "PENDING_MODEL_PACK_BUILD",
      requires_license: true,
    },
  };
}

function normalizeReleaseManifest(parsed: Record<string, unknown>): ReleaseManifestV1 {
  const fallback = buildDefaultReleaseManifest();
  const rawBundles = isPlainRecord(parsed.bundles) ? parsed.bundles : null;
  const rawCore = isPlainRecord(parsed.core)
    ? parsed.core
    : rawBundles && isPlainRecord(rawBundles.core)
      ? rawBundles.core
      : null;
  const rawModelPack = isPlainRecord(parsed.model_pack)
    ? parsed.model_pack
    : rawBundles && isPlainRecord(rawBundles.offline_models)
      ? rawBundles.offline_models
      : null;

  const latestVersion =
    asNonEmptyString(parsed.latest_version) ??
    asNonEmptyString(rawCore?.version) ??
    asNonEmptyString(parsed.version) ??
    fallback.latest_version;

  const coreDownloadUrl =
    asNonEmptyString(rawCore?.download_url) ??
    asNonEmptyString(parsed.download_url) ??
    asNonEmptyString(rawCore?.url) ??
    fallback.core.download_url;

  const topDownloadUrl = asNonEmptyString(parsed.download_url) ?? coreDownloadUrl;

  const coreSha256 =
    asNonEmptyString(rawCore?.sha256) ??
    asNonEmptyString(parsed.sha256) ??
    fallback.core.sha256;

  const topSha256 = asNonEmptyString(parsed.sha256) ?? coreSha256;

  const coreSizeBytes =
    asNonNegativeInt(rawCore?.size_bytes) ??
    asNonNegativeInt(parsed.size_bytes) ??
    fallback.core.size_bytes;

  const topSizeBytes = asNonNegativeInt(parsed.size_bytes) ?? coreSizeBytes;

  const releaseNotes = asNonEmptyString(parsed.release_notes) ?? fallback.release_notes;

  const coreFilename = sanitizeSinglePathSegment(rawCore?.filename) ?? fallback.core.filename;
  const modelPackFilename =
    sanitizeSinglePathSegment(rawModelPack?.filename) ?? fallback.model_pack.filename;

  const core: ReleaseCoreManifestV1 = {
    ...(rawCore ?? {}),
    version: asNonEmptyString(rawCore?.version) ?? latestVersion,
    filename: coreFilename,
    download_url: coreDownloadUrl,
    estimated_size_mb:
      asPositiveNumber(rawCore?.estimated_size_mb) ?? fallback.core.estimated_size_mb,
    installed_size_mb:
      asPositiveNumber(rawCore?.installed_size_mb) ?? fallback.core.installed_size_mb,
    size_bytes: coreSizeBytes,
    sha256: coreSha256,
    min_os:
      asNonEmptyString(rawCore?.min_os) ??
      asNonEmptyString(parsed.minimum_os) ??
      fallback.core.min_os,
  };

  const modelPack: ReleaseModelPackManifestV1 = {
    ...(rawModelPack ?? {}),
    version: asNonEmptyString(rawModelPack?.version) ?? latestVersion,
    filename: modelPackFilename,
    download_url:
      asNonEmptyString(rawModelPack?.download_url) ?? fallback.model_pack.download_url,
    estimated_size_gb:
      asPositiveNumber(rawModelPack?.estimated_size_gb) ?? fallback.model_pack.estimated_size_gb,
    size_bytes: asNonNegativeInt(rawModelPack?.size_bytes) ?? fallback.model_pack.size_bytes,
    sha256: asNonEmptyString(rawModelPack?.sha256) ?? fallback.model_pack.sha256,
    requires_license:
      typeof rawModelPack?.requires_license === "boolean"
        ? rawModelPack.requires_license
        : true,
  };

  const schemaVersion =
    typeof parsed.schema_version === "number" || typeof parsed.schema_version === "string"
      ? parsed.schema_version
      : fallback.schema_version;

  return {
    ...parsed,
    schema_version: schemaVersion,
    latest_version: latestVersion,
    download_url: topDownloadUrl,
    sha256: topSha256,
    size_bytes: topSizeBytes,
    release_notes: releaseNotes,
    core,
    model_pack: modelPack,
  };
}

/**
 * Loads `manifest.json` from private R2 if present and valid JSON; otherwise serves the
 * built-in fallback release manifest with all top-level updater and nested website fields.
 */
export async function getReleaseManifest(
  env: WorkerEnv,
): Promise<{ manifest: ReleaseManifestV1; source: "r2" | "fallback" }> {
  const objectKey = (env.RELEASE_MANIFEST_OBJECT_KEY || DEFAULT_RELEASE_MANIFEST_KEY).trim();
  try {
    const obj = await env.APOLLO_DOWNLOADS.get(objectKey);
    if (obj) {
      const text = await obj.text();
      const parsed = JSON.parse(text) as unknown;
      if (isPlainRecord(parsed)) {
        return { manifest: normalizeReleaseManifest(parsed), source: "r2" };
      }
    }
  } catch (err) {
    console.error(
      JSON.stringify({
        message: "release_manifest_r2_fallback",
        object_key: objectKey,
        error: err instanceof Error ? err.message : String(err),
      }),
    );
  }
  return { manifest: buildDefaultReleaseManifest(), source: "fallback" };
}

/**
 * Resolves the private-R2 object key for the public Apollo Core installer (`GET /v1/downloads/core`).
 * Prefers a sanitized single-segment `manifest.core.filename` from R2 `manifest.json` when present,
 * falling back to `env.CORE_INSTALLER_R2_KEY || "ApolloSetup-v1.0.0.exe"`.
 * Strictly refuses path traversal (`..`, `/`, `\`) and protected Bundle 2 model-pack keys.
 */
export async function resolveCoreInstallerKey(env: WorkerEnv): Promise<string> {
  const manifestKey = (env.RELEASE_MANIFEST_OBJECT_KEY || DEFAULT_RELEASE_MANIFEST_KEY).trim();
  try {
    const obj = await env.APOLLO_DOWNLOADS.get(manifestKey);
    if (obj) {
      const parsed = JSON.parse(await obj.text()) as unknown;
      if (isPlainRecord(parsed)) {
        const rawBundles = isPlainRecord(parsed.bundles) ? parsed.bundles : null;
        const rawCore = isPlainRecord(parsed.core)
          ? parsed.core
          : rawBundles && isPlainRecord(rawBundles.core)
            ? rawBundles.core
            : null;
        const manifestFilename = sanitizeSinglePathSegment(rawCore?.filename);
        if (manifestFilename && !isProtectedModelPackKey(manifestFilename, env)) {
          return manifestFilename;
        }
      }
    }
  } catch (err) {
    console.error(
      JSON.stringify({
        message: "core_installer_manifest_lookup_fallback",
        object_key: manifestKey,
        error: err instanceof Error ? err.message : String(err),
      }),
    );
  }

  const envKey = sanitizeSinglePathSegment(env.CORE_INSTALLER_R2_KEY);
  if (envKey && !isProtectedModelPackKey(envKey, env)) {
    return envKey;
  }

  return DEFAULT_CORE_INSTALLER_KEY;
}
