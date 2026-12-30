/**
 * Cloudflare Pages Advanced Mode Worker for apollo.likulabs.com
 * - Serves a revolving 1200x630 Open Graph PNG across Apollo Desktop's 5 core
 *   studio interface views at GET/HEAD /og/apollo.png.
 * - Enforces LikuLabs' hardened HTTP security headers (HSTS, CSP, nosniff,
 *   X-Frame-Options, Referrer-Policy, Permissions-Policy) on every response,
 *   since Cloudflare Pages Advanced Mode bypasses static _headers rules on
 *   Worker-intercepted responses.
 */

const APOLLO_OG_VIEWS = [
  "/assets/og/apollo-daw-1.png",
  "/assets/og/apollo-daw-2.png",
  "/assets/og/apollo-daw-3.png",
  "/assets/og/apollo-daw-4.png",
  "/assets/og/apollo-daw-5.png"
];

const ROTATION_WINDOW_MS = 10 * 60 * 1000; // Rotate interface preview every 10 minutes

export const APOLLO_SECURITY_HEADERS = Object.freeze({
  "Strict-Transport-Security": "max-age=31536000; includeSubDomains; preload",
  "Content-Security-Policy":
    "default-src 'self'; base-uri 'self'; object-src 'none'; frame-ancestors 'none'; form-action 'self' https://auth.likulabs.com https://checkout.stripe.com https://billing.stripe.com; script-src 'self' 'unsafe-inline' https://static.cloudflareinsights.com; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob: https://radio-api.likulabs.com https://lh3.googleusercontent.com https://avatars.githubusercontent.com; font-src 'self' data:; media-src 'self' blob: https://radio-api.likulabs.com; connect-src 'self' https://api.likulabs.com https://auth.likulabs.com https://radio-api.likulabs.com https://cloudflareinsights.com blob: data:; upgrade-insecure-requests",
  "X-Content-Type-Options": "nosniff",
  "X-Frame-Options": "DENY",
  "Referrer-Policy": "strict-origin-when-cross-origin",
  "Permissions-Policy": "camera=(), microphone=(), geolocation=(), usb=()"
});

export function applySecurityHeaders(response, requestMethod = "GET", extraHeaders = {}) {
  const headers = new Headers(response.headers);
  for (const [key, value] of Object.entries(APOLLO_SECURITY_HEADERS)) {
    headers.set(key, value);
  }
  for (const [key, value] of Object.entries(extraHeaders)) {
    headers.set(key, value);
  }
  return new Response(requestMethod === "HEAD" ? null : response.body, {
    status: response.status,
    statusText: response.statusText,
    headers
  });
}

export function selectApolloOgViewIndex(url, nowMs = Date.now()) {
  const rawView = url.searchParams.get("view");
  if (rawView !== null) {
    const parsed = Number.parseInt(rawView, 10);
    if (Number.isInteger(parsed) && parsed >= 1 && parsed <= APOLLO_OG_VIEWS.length) {
      return parsed - 1;
    }
  }
  const bucket = Math.floor(Math.max(0, Number(nowMs) || 0) / ROTATION_WINDOW_MS);
  return bucket % APOLLO_OG_VIEWS.length;
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    if (
      (request.method === "GET" || request.method === "HEAD") &&
      (url.pathname === "/og/apollo.png" || url.pathname === "/og/apollo")
    ) {
      const idx = selectApolloOgViewIndex(url);
      const assetPath = APOLLO_OG_VIEWS[idx];
      const assetUrl = new URL(assetPath, url.origin);
      const assetRes = await env.ASSETS.fetch(
        new Request(assetUrl.toString(), { method: request.method })
      );
      if (!assetRes.ok) {
        return applySecurityHeaders(assetRes, request.method);
      }
      return applySecurityHeaders(assetRes, request.method, {
        "Content-Type": "image/png",
        "Cache-Control": "public, max-age=300, s-maxage=300",
        "X-Apollo-Og-View": `${idx + 1}/${APOLLO_OG_VIEWS.length}`
      });
    }

    const res = await env.ASSETS.fetch(request);
    return applySecurityHeaders(res, request.method);
  }
};
