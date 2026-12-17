/**
 * Pure Web Crypto security utilities for Apollo License API.
 * Runs natively on Cloudflare Workers and Node.js 22+ with zero npm runtime dependencies.
 */

const TEXT_ENCODER = new TextEncoder();

// Unambiguous Crockford Base32 alphabet (32 symbols -> 5 bits per char, zero modulo bias).
// Excludes I, L, O, U to avoid visual confusion (0/O, 1/I/L) and accidental words.
const CROCKFORD_ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

const LICENSE_KEY_REGEX = /^APOLLO-(PRO|FND|STD)-[A-Z0-9]{4}-[A-Z0-9]{4}-[A-Z0-9]{4}$/;

export type LicenseKeyPrefix = "PRO" | "FND" | "STD";
export type EntitlementPlanTier = "free" | "pro" | "studio";
export type EntitlementBillingType = "free" | "monthly" | "annual" | "lifetime_v1";

export interface EntitlementPayload {
  schema_version: 1;
  contract: "entitlement_v1";
  license_key: string;
  plan_tier: EntitlementPlanTier;
  billing_type: EntitlementBillingType;
  max_devices: number;
  active_devices: number;
  machine_id: string;
  issued_at: number;
  offline_grace_until: number;
  excludes_api_credits: boolean;
}

export interface SignedEntitlementToken extends EntitlementPayload {
  signature: string;
}

export interface StripeSignatureVerifyResult {
  valid: boolean;
  timestamp?: number;
  reason?: string;
}

export interface EntitlementVerifyResult {
  valid: boolean;
  expired?: boolean;
  reason?: string;
}

interface CloudflareSubtleCrypto extends SubtleCrypto {
  timingSafeEqual?: (a: ArrayBuffer | ArrayBufferView, b: ArrayBuffer | ArrayBufferView) => boolean;
}

function bytesToHex(bytes: Uint8Array): string {
  let out = "";
  for (let i = 0; i < bytes.length; i += 1) {
    out += bytes[i].toString(16).padStart(2, "0");
  }
  return out;
}

function bytesToBase64Url(bytes: Uint8Array): string {
  let binary = "";
  for (let i = 0; i < bytes.length; i += 1) {
    binary += String.fromCharCode(bytes[i]);
  }
  return btoa(binary).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/g, "");
}

/**
 * Constant-time string comparison.
 * Always hashes both inputs to fixed-size SHA-256 digests first so length differences
 * never short-circuit or leak timing information. Uses Cloudflare Workers' native
 * crypto.subtle.timingSafeEqual when available, falling back to constant-time XOR in Node.
 */
export async function timingSafeEqualStrings(a: string, b: string): Promise<boolean> {
  const [digestA, digestB] = await Promise.all([
    crypto.subtle.digest("SHA-256", TEXT_ENCODER.encode(a)),
    crypto.subtle.digest("SHA-256", TEXT_ENCODER.encode(b)),
  ]);

  const subtle = crypto.subtle as CloudflareSubtleCrypto;
  if (typeof subtle.timingSafeEqual === "function") {
    return subtle.timingSafeEqual(digestA, digestB);
  }

  const viewA = new Uint8Array(digestA);
  const viewB = new Uint8Array(digestB);
  let diff = 0;
  for (let i = 0; i < viewA.length; i += 1) {
    diff |= viewA[i] ^ viewB[i];
  }
  return diff === 0;
}

/**
 * Computes raw HMAC-SHA256 bytes using the Web Crypto API.
 */
export async function hmacSha256Bytes(secret: string, message: string): Promise<Uint8Array> {
  if (!secret) {
    throw new Error("HMAC signing secret must not be empty");
  }
  const key = await crypto.subtle.importKey(
    "raw",
    TEXT_ENCODER.encode(secret),
    { name: "HMAC", hash: "SHA-256" },
    false,
    ["sign"],
  );
  const signature = await crypto.subtle.sign("HMAC", key, TEXT_ENCODER.encode(message));
  return new Uint8Array(signature);
}

export async function hmacSha256Hex(secret: string, message: string): Promise<string> {
  const bytes = await hmacSha256Bytes(secret, message);
  return bytesToHex(bytes);
}

export async function hmacSha256Base64Url(secret: string, message: string): Promise<string> {
  const bytes = await hmacSha256Bytes(secret, message);
  return bytesToBase64Url(bytes);
}

/**
 * Generates a Stripe-Signature header value (`t=<ts>,v1=<hex>`) for deterministic testing
 * and signing parity with Stripe webhooks.
 */
