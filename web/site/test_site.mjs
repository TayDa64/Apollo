import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const SITE_DIR = __dirname;

const REQUIRED_FILES = [
  "index.html",
  "styles.css",
  "app.js",
  "success.html",
  "terms.html",
  "privacy.html",
  "refunds.html",
  "support.html",
  "assets/apollo-logo.svg",
  "assets/sponsor_feed_v1.json",
  "manifest.json",
  "test_site.mjs"
];

const HTML_FILES = [
  "index.html",
  "success.html",
  "terms.html",
  "privacy.html",
  "refunds.html",
  "support.html"
];

function walkFiles(dir, acc = []) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      walkFiles(full, acc);
    } else if (entry.isFile()) {
      acc.push(full);
    }
  }
  return acc;
}

function readSiteFile(relPath) {
  return fs.readFileSync(path.join(SITE_DIR, relPath), "utf8");
}

function isHostInAllowlist(hostLower, allowlist) {
  return allowlist.some((allowed) => hostLower === allowed || hostLower.endsWith("." + allowed));
}

function isSafeHttpsAsciiUrl(rawUrl) {
  if (typeof rawUrl !== "string" || !rawUrl.startsWith("https://")) return false;
  for (let i = 0; i < rawUrl.length; i++) {
    const code = rawUrl.charCodeAt(i);
    if (code <= 0x20 || code >= 0x7f) return false;
  }
  try {
    const parsed = new URL(rawUrl);
    return parsed.protocol === "https:" && parsed.hostname.includes(".");
  } catch {
    return false;
  }
}

test("G23D-01.1: all required launch website files exist and are non-empty", () => {
  for (const rel of REQUIRED_FILES) {
    const full = path.join(SITE_DIR, rel);
    assert.ok(fs.existsSync(full), `Missing required file: ${rel}`);
    const stat = fs.statSync(full);
    assert.ok(stat.size > 0, `File is empty: ${rel}`);
  }
});

test("G23D-01.2: zero forbidden repository-host links anywhere in web/site/", () => {
  const forbiddenHost = ["git", "hub.com"].join("");
  const allFiles = walkFiles(SITE_DIR);
  assert.ok(allFiles.length >= REQUIRED_FILES.length);

  for (const full of allFiles) {
    const text = fs.readFileSync(full, "utf8").toLowerCase();
    const rel = path.relative(SITE_DIR, full);
    assert.equal(
      text.includes(forbiddenHost),
      false,
      `Forbidden host reference found in ${rel}`
    );
  }
});

test("G23D-01.3: LikuLabs branding & support@likulabs.cloud present, zero personal street addresses", () => {
  const streetPattern = /\b\d{3,5}\s+[A-Z][a-z]+\s+(?:St|Street|Ave|Avenue|Rd|Road|Blvd|Boulevard|Dr|Drive|Ln|Lane|Ct|Court|Way|Pl|Place)\b/;

  for (const htmlFile of HTML_FILES) {
    const html = readSiteFile(htmlFile);
    assert.ok(html.includes("LikuLabs"), `${htmlFile} must reference LikuLabs`);
    assert.ok(
      html.includes("support@likulabs.cloud"),
      `${htmlFile} must include support@likulabs.cloud`
    );
    assert.equal(
      streetPattern.test(html),
      false,
      `Possible personal street address detected in ${htmlFile}`
    );
  }
});

test("G23D-01.4: apollo-logo.svg matches Option-B 3x3 geometry and exact row colors", () => {
  const svg = readSiteFile("assets/apollo-logo.svg");
  assert.ok(svg.includes("<svg"), "Must be an SVG document");
  assert.ok(svg.includes('viewBox="0 0 128 128"'), "Expected 128x128 viewBox");

  // Exact Option-B fills and darker outlines from scripts/generate-apollo-icon.ps1
  const expectedColors = ["#22D366", "#0C6630", "#FACC15", "#8A5C00", "#F43F4E", "#8B1320"];
  for (const hex of expectedColors) {
    assert.ok(svg.includes(hex), `SVG missing Option-B brand color ${hex}`);
  }

  // 3x3 = 9 outlined equalizer dash rects
  const outlinedDashes = svg.match(/stroke="#(?:0C6630|8A5C00|8B1320)"/g) || [];
  assert.equal(outlinedDashes.length, 9, "Expected exactly 9 outlined Option-B equalizer dashes");
});

