/**
 * Cloudflare Pages Advanced Mode Worker for apollo.likulabs.com
 * Serves a revolving 1200x630 Open Graph PNG across Apollo Desktop's 5 core
 * studio interface views at GET/HEAD /og/apollo.png, while delegating all
 * other routes directly to static Cloudflare Pages assets.
 */

const APOLLO_OG_VIEWS = [
  "/assets/og/apollo-daw-1.png",
  "/assets/og/apollo-daw-2.png",
  "/assets/og/apollo-daw-3.png",
  "/assets/og/apollo-daw-4.png",
  "/assets/og/apollo-daw-5.png"
];

const ROTATION_WINDOW_MS = 10 * 60 * 1000; // Rotate interface preview every 10 minutes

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
        return assetRes;
      }
      const headers = new Headers(assetRes.headers);
      headers.set("Content-Type", "image/png");
      headers.set("Cache-Control", "public, max-age=300, s-maxage=300");
      headers.set("X-Apollo-Og-View", `${idx + 1}/${APOLLO_OG_VIEWS.length}`);
      headers.set("X-Content-Type-Options", "nosniff");
      return new Response(request.method === "HEAD" ? null : assetRes.body, {
        status: 200,
        headers
      });
    }

    return env.ASSETS.fetch(request);
  }
};
