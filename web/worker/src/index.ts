/**
 * Apollo License, Billing, Waitlist, R2 Model Pack & Sponsor Feed Cloudflare Worker.
 * Pure Web Standards APIs (Fetch + Web Crypto) with zero npm runtime dependencies.
 */

import {
  activateLicense,
  deactivateLicense,
  getCheckoutResult,
  getReleaseManifest,
  getSponsorFeed,
  resolveCoreInstallerKey,
  subscribeWaitlist,
  validateDownloadLicense,
  verifyLicense,
} from "./license.ts";
import type {
  ServiceResult,
  WorkerEnv,
  WorkerExecutionContext,
} from "./license.ts";
import {
  createBillingPortalSession,
  createCheckoutSession,
  handleStripeWebhook,
} from "./stripe.ts";

const SERVICE_NAME = "apollo-license-api";
const SERVICE_VERSION = "1.0.0";
const DEFAULT_MODEL_PACK_KEY = "Apollo-Offline-Models-v1.0.0.zip";
const DEFAULT_MODEL_PACK_MANIFEST_KEY = "model_pack_manifest.json";
const MAX_JSON_BODY_BYTES = 64 * 1024;
const MAX_WEBHOOK_BODY_BYTES = 1024 * 1024;

const DEFAULT_ALLOWED_ORIGINS = [
  "https://likulabs-apollo.pages.dev",
  "https://apollo.likulabs.cloud",
  "https://apollo.likulabs.com",
  "https://likulabs.com",
  "https://www.likulabs.com",
];

const LOCALHOST_ORIGIN_REGEX = /^http:\/\/(localhost|127\.0\.0\.1)(?::(\d{1,5}))?$/;

export interface HandleRequestOptions {
  nowEpochSec?: number;
  fetchImpl?: typeof fetch;
}

export interface ParsedByteRange {
  offset: number;
  end: number;
  length: number;
}

/**
 * Resolves whether the incoming `Origin` header is explicitly allowed by strict CORS policy:
 *   - https://likulabs-apollo.pages.dev
 *   - https://apollo.likulabs.cloud
 *   - https://apollo.likulabs.com
 *   - https://likulabs.com
 *   - https://www.likulabs.com
 *   - env.SITE_ORIGIN / env.ALLOWED_ORIGINS
 *   - http://localhost[:port] and http://127.0.0.1[:port]
 */
export function resolveAllowedOrigin(origin: string | null, env: WorkerEnv): string | null {
  if (!origin) {
    return null;
  }
  const trimmed = origin.trim();
  if (!trimmed) {
    return null;
  }

  const exactAllowed = new Set<string>(DEFAULT_ALLOWED_ORIGINS);
  if (env.SITE_ORIGIN) {
    exactAllowed.add(env.SITE_ORIGIN.trim().replace(/\/+$/g, ""));
  }
  if (env.ALLOWED_ORIGINS) {
    for (const entry of env.ALLOWED_ORIGINS.split(",")) {
      const clean = entry.trim().replace(/\/+$/g, "");
      if (clean) {
        exactAllowed.add(clean);
      }
    }
  }

  if (exactAllowed.has(trimmed)) {
    return trimmed;
  }

  const localMatch = LOCALHOST_ORIGIN_REGEX.exec(trimmed);
  if (localMatch) {
    const portStr = localMatch[2];
    if (!portStr) {
      return trimmed;
    }
    const port = Number.parseInt(portStr, 10);
    if (port >= 1 && port <= 65535) {
      return trimmed;
    }
  }

  return null;
}

function applySecurityAndCorsHeaders(
  headers: Headers,
  allowedOrigin: string | null,
): void {
  headers.set("X-Content-Type-Options", "nosniff");
  headers.set("Referrer-Policy", "strict-origin-when-cross-origin");
  if (allowedOrigin) {
    headers.set("Access-Control-Allow-Origin", allowedOrigin);
    headers.set("Vary", "Origin");
    headers.set(
      "Access-Control-Expose-Headers",
      "Content-Length, Content-Range, Accept-Ranges, ETag, Content-Disposition, X-Apollo-Feed-Source, X-Apollo-Manifest-Source",
    );
  }
}