test("G23D-01.5: sponsor_feed_v1.json matches SponsorFeedTypes.h schema 100%", () => {
  const raw = readSiteFile("assets/sponsor_feed_v1.json");
  // Pure ASCII check for safe C++ juce::String consumption
  for (let i = 0; i < raw.length; i++) {
    assert.ok(raw.charCodeAt(i) < 128, `Non-ASCII char at index ${i} in sponsor_feed_v1.json`);
  }

  const feed = JSON.parse(raw);
  assert.equal(feed.schema_version, "sponsor_feed_v1");
  assert.ok(Array.isArray(feed.allowed_click_hosts) && feed.allowed_click_hosts.length > 0);
  const allowlist = feed.allowed_click_hosts.map((h) => String(h).trim().toLowerCase());

  assert.ok(Array.isArray(feed.slots), "slots must be an array");
  assert.ok(feed.slots.length >= 4 && feed.slots.length <= 32, "slots count must be 4..32");

  const validNetworks = new Set(["direct", "carbon", "ethicalads", "house"]);
  const validCreativeTypes = new Set(["native_card", "webview_html"]);
  const compliantDisclosures = new Set([
    "Sponsored",
    "Ad",
    "Paid Advertisement",
    "Sponsored - Apollo may earn a commission",
    "Apollo Studio"
  ]);
  const seenIds = new Set();

  for (const slot of feed.slots) {
    assert.ok(typeof slot.id === "string" && slot.id.trim().length > 0, "slot.id required");
    assert.equal(seenIds.has(slot.id), false, `Duplicate slot id: ${slot.id}`);
    seenIds.add(slot.id);

    assert.ok(validNetworks.has(slot.network), `Invalid network on ${slot.id}: ${slot.network}`);
    assert.ok(
      validCreativeTypes.has(slot.creative_type),
      `Invalid creative_type on ${slot.id}: ${slot.creative_type}`
    );
    assert.ok(typeof slot.sponsor_name === "string" && slot.sponsor_name.trim().length > 0);
    assert.ok(typeof slot.headline === "string" && slot.headline.trim().length > 0);
    assert.ok(typeof slot.cta_label === "string" && slot.cta_label.trim().length > 0);
    assert.ok(
      isSafeHttpsAsciiUrl(slot.click_url),
      `Unsafe click_url on ${slot.id}: ${slot.click_url}`
    );

    const hostLower = new URL(slot.click_url).hostname.toLowerCase();
    assert.ok(
      isHostInAllowlist(hostLower, allowlist),
      `click_url host ${hostLower} not in allowed_click_hosts for ${slot.id}`
    );

    assert.ok(
      compliantDisclosures.has(slot.disclosure_label),
      `Non-compliant disclosure_label on ${slot.id}: ${slot.disclosure_label}`
    );
    assert.ok(slot.min_view_ms >= 1000 && slot.min_view_ms <= 10000);
    assert.ok(slot.rotation_seconds >= 30 && slot.rotation_seconds <= 300);
    assert.ok(slot.max_impressions_per_day >= 1 && slot.max_impressions_per_day <= 50);
    assert.ok(slot.weight >= 1 && slot.weight <= 1000);
  }
});

test("G23D-01.6: manifest.json is valid JSON with Core, Offline Models, and Developer SDK bundles", () => {
  const manifest = JSON.parse(readSiteFile("manifest.json"));
  assert.equal(manifest.schema_version, "apollo_release_manifest_v1");
  assert.equal(manifest.product, "Apollo");
  assert.equal(manifest.publisher, "LikuLabs");
  assert.equal(manifest.support_email, "support@likulabs.cloud");

  assert.equal(manifest.bundles.core.filename, "ApolloSetup-v1.0.0.exe");
  assert.equal(manifest.bundles.core.requires_license, false);
  assert.ok(typeof manifest.bundles.core.sha256 === "string" && manifest.bundles.core.sha256.length > 0);

  assert.equal(manifest.bundles.offline_models.size_display, "8.3 GB");
  assert.equal(manifest.bundles.offline_models.requires_license, true);
  assert.equal(manifest.bundles.offline_models.resumable_range, true);
  assert.equal(manifest.bundles.offline_models.api_endpoint, "/v1/downloads/model-pack");

  assert.equal(manifest.bundles.developer_sdk.status, "early_access_waitlist");
});

test("G23D-01.7: index.html contains exact locked prices, Founder disclosure, and wired endpoints", () => {
  const html = readSiteFile("index.html");

  // Locked commercial prices
  for (const price of ["$0", "$9", "$79", "$99", "$24"]) {
    assert.ok(html.includes(price), `index.html missing locked price: ${price}`);
  }

  // Exact Founder's Holiday Lifetime API-exclusion disclosure
  assert.ok(
    html.includes("Covers v1 Desktop, Local Models &amp; Ad-Free forever.") &&
      html.includes("Excludes pooled cloud API credits."),
    "index.html missing transparent Founder's Lifetime API-exclusion disclosure"
  );

  // Core installer, manifest, and SmartScreen guidance
  assert.ok(html.includes("ApolloSetup-v1.0.0.exe"), "Core installer filename missing");
  assert.ok(html.includes("manifest.json"), "SHA-256 manifest link missing");
  assert.ok(html.includes("SmartScreen"), "Windows SmartScreen note missing");

  // Waitlist tiers and checkout hooks
  assert.ok(html.includes('data-waitlist-tier="studio"'), "Studio waitlist tier form missing");
  assert.ok(html.includes('data-waitlist-tier="developer"'), "Developer waitlist tier form missing");
  assert.ok(html.includes('data-checkout-plan="apollo_founder_lifetime"'), "Founder checkout button missing");
  assert.ok(html.includes('data-billing-cycle="monthly"'), "Monthly billing toggle missing");
  assert.ok(html.includes('data-billing-cycle="annual"'), "Annual billing toggle missing");
});