export async function computeStripeWebhookSignature(
  rawBody: string,
  secret: string,
  timestampSec: number,
): Promise<string> {
  const ts = Math.floor(timestampSec);
  const signedPayload = `${ts}.${rawBody}`;
  const v1 = await hmacSha256Hex(secret, signedPayload);
  return `t=${ts},v1=${v1}`;
}

/**
 * Verifies a Stripe Webhook `Stripe-Signature` header using HMAC-SHA256,
 * replay timestamp tolerance (default <= 300s), and constant-time comparison.
 */
export async function verifyStripeWebhookSignature(
  rawBody: string,
  signatureHeader: string | null,
  webhookSecret: string,
  nowEpochSec: number = Math.floor(Date.now() / 1000),
  toleranceSeconds: number = 300,
): Promise<StripeSignatureVerifyResult> {
  if (!webhookSecret) {
    return { valid: false, reason: "missing_webhook_secret" };
  }
  if (!signatureHeader || !signatureHeader.trim()) {
    return { valid: false, reason: "missing_signature_header" };
  }

  let timestampRaw: string | null = null;
  const v1Signatures: string[] = [];

  for (const rawPart of signatureHeader.split(",")) {
    const part = rawPart.trim();
    if (!part) {
      continue;
    }
    const eqIdx = part.indexOf("=");
    if (eqIdx <= 0) {
      continue;
    }
    const key = part.slice(0, eqIdx).trim();
    const val = part.slice(eqIdx + 1).trim();
    if (key === "t" && timestampRaw === null) {
      timestampRaw = val;
    } else if (key === "v1" && val.length > 0) {
      v1Signatures.push(val.toLowerCase());
    }
  }

  if (!timestampRaw || !/^\d+$/.test(timestampRaw)) {
    return { valid: false, reason: "invalid_timestamp" };
  }
  if (v1Signatures.length === 0) {
    return { valid: false, reason: "missing_v1_signature" };
  }

  const timestamp = Number.parseInt(timestampRaw, 10);
  if (!Number.isSafeInteger(timestamp)) {
    return { valid: false, reason: "invalid_timestamp" };
  }

  const ageSeconds = Math.abs(Math.floor(nowEpochSec) - timestamp);
  if (ageSeconds > toleranceSeconds) {
    return { valid: false, timestamp, reason: "timestamp_out_of_tolerance" };
  }

  const signedPayload = `${timestampRaw}.${rawBody}`;
  const expectedHex = await hmacSha256Hex(webhookSecret, signedPayload);

  // Evaluate all v1 candidates without early break on mismatch so key rotation works cleanly.
  let matched = false;
  for (const candidate of v1Signatures) {
    if (await timingSafeEqualStrings(candidate, expectedHex)) {
      matched = true;
    }
  }

  if (!matched) {
    return { valid: false, timestamp, reason: "signature_mismatch" };
  }

  return { valid: true, timestamp };
}

/**
 * Generates a high-entropy license key formatted as:
 *   APOLLO-PRO-XXXX-XXXX-XXXX (monthly/annual)
 *   APOLLO-FND-XXXX-XXXX-XXXX (Founder's Holiday Lifetime)
 *   APOLLO-STD-XXXX-XXXX-XXXX (Studio)
 *
 * Uses crypto.getRandomValues with 32-character Crockford Base32 (60 bits of unbiased entropy).
 */
export function generateLicenseKey(prefix: LicenseKeyPrefix): string {
  const bytes = new Uint8Array(12);
  crypto.getRandomValues(bytes);

  let raw = "";
  for (let i = 0; i < bytes.length; i += 1) {
    raw += CROCKFORD_ALPHABET[bytes[i] & 0x1f];
  }

  return `APOLLO-${prefix}-${raw.slice(0, 4)}-${raw.slice(4, 8)}-${raw.slice(8, 12)}`;
}

export function normalizeLicenseKey(rawKey: string): string {
  return rawKey.trim().toUpperCase();
}

export function isValidLicenseKeyFormat(rawKey: string): boolean {
  if (typeof rawKey !== "string") {
    return false;
  }
  return LICENSE_KEY_REGEX.test(normalizeLicenseKey(rawKey));
}

export function maskLicenseKey(rawKey: string): string {
  const norm = normalizeLicenseKey(rawKey);
  if (!LICENSE_KEY_REGEX.test(norm)) {
    return "APOLLO-***-****-****-****";
  }
  const parts = norm.split("-");
  return `${parts[0]}-${parts[1]}-****-****-${parts[4]}`;
}