function jsonResponse(
  body: unknown,
  status: number,
  allowedOrigin: string | null,
  extraHeaders?: Record<string, string>,
): Response {
  const headers = new Headers({
    "Content-Type": "application/json; charset=utf-8",
    "Cache-Control": "no-store",
  });
  if (extraHeaders) {
    for (const [k, v] of Object.entries(extraHeaders)) {
      headers.set(k, v);
    }
  }
  applySecurityAndCorsHeaders(headers, allowedOrigin);
  return new Response(JSON.stringify(body), { status, headers });
}

function serviceResultResponse<T>(
  result: ServiceResult<T>,
  allowedOrigin: string | null,
): Response {
  return jsonResponse(result.body, result.status, allowedOrigin);
}

/**
 * Parses a single RFC 9110 HTTP byte range header (`bytes=start-end`, `bytes=start-`, `bytes=-suffix`).
 * Returns null if the range is malformed or unsatisfiable for `totalSize`.
 */
export function parseSingleByteRange(
  rangeHeader: string,
  totalSize: number,
): ParsedByteRange | null {
  if (totalSize <= 0) {
    return null;
  }
  const match = /^bytes=(\d*)-(\d*)$/i.exec(rangeHeader.trim());
  if (!match) {
    return null;
  }

  const startRaw = match[1];
  const endRaw = match[2];
  if (!startRaw && !endRaw) {
    return null;
  }

  if (!startRaw && endRaw) {
    const suffixLen = Number.parseInt(endRaw, 10);
    if (!Number.isSafeInteger(suffixLen) || suffixLen <= 0) {
      return null;
    }
    const clampedLen = Math.min(suffixLen, totalSize);
    const offset = totalSize - clampedLen;
    return { offset, end: totalSize - 1, length: clampedLen };
  }

  const offset = Number.parseInt(startRaw, 10);
  if (!Number.isSafeInteger(offset) || offset < 0 || offset >= totalSize) {
    return null;
  }

  let end = totalSize - 1;
  if (endRaw) {
    const parsedEnd = Number.parseInt(endRaw, 10);
    if (!Number.isSafeInteger(parsedEnd) || parsedEnd < offset) {
      return null;
    }
    end = Math.min(parsedEnd, totalSize - 1);
  }

  return {
    offset,
    end,
    length: end - offset + 1,
  };
}

async function readBoundedText(
  request: Request,
  maxBytes: number,
): Promise<{ ok: true; text: string } | { ok: false; status: number; error: string }> {
  const contentLengthRaw = request.headers.get("Content-Length");
  if (contentLengthRaw !== null) {
    const declared = Number.parseInt(contentLengthRaw, 10);
    if (Number.isFinite(declared) && declared > maxBytes) {
      return { ok: false, status: 413, error: "payload_too_large" };
    }
  }

  const text = await request.text();
  if (new TextEncoder().encode(text).byteLength > maxBytes) {
    return { ok: false, status: 413, error: "payload_too_large" };
  }
  return { ok: true, text };
}

async function readJsonObjectBody(
  request: Request,
): Promise<
  | { ok: true; data: Record<string, unknown> }
  | { ok: false; status: number; error: string }
> {
  const raw = await readBoundedText(request, MAX_JSON_BODY_BYTES);
  if (!raw.ok) {
    return raw;
  }
  if (!raw.text.trim()) {
    return { ok: false, status: 400, error: "empty_request_body" };
  }
  try {
    const parsed = JSON.parse(raw.text) as unknown;
    if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
      return { ok: false, status: 400, error: "expected_json_object" };
    }
    return { ok: true, data: parsed as Record<string, unknown> };
  } catch {
    return { ok: false, status: 400, error: "invalid_json" };
  }
}