test("G23D-01.8: success.html includes checkout portal, key copy, model pack, billing portal, and 3-step guide", () => {
  const html = readSiteFile("success.html");
  assert.ok(html.includes("data-success-portal"));
  assert.ok(html.includes("session_id"));
  assert.ok(html.includes("data-copy-key-btn"));
  assert.ok(html.includes("data-model-pack-btn"));
  assert.ok(html.includes("data-billing-portal-btn"));
  assert.ok(html.includes("APOLLO-PRO"));
  assert.ok(html.includes("APOLLO-FND"));
  assert.ok(html.includes("Activate Apollo in 3 Steps"));
});

test("G23D-01.9: app.js parses cleanly, exposes configurable window.APOLLO_CONFIG, and wires all API routes", () => {
  const js = readSiteFile("app.js");

  // Compile check via Node vm.Script
  const script = new vm.Script(js, { filename: "app.js" });

  // 1. Default config check
  const defaultSandbox = { window: {} };
  script.runInNewContext(defaultSandbox);
  const cfg = defaultSandbox.window.APOLLO_CONFIG;
  assert.ok(cfg, "window.APOLLO_CONFIG must be initialized");
  assert.equal(cfg.apiBaseUrl, "https://apollo-license-api.liku408.workers.dev");
  assert.equal(cfg.customApiBaseUrl, "https://api.likulabs.cloud");
  assert.ok(cfg.downloadsBaseUrl.startsWith("https://"));
  assert.equal(cfg.plans.apollo_pro_monthly.lookupKey, "apollo_pro_monthly");
  assert.equal(cfg.plans.apollo_pro_annual.lookupKey, "apollo_pro_annual");
  assert.equal(cfg.plans.apollo_founder_lifetime.lookupKey, "apollo_founder_lifetime");

  // 2. Clean apiBaseUrl override check (for custom domain swap)
  const overrideSandbox = {
    window: {
      APOLLO_CONFIG: { apiBaseUrl: "https://api.likulabs.cloud" }
    }
  };
  script.runInNewContext(overrideSandbox);
  assert.equal(overrideSandbox.window.APOLLO_CONFIG.apiBaseUrl, "https://api.likulabs.cloud");
  assert.equal(
    overrideSandbox.window.APOLLO_CONFIG.plans.apollo_founder_lifetime.lookupKey,
    "apollo_founder_lifetime"
  );

  // 3. Required Cloudflare Worker API paths wired
  for (const endpoint of [
    "/v1/checkout/session",
    "/v1/checkout/result",
    "/v1/billing/portal",
    "/v1/waitlist",
    "/v1/downloads/model-pack"
  ]) {
    assert.ok(js.includes(endpoint), `app.js missing Worker API endpoint ${endpoint}`);
  }
});

test("G23D-01.10: all internal HTML links, assets, and fragment anchors resolve cleanly", () => {
  const idCache = new Map();

  function getIdsForHtml(relPath) {
    if (!idCache.has(relPath)) {
      const content = readSiteFile(relPath);
      const ids = new Set();
      for (const m of content.matchAll(/\bid="([^"]+)"/g)) {
        ids.add(m[1]);
      }
      idCache.set(relPath, ids);
    }
    return idCache.get(relPath);
  }

  for (const htmlFile of HTML_FILES) {
    const html = readSiteFile(htmlFile);
    const refs = [...html.matchAll(/\b(?:href|src)="([^"]+)"/g)].map((m) => m[1]);
    assert.ok(refs.length > 0, `${htmlFile} should contain asset/navigation references`);

    for (const ref of refs) {
      if (
        ref.startsWith("https://") ||
        ref.startsWith("http://") ||
        ref.startsWith("mailto:") ||
        ref.startsWith("data:")
      ) {
        continue;
      }

      const [rawTarget, fragment] = ref.split("#");
      const targetRel = rawTarget ? rawTarget.replace(/^\.\//, "") : htmlFile;
      const targetFull = path.resolve(SITE_DIR, targetRel);

      assert.ok(
        targetFull.startsWith(SITE_DIR),
        `Internal reference escapes web/site in ${htmlFile}: ${ref}`
      );
      assert.ok(
        fs.existsSync(targetFull),
        `Broken internal link in ${htmlFile}: ${ref} (expected ${targetRel})`
      );

      if (fragment && targetRel.endsWith(".html")) {
        const ids = getIdsForHtml(targetRel);
        assert.ok(
          ids.has(fragment),
          `Broken fragment anchor in ${htmlFile}: ${ref} (missing id="${fragment}" in ${targetRel})`
        );
      }
    }
  }
});