export function normalizeEmail(raw: string): string {
  return raw.trim().toLowerCase();
}

export function isValidEmail(raw: string): boolean {
  if (typeof raw !== "string") {
    return false;
  }
  const email = normalizeEmail(raw);
  if (email.length < 5 || email.length > 254) {
    return false;
  }
  if (/[\s\x00-\x1f\x7f]/.test(email)) {
    return false;
  }
  const atIdx = email.indexOf("@");
  if (atIdx <= 0 || atIdx !== email.lastIndexOf("@")) {
    return false;
  }
  const local = email.slice(0, atIdx);
  const domain = email.slice(atIdx + 1);
  if (local.length > 64 || domain.length < 3 || domain.startsWith(".") || domain.endsWith(".")) {
    return false;
  }
  if (!domain.includes(".") || domain.includes("..")) {
    return false;
  }
  const tld = domain.slice(domain.lastIndexOf(".") + 1);
  return tld.length >= 2 && /^[a-z0-9.-]+$/.test(domain);
}

export function maskEmail(raw: string | undefined): string | null {
  if (!raw || !isValidEmail(raw)) {
    return null;
  }
  const norm = normalizeEmail(raw);
  const atIdx = norm.indexOf("@");
  const local = norm.slice(0, atIdx);
  const domain = norm.slice(atIdx + 1);
  const visible = local.length <= 2 ? local.slice(0, 1) : local.slice(0, 2);
  return `${visible}***@${domain}`;
}

/**
 * Deterministic canonical JSON representation of the 11 signed entitlement_v1 fields.
 */
export function canonicalEntitlementJson(payload: EntitlementPayload): string {
  const canonical: EntitlementPayload = {
    schema_version: 1,
    contract: "entitlement_v1",
    license_key: payload.license_key,
    plan_tier: payload.plan_tier,
    billing_type: payload.billing_type,
    max_devices: payload.max_devices,
    active_devices: payload.active_devices,
    machine_id: payload.machine_id,
    issued_at: payload.issued_at,
    offline_grace_until: payload.offline_grace_until,
    excludes_api_credits: payload.excludes_api_credits,
  };
  return JSON.stringify(canonical);
}

/**
 * Signs an `entitlement_v1` payload using HMAC-SHA256 and returns the compact signed JSON envelope.
 */
export async function signEntitlementToken(
  payload: EntitlementPayload,
  signingSecret: string,
): Promise<SignedEntitlementToken> {
  const canonical = canonicalEntitlementJson(payload);
  const mac = await hmacSha256Base64Url(signingSecret, canonical);
  return {
    schema_version: 1,
    contract: "entitlement_v1",
    license_key: payload.license_key,
    plan_tier: payload.plan_tier,
    billing_type: payload.billing_type,
    max_devices: payload.max_devices,
    active_devices: payload.active_devices,
    machine_id: payload.machine_id,
    issued_at: payload.issued_at,
    offline_grace_until: payload.offline_grace_until,
    excludes_api_credits: payload.excludes_api_credits,
    signature: `hmac-sha256:${mac}`,
  };
}

/**
 * Verifies a signed `entitlement_v1` envelope in constant time, with optional offline-grace expiry check.
 */
export async function verifyEntitlementToken(
  token: SignedEntitlementToken,
  signingSecret: string,
  nowEpochSec?: number,
): Promise<EntitlementVerifyResult> {
  if (!token || typeof token !== "object") {
    return { valid: false, reason: "invalid_token_object" };
  }
  if (token.schema_version !== 1 || token.contract !== "entitlement_v1") {
    return { valid: false, reason: "unsupported_contract" };
  }
  if (typeof token.signature !== "string" || !token.signature.startsWith("hmac-sha256:")) {
    return { valid: false, reason: "unsupported_signature_format" };
  }
  if (!signingSecret) {
    return { valid: false, reason: "missing_signing_secret" };
  }

  const canonical = canonicalEntitlementJson(token);
  const expected = `hmac-sha256:${await hmacSha256Base64Url(signingSecret, canonical)}`;
  const sigMatch = await timingSafeEqualStrings(token.signature, expected);
  if (!sigMatch) {
    return { valid: false, reason: "signature_mismatch" };
  }

  if (typeof nowEpochSec === "number" && nowEpochSec > token.offline_grace_until) {
    return { valid: false, expired: true, reason: "offline_grace_expired" };
  }

  return { valid: true, expired: false };
}