async function handleModelPackDownload(
  request: Request,
  url: URL,
  env: WorkerEnv,
  allowedOrigin: string | null,
): Promise<Response> {
  const auth = await validateDownloadLicense(env, request.headers.get("X-Apollo-License-Key"));
  if (!auth.authorized) {
    return serviceResultResponse(auth.error, allowedOrigin);
  }

  const wantsManifest =
    url.searchParams.get("manifest") === "1" ||
    url.searchParams.get("manifest") === "true" ||
    url.searchParams.get("file") === "manifest";

  if (wantsManifest) {
    const manifestKey = (env.MODEL_PACK_MANIFEST_KEY || DEFAULT_MODEL_PACK_MANIFEST_KEY).trim();
    if (request.method === "HEAD") {
      const head = await env.APOLLO_DOWNLOADS.head(manifestKey);
      if (!head) {
        return jsonResponse(
          { ok: false, error: "manifest_not_found", object_key: manifestKey },
          404,
          allowedOrigin,
        );
      }
      const headers = new Headers();
      head.writeHttpMetadata(headers);
      if (!headers.has("Content-Type")) {
        headers.set("Content-Type", "application/json; charset=utf-8");
      }
      headers.set("ETag", head.httpEtag);
      headers.set("Content-Length", String(head.size));
      headers.set("Cache-Control", "private, no-store");
      applySecurityAndCorsHeaders(headers, allowedOrigin);
      return new Response(null, { status: 200, headers });
    }

    const obj = await env.APOLLO_DOWNLOADS.get(manifestKey);
    if (!obj) {
      return jsonResponse(
        { ok: false, error: "manifest_not_found", object_key: manifestKey },
        404,
        allowedOrigin,
      );
    }

    const headers = new Headers();
    obj.writeHttpMetadata(headers);
    if (!headers.has("Content-Type")) {
      headers.set("Content-Type", "application/json; charset=utf-8");
    }
    headers.set("ETag", obj.httpEtag);
    headers.set("Content-Length", String(obj.size));
    headers.set("Cache-Control", "private, no-store");
    applySecurityAndCorsHeaders(headers, allowedOrigin);
    return new Response(obj.body, { status: 200, headers });
  }

  const objectKey = (env.MODEL_PACK_OBJECT_KEY || DEFAULT_MODEL_PACK_KEY).trim();
  const safeFilename = objectKey.split("/").pop() || DEFAULT_MODEL_PACK_KEY;

  if (request.method === "HEAD") {
    const head = await env.APOLLO_DOWNLOADS.head(objectKey);
    if (!head) {
      return jsonResponse(
        { ok: false, error: "model_pack_not_found", object_key: objectKey },
        404,
        allowedOrigin,
      );
    }
    const headers = new Headers();
    head.writeHttpMetadata(headers);
    if (!headers.has("Content-Type")) {
      headers.set("Content-Type", "application/zip");
    }
    headers.set("ETag", head.httpEtag);
    headers.set("Accept-Ranges", "bytes");
    headers.set("Content-Length", String(head.size));
    headers.set("Content-Disposition", `attachment; filename="${safeFilename}"`);
    headers.set("Cache-Control", "private, no-store");
    applySecurityAndCorsHeaders(headers, allowedOrigin);
    return new Response(null, { status: 200, headers });
  }

  const rangeHeader = request.headers.get("Range");
  if (rangeHeader) {
    const head = await env.APOLLO_DOWNLOADS.head(objectKey);
    if (!head) {
      return jsonResponse(
        { ok: false, error: "model_pack_not_found", object_key: objectKey },
        404,
        allowedOrigin,
      );
    }

    const parsedRange = parseSingleByteRange(rangeHeader, head.size);
    if (!parsedRange) {
      const headers = new Headers({
        "Content-Range": `bytes */${head.size}`,
        "Accept-Ranges": "bytes",
        "Cache-Control": "private, no-store",
      });
      applySecurityAndCorsHeaders(headers, allowedOrigin);
      return new Response("Range Not Satisfiable", { status: 416, headers });
    }

    const partialObj = await env.APOLLO_DOWNLOADS.get(objectKey, {
      range: { offset: parsedRange.offset, length: parsedRange.length },
    });
    if (!partialObj) {
      return jsonResponse(
        { ok: false, error: "model_pack_not_found", object_key: objectKey },
        404,
        allowedOrigin,
      );
    }

    const headers = new Headers();
    partialObj.writeHttpMetadata(headers);
    if (!headers.has("Content-Type")) {
      headers.set("Content-Type", "application/zip");
    }
    headers.set("ETag", partialObj.httpEtag);
    headers.set("Accept-Ranges", "bytes");
    headers.set("Content-Range", `bytes ${parsedRange.offset}-${parsedRange.end}/${head.size}`);
    headers.set("Content-Length", String(parsedRange.length));
    headers.set("Content-Disposition", `attachment; filename="${safeFilename}"`);
    headers.set("Cache-Control", "private, no-store");
    applySecurityAndCorsHeaders(headers, allowedOrigin);
    // Stream R2 body directly without buffering into Worker memory.
    return new Response(partialObj.body, { status: 206, headers });
  }

  const fullObj = await env.APOLLO_DOWNLOADS.get(objectKey);
  if (!fullObj) {
    return jsonResponse(
      { ok: false, error: "model_pack_not_found", object_key: objectKey },
      404,
      allowedOrigin,
    );
  }

  const headers = new Headers();
  fullObj.writeHttpMetadata(headers);
  if (!headers.has("Content-Type")) {
    headers.set("Content-Type", "application/zip");
  }
  headers.set("ETag", fullObj.httpEtag);
  headers.set("Accept-Ranges", "bytes");
  headers.set("Content-Length", String(fullObj.size));
  headers.set("Content-Disposition", `attachment; filename="${safeFilename}"`);
  headers.set("Cache-Control", "private, no-store");
  applySecurityAndCorsHeaders(headers, allowedOrigin);
  // Stream R2 body directly without buffering into Worker memory.
  return new Response(fullObj.body, { status: 200, headers });
}

async function handleReleaseManifest(
  request: Request,
  env: WorkerEnv,
  allowedOrigin: string | null,
): Promise<Response> {
  const { manifest, source } = await getReleaseManifest(env);
  const payload = JSON.stringify(manifest);
  const byteLength = new TextEncoder().encode(payload).byteLength;
  const headers = new Headers({
    "Content-Type": "application/json; charset=utf-8",
    "Cache-Control": "public, max-age=120",
    "Content-Length": String(byteLength),
    "X-Apollo-Manifest-Source": source,
  });
  applySecurityAndCorsHeaders(headers, allowedOrigin);
  if (request.method.toUpperCase() === "HEAD") {
    return new Response(null, { status: 200, headers });
  }
  return new Response(payload, { status: 200, headers });
}

async function handleCoreInstallerDownload(
  request: Request,
  env: WorkerEnv,
  allowedOrigin: string | null,
): Promise<Response> {
  const objectKey = await resolveCoreInstallerKey(env);
  const notUploadedResponse = () =>
    jsonResponse(
      {
        ok: false,
        error: "core_installer_not_uploaded",
        detail: `Core installer '${objectKey}' is not yet uploaded to private R2 storage.`,
        object_key: objectKey,
      },
      404,
      allowedOrigin,
    );

  if (request.method.toUpperCase() === "HEAD") {
    const head = await env.APOLLO_DOWNLOADS.head(objectKey);
    if (!head) {
      return notUploadedResponse();
    }
    const headers = new Headers();
    head.writeHttpMetadata(headers);
    headers.set("Content-Type", "application/vnd.microsoft.portable-executable");
    headers.set("ETag", head.httpEtag);
    headers.set("Accept-Ranges", "bytes");
    headers.set("Content-Length", String(head.size));
    headers.set("Content-Disposition", `attachment; filename="${objectKey}"`);
    headers.set("Cache-Control", "public, max-age=300");
    applySecurityAndCorsHeaders(headers, allowedOrigin);
    return new Response(null, { status: 200, headers });
  }

  const rangeHeader = request.headers.get("Range");
  if (rangeHeader) {
    const head = await env.APOLLO_DOWNLOADS.head(objectKey);
    if (!head) {
      return notUploadedResponse();
    }

    const parsedRange = parseSingleByteRange(rangeHeader, head.size);
    if (!parsedRange) {
      const headers = new Headers({
        "Content-Range": `bytes */${head.size}`,
        "Accept-Ranges": "bytes",
        "Cache-Control": "public, max-age=300",
      });
      applySecurityAndCorsHeaders(headers, allowedOrigin);
      return new Response("Range Not Satisfiable", { status: 416, headers });
    }

    const partialObj = await env.APOLLO_DOWNLOADS.get(objectKey, {
      range: { offset: parsedRange.offset, length: parsedRange.length },
    });
    if (!partialObj) {
      return notUploadedResponse();
    }

    const headers = new Headers();
    partialObj.writeHttpMetadata(headers);
    headers.set("Content-Type", "application/vnd.microsoft.portable-executable");
    headers.set("ETag", partialObj.httpEtag);
    headers.set("Accept-Ranges", "bytes");
    headers.set("Content-Range", `bytes ${parsedRange.offset}-${parsedRange.end}/${head.size}`);
    headers.set("Content-Length", String(parsedRange.length));
    headers.set("Content-Disposition", `attachment; filename="${objectKey}"`);
    headers.set("Cache-Control", "public, max-age=300");
    applySecurityAndCorsHeaders(headers, allowedOrigin);
    // Stream R2 body directly without buffering into Worker memory.
    return new Response(partialObj.body, { status: 206, headers });
  }

  const fullObj = await env.APOLLO_DOWNLOADS.get(objectKey);
  if (!fullObj) {
    return notUploadedResponse();
  }

  const headers = new Headers();
  fullObj.writeHttpMetadata(headers);
  headers.set("Content-Type", "application/vnd.microsoft.portable-executable");
  headers.set("ETag", fullObj.httpEtag);
  headers.set("Accept-Ranges", "bytes");
  headers.set("Content-Length", String(fullObj.size));
  headers.set("Content-Disposition", `attachment; filename="${objectKey}"`);
  headers.set("Cache-Control", "public, max-age=300");
  applySecurityAndCorsHeaders(headers, allowedOrigin);
  // Stream R2 body directly without buffering into Worker memory.
  return new Response(fullObj.body, { status: 200, headers });
}

/**
 * Core Worker request router, exported for direct unit testing and runtime invocation.
 */
export async function handleRequest(
  request: Request,
  env: WorkerEnv,
  _ctx?: WorkerExecutionContext,
  options: HandleRequestOptions = {},
): Promise<Response> {
  const originHeader = request.headers.get("Origin");
  const allowedOrigin = resolveAllowedOrigin(originHeader, env);

  if (request.method === "OPTIONS") {
    if (originHeader && !allowedOrigin) {
      const headers = new Headers({
        "Content-Type": "application/json; charset=utf-8",
        Vary: "Origin",
      });
      return new Response(
        JSON.stringify({ ok: false, error: "cors_origin_denied" }),
        { status: 403, headers },
      );
    }

    const headers = new Headers({
      "Access-Control-Allow-Methods": "GET, POST, HEAD, OPTIONS",
      "Access-Control-Allow-Headers": "Content-Type, Accept, Authorization, X-Apollo-License-Key, Range",
      "Access-Control-Max-Age": "86400",
    });
    applySecurityAndCorsHeaders(headers, allowedOrigin);
    return new Response(null, { status: 204, headers });
  }

  const url = new URL(request.url);
  const path = url.pathname.replace(/\/+$/g, "") || "/";
  const method = request.method.toUpperCase();
  const nowEpochSec = options.nowEpochSec ?? Math.floor(Date.now() / 1000);

  try {
    if (path === "/health" || path === "/") {
      if (method !== "GET" && method !== "HEAD") {
        return jsonResponse(
          { ok: false, error: "method_not_allowed", path },
          405,
          allowedOrigin,
        );
      }
      const mode = (env.ENVIRONMENT || "sandbox").trim();
      return jsonResponse(
        {
          ok: true,
          service: SERVICE_NAME,
          version: SERVICE_VERSION,
          mode,
        },
        200,
        allowedOrigin,
      );
    }

    if (path === "/v1/checkout/session") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const body = await readJsonObjectBody(request);
      if (!body.ok) {
        return jsonResponse({ ok: false, error: body.error }, body.status, allowedOrigin);
      }
      const result = await createCheckoutSession(env, body.data, {
        fetchImpl: options.fetchImpl,
      });
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/checkout/result") {
      if (method !== "GET") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const result = await getCheckoutResult(env, url.searchParams.get("session_id"));
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/webhooks/stripe") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const raw = await readBoundedText(request, MAX_WEBHOOK_BODY_BYTES);
      if (!raw.ok) {
        return jsonResponse({ ok: false, error: raw.error }, raw.status, allowedOrigin);
      }
      const result = await handleStripeWebhook(
        env,
        raw.text,
        request.headers.get("Stripe-Signature"),
        nowEpochSec,
      );
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/billing/portal") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const body = await readJsonObjectBody(request);
      if (!body.ok) {
        return jsonResponse({ ok: false, error: body.error }, body.status, allowedOrigin);
      }
      const result = await createBillingPortalSession(env, body.data, {
        fetchImpl: options.fetchImpl,
      });
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/license/activate") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const body = await readJsonObjectBody(request);
      if (!body.ok) {
        return jsonResponse({ ok: false, error: body.error }, body.status, allowedOrigin);
      }
      const result = await activateLicense(env, body.data, nowEpochSec);
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/license/verify") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const body = await readJsonObjectBody(request);
      if (!body.ok) {
        return jsonResponse({ ok: false, error: body.error }, body.status, allowedOrigin);
      }
      const result = await verifyLicense(env, body.data, nowEpochSec);
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/license/deactivate") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const body = await readJsonObjectBody(request);
      if (!body.ok) {
        return jsonResponse({ ok: false, error: body.error }, body.status, allowedOrigin);
      }
      const result = await deactivateLicense(env, body.data, nowEpochSec);
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/waitlist") {
      if (method !== "POST") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const body = await readJsonObjectBody(request);
      if (!body.ok) {
        return jsonResponse({ ok: false, error: body.error }, body.status, allowedOrigin);
      }
      const result = await subscribeWaitlist(env, body.data, nowEpochSec);
      return serviceResultResponse(result, allowedOrigin);
    }

    if (path === "/v1/manifest") {
      if (method !== "GET" && method !== "HEAD") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      return handleReleaseManifest(request, env, allowedOrigin);
    }

    if (path === "/v1/downloads/core") {
      if (method !== "GET" && method !== "HEAD") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      return handleCoreInstallerDownload(request, env, allowedOrigin);
    }

    if (path === "/v1/downloads/model-pack") {
      if (method !== "GET" && method !== "HEAD") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      return handleModelPackDownload(request, url, env, allowedOrigin);
    }

    if (path === "/v1/sponsor-feed") {
      if (method !== "GET") {
        return jsonResponse({ ok: false, error: "method_not_allowed", path }, 405, allowedOrigin);
      }
      const { feed, source } = await getSponsorFeed(env);
      return jsonResponse(feed, 200, allowedOrigin, {
        "Cache-Control": "public, max-age=300",
        "X-Apollo-Feed-Source": source,
      });
    }

    return jsonResponse(
      { ok: false, error: "not_found", path },
      404,
      allowedOrigin,
    );
  } catch (err) {
    console.error(
      JSON.stringify({
        message: "unhandled_worker_error",
        method,
        path,
        error: err instanceof Error ? err.message : String(err),
      }),
    );
    return jsonResponse(
      { ok: false, error: "internal_server_error" },
      500,
      allowedOrigin,
    );
  }
}

export default {
  async fetch(
    request: Request,
    env: WorkerEnv,
    ctx: WorkerExecutionContext,
  ): Promise<Response> {
    return handleRequest(request, env, ctx);
  },
};
