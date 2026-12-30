import test from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const SITE_DIR = __dirname;

const REQUIRED_FILES = [
  "index.html",
  "radio.html",
  "remix.js",
  "styles.css",
  "app.js",
  "docs.html",
  "docs.css",
  "success.html",
  "terms.html",
  "privacy.html",
  "refunds.html",
  "support.html",
  "assets/apollo-logo.svg",
  "assets/sponsor_feed_v1.json",
  "assets/docs/screenshots.json",
  "manifest.json",
  "test_site.mjs"
];

const HTML_FILES = [
  "index.html",
  "radio.html",
  "docs.html",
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

test("G23D-01.3: LikuLabs branding & support@likulabs.com present, zero personal street addresses", () => {
  const streetPattern = /\b\d{3,5}\s+[A-Z][a-z]+\s+(?:St|Street|Ave|Avenue|Rd|Road|Blvd|Boulevard|Dr|Drive|Ln|Lane|Ct|Court|Way|Pl|Place)\b/;

  for (const htmlFile of HTML_FILES) {
    const html = readSiteFile(htmlFile);
    assert.ok(html.includes("LikuLabs"), `${htmlFile} must reference LikuLabs`);
    assert.ok(
      html.includes("support@likulabs.com"),
      `${htmlFile} must include support@likulabs.com`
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
  assert.equal(manifest.support_email, "support@likulabs.com");

  assert.equal(manifest.bundles.core.filename, "ApolloSetup-v1.0.1.exe");
  assert.equal(manifest.bundles.core.requires_license, false);
  assert.match(manifest.bundles.core.sha256, /^[a-f0-9]{64}$/);
  assert.ok(manifest.bundles.core.size_bytes > 0);

  assert.equal(manifest.bundles.offline_models.size_display, "12.7 GB");
  assert.match(manifest.bundles.offline_models.sha256, /^[a-f0-9]{64}$/);
  assert.ok(manifest.bundles.offline_models.size_bytes > 0);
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
  assert.ok(html.includes("ApolloSetup-v1.0.1.exe"), "Core installer filename missing");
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
  assert.equal(cfg.apiBaseUrl, "https://api.likulabs.com");
  assert.equal(cfg.customApiBaseUrl, "https://api.likulabs.com");
  assert.ok(cfg.downloadsBaseUrl.startsWith("https://"));
  assert.equal(cfg.plans.apollo_pro_monthly.lookupKey, "apollo_pro_monthly");
  assert.equal(cfg.plans.apollo_pro_annual.lookupKey, "apollo_pro_annual");
  assert.equal(cfg.plans.apollo_founder_lifetime.lookupKey, "apollo_founder_lifetime");

  // 2. Clean apiBaseUrl override check (for legacy Workers fallback or staging swap)
  const overrideSandbox = {
    window: {
      APOLLO_CONFIG: { apiBaseUrl: "https://apollo-license-api.liku408.workers.dev" }
    }
  };
  script.runInNewContext(overrideSandbox);
  assert.equal(
    overrideSandbox.window.APOLLO_CONFIG.apiBaseUrl,
    "https://apollo-license-api.liku408.workers.dev"
  );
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

      const [rawTargetWithQuery, fragment] = ref.split("#");
      const rawTarget = rawTargetWithQuery.split("?")[0];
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

test("G23E-D1.1: #requirements section & nav link exist with exact Bundle 1 Core and Bundle 2 Offline Model Pack disclosures", () => {
  const html = readSiteFile("index.html");

  // Sticky top nav link resolves to #requirements section
  assert.ok(
    /<nav\b[^>]*>[\s\S]*?<a\s+href="#requirements">Requirements<\/a>[\s\S]*?<\/nav>/i.test(html),
    "Sticky top nav must contain a Requirements link pointing to #requirements"
  );
  assert.ok(
    /<section\b[^>]*\bid="requirements"/i.test(html),
    'index.html must contain <section ... id="requirements">'
  );

  // Extract the #requirements section for focused assertions
  const reqMatch = html.match(/<section\b[^>]*\bid="requirements"[\s\S]*?<\/section>/i);
  assert.ok(reqMatch, "Could not isolate #requirements section markup");
  const reqHtml = reqMatch[0];

  // Bundle 1 — Apollo Core disclosures
  for (const token of [
    "Bundle 1",
    "Apollo Core",
    "163 MB",
    "354 MB",
    "ApolloSetup-v1.0.1.exe",
    "/v1/manifest",
    "Windows 10 (21H2+) or Windows 11 (64-bit)",
    "4-core x64",
    "8 GB minimum",
    "16 GB recommended",
    "Not required",
    "WASAPI",
    "ASIO"
  ]) {
    assert.ok(reqHtml.includes(token), `#requirements missing Bundle 1 Core disclosure: ${token}`);
  }

  // Bundle 2 — Apollo Pro Offline AI Model Pack disclosures
  for (const token of [
    "Bundle 2",
    "Offline AI Model Pack",
    "12.7 GB",
    "ace-step-v1",
    "7.9 GB",
    "Gemma 4",
    "5.1 GB",
    "20 GB SSD",
    "16 GB minimum",
    "32 GB recommended",
    "NVIDIA RTX",
    "8 GB VRAM minimum",
    "RTX 3080",
    "10&ndash;12+ GB VRAM",
    "CUDA 12.x",
    "30-day offline grace"
  ]) {
    assert.ok(reqHtml.includes(token), `#requirements missing Bundle 2 Model Pack disclosure: ${token}`);
  }
});

test("G23E-D1.2: index.html Download and docs.html FAQ highlight SHA-256 verified In-App Auto-Updater", () => {
  const html = readSiteFile("index.html");
  const docsHtml = readSiteFile("docs.html");

  const downloadMatch = html.match(/<section\b[^>]*\bid="download"[\s\S]*?<\/section>/i);
  assert.ok(downloadMatch, "Missing #download section");
  const downloadHtml = downloadMatch[0];

  assert.ok(
    downloadHtml.includes("In-App Auto-Updater (SHA-256 Verified)"),
    "#download must highlight In-App Auto-Updater (SHA-256 Verified)"
  );
  assert.ok(
    downloadHtml.includes("Settings") &&
      downloadHtml.includes("SHA-256") &&
      downloadHtml.includes("upgrades in-place") &&
      downloadHtml.includes("projects") &&
      downloadHtml.includes("presets"),
    "#download auto-updater highlight must explain Settings check, SHA-256 verification, and in-place upgrade preserving projects and presets"
  );

  const faqMatch = docsHtml.match(/<section\b[^>]*\bid="faq"[\s\S]*?<\/section>/i);
  assert.ok(faqMatch, "Missing #faq section in docs.html");
  const faqHtml = faqMatch[0];
  assert.ok(
    faqHtml.includes("In-App Auto-Updater") && faqHtml.includes("SHA-256"),
    "#faq must explain the SHA-256 verified In-App Auto-Updater"
  );
});

test("G23E-D1.3: app.js wires /v1/manifest and /v1/downloads/core with ./manifest.json fallback, byte formatting, and SHA-256 previews", () => {
  const js = readSiteFile("app.js");

  // Required Slice 23E Worker endpoints & local fallback
  assert.ok(js.includes("/v1/manifest"), "app.js must wire /v1/manifest");
  assert.ok(js.includes("/v1/downloads/core"), "app.js must wire /v1/downloads/core");
  assert.ok(js.includes("./manifest.json"), "app.js must support graceful fallback to ./manifest.json");

  const script = new vm.Script(js, { filename: "app.js" });

  // 1. Default runtime configuration points directly to Worker /v1/manifest and /v1/downloads/core
  const sandbox = { window: {} };
  script.runInNewContext(sandbox);
  const cfg = sandbox.window.APOLLO_CONFIG;
  const helpers = sandbox.window.APOLLO_MANIFEST_HELPERS;

  assert.equal(cfg.coreDownloadUrl, `${cfg.apiBaseUrl}/v1/downloads/core`);
  assert.equal(cfg.manifestUrl, `${cfg.apiBaseUrl}/v1/manifest`);
  assert.equal(cfg.fallbackManifestUrl, "./manifest.json");
  assert.ok(helpers, "app.js should expose APOLLO_MANIFEST_HELPERS");

  // 2. apiBaseUrl override automatically updates derived coreDownloadUrl and manifestUrl
  const overrideSandbox = {
    window: { APOLLO_CONFIG: { apiBaseUrl: "https://api.likulabs.cloud" } }
  };
  script.runInNewContext(overrideSandbox);
  assert.equal(
    overrideSandbox.window.APOLLO_CONFIG.coreDownloadUrl,
    "https://api.likulabs.cloud/v1/downloads/core"
  );
  assert.equal(
    overrideSandbox.window.APOLLO_CONFIG.manifestUrl,
    "https://api.likulabs.cloud/v1/manifest"
  );

  // 3. Exact byte-size formatter: size_bytes === 0 falls back to estimate; > 0 formats MB / GB
  assert.equal(helpers.formatByteSize(0, "~350 MB"), "~350 MB");
  assert.equal(helpers.formatByteSize(0, "~12.7 GB"), "~12.7 GB");
  assert.equal(helpers.formatByteSize(367001600, "~350 MB"), "350 MB");
  assert.equal(helpers.formatByteSize(13636521165, "~12.7 GB"), "12.7 GB");

  // 4. Normalize Worker /v1/manifest pending response (size_bytes: 0)
  const pendingNormalized = helpers.normalizeManifest({
    schema_version: 1,
    latest_version: "1.0.0",
    download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
    sha256: "PENDING_RELEASE_BUILD",
    size_bytes: 0,
    core: {
      version: "1.0.0",
      filename: "ApolloSetup-v1.0.0.exe",
      download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
      estimated_size_mb: 350,
      installed_size_mb: 950,
      size_bytes: 0,
      sha256: "PENDING_RELEASE_BUILD"
    },
    model_pack: {
      version: "1.0.0",
      filename: "Apollo-Offline-Models-v1.0.0.zip",
      download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/model-pack",
      estimated_size_gb: 12.7,
      size_bytes: 0,
      sha256: "PENDING_MODEL_PACK_BUILD"
    }
  });
  assert.equal(pendingNormalized.version, "1.0.0");
  assert.equal(pendingNormalized.core.sizeDisplay, "~350 MB");
  assert.equal(pendingNormalized.core.installedSizeDisplay, "~950 MB");
  assert.equal(pendingNormalized.core.sha256Display.isVerified, false);
  assert.equal(pendingNormalized.modelPack.sizeDisplay, "~12.7 GB");
  assert.equal(pendingNormalized.modelPack.sha256Display.isVerified, false);

  // 5. Normalize populated release manifest with real size_bytes and 64-hex SHA-256
  const sampleCoreHash = "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90";
  const samplePackHash = "f0e1d2c3b4a5968778695a4b3c2d1e0ff0e1d2c3b4a5968778695a4b3c2d1e0f";
  const liveNormalized = helpers.normalizeManifest({
    latest_version: "1.0.1",
    core: {
      filename: "ApolloSetup-v1.0.1.exe",
      download_url: "https://api.likulabs.cloud/v1/downloads/core",
      size_bytes: 382730240,
      sha256: sampleCoreHash
    },
    model_pack: {
      filename: "Apollo-Offline-Models-v1.0.1.zip",
      size_bytes: 13636521165,
      sha256: samplePackHash
    }
  });
  assert.equal(liveNormalized.version, "1.0.1");
  assert.equal(liveNormalized.core.downloadUrl, "https://api.likulabs.cloud/v1/downloads/core");
  assert.equal(liveNormalized.core.sizeDisplay, "365 MB");
  assert.equal(liveNormalized.core.sha256Display.isVerified, true);
  assert.equal(liveNormalized.core.sha256Display.full, sampleCoreHash);
  assert.ok(liveNormalized.core.sha256Display.preview.includes("a1b2c3d4e5f6...6d7e8f90"));
  assert.equal(liveNormalized.modelPack.sizeDisplay, "12.7 GB");
  assert.equal(liveNormalized.modelPack.sha256Display.isVerified, true);
});

test("G23E-D1.4: manifest.json aligns with /v1/manifest schema and web/site still has 0 forbidden host matches and 0 street addresses", () => {
  const manifest = JSON.parse(readSiteFile("manifest.json"));
  assert.equal(manifest.latest_version, "1.0.1");
  assert.ok(manifest.download_url.endsWith("/v1/downloads/core"));
  assert.equal(manifest.size_bytes, 171051456);
  assert.equal(manifest.core.estimated_size_mb, 163);
  assert.equal(manifest.core.installed_size_mb, 354);
  assert.equal(manifest.core.size_bytes, 171051456);
  assert.equal(manifest.core.installed_size_bytes, 371060824);
  assert.match(manifest.core.sha256, /^[a-f0-9]{64}$/);
  assert.equal(manifest.bundles.core.size_bytes, 171051456);
  assert.equal(manifest.bundles.core.installed_size_bytes, 371060824);
  assert.equal(manifest.model_pack.estimated_size_gb, 12.7);
  assert.equal(manifest.model_pack.size_bytes, 13597961601);
  assert.match(manifest.model_pack.sha256, /^[a-f0-9]{64}$/);
  assert.equal(manifest.model_pack.recommended_disk_gb, 20);
  assert.equal(manifest.bundles.core.api_endpoint, "/v1/downloads/core");
  assert.equal(manifest.bundles.offline_models.size_display, "12.7 GB");

  // Re-confirm 0 forbidden repo-host links across web/site/ and 0 street addresses across HTML
  const forbiddenHost = ["git", "hub.com"].join("");
  const streetPattern = /\b\d{3,5}\s+[A-Z][a-z]+\s+(?:St|Street|Ave|Avenue|Rd|Road|Blvd|Boulevard|Dr|Drive|Ln|Lane|Ct|Court|Way|Pl|Place)\b/;

  let forbiddenCount = 0;
  for (const full of walkFiles(SITE_DIR)) {
    const text = fs.readFileSync(full, "utf8").toLowerCase();
    if (text.includes(forbiddenHost)) forbiddenCount++;
  }
  assert.equal(forbiddenCount, 0, "Expected 0 forbidden repository-host matches across web/site/");

  let streetMatches = 0;
  for (const htmlFile of HTML_FILES) {
    if (streetPattern.test(readSiteFile(htmlFile))) streetMatches++;
  }
  assert.equal(streetMatches, 0, "Expected 0 personal street addresses across web/site/ HTML files");
});

test("G23E-D1.5: app.js live manifest hydration updates DOM sizes/SHA-256 and gracefully falls back to ./manifest.json", async () => {
  const js = readSiteFile("app.js");
  const script = new vm.Script(js, { filename: "app.js" });

  function makeEl() {
    const attrs = new Map();
    return {
      textContent: "",
      attrs,
      setAttribute(k, v) {
        attrs.set(k, String(v));
      },
      getAttribute(k) {
        return attrs.has(k) ? attrs.get(k) : null;
      },
      addEventListener() {}
    };
  }

  function createMockDom() {
    const map = {
      "[data-core-download]": [makeEl()],
      "[data-release-version]": [makeEl()],
      "[data-core-sha256]": [makeEl()],
      "[data-core-sha256-preview]": [makeEl()],
      "[data-core-filename]": [makeEl()],
      "[data-core-size]": [makeEl()],
      "[data-core-installed-size]": [makeEl()],
      "[data-hash-cmd]": [makeEl()],
      "[data-model-pack-filename]": [makeEl()],
      "[data-model-pack-size]": [makeEl()],
      "[data-model-pack-sha256]": [makeEl()],
      "[data-model-pack-sha256-preview]": [makeEl()],
      "[data-manifest-link]": [makeEl()],
      "[data-manifest-status]": [makeEl()]
    };
    return {
      map,
      document: {
        readyState: "complete",
        addEventListener() {},
        querySelector(sel) {
          return (map[sel] && map[sel][0]) || null;
        },
        querySelectorAll(sel) {
          return map[sel] || [];
        }
      }
    };
  }

  // Case A: /v1/manifest unavailable -> falls back cleanly to ./manifest.json
  const fallbackUrls = [];
  const localManifest = JSON.parse(readSiteFile("manifest.json"));
  const domA = createMockDom();
  script.runInNewContext({
    window: {},
    document: domA.document,
    fetch: async (url) => {
      fallbackUrls.push(url);
      if (String(url).includes("/v1/manifest")) {
        throw new Error("Simulated offline preview");
      }
      return { ok: true, json: async () => localManifest };
    }
  });
  await new Promise((resolve) => setTimeout(resolve, 25));

  assert.deepEqual(fallbackUrls, [
    "https://api.likulabs.com/v1/manifest",
    "./manifest.json"
  ]);
  assert.equal(domA.map["[data-core-size]"][0].textContent, "163 MB");
  assert.equal(domA.map["[data-model-pack-size]"][0].textContent, "12.7 GB");
  assert.equal(
    domA.map["[data-core-download]"][0].getAttribute("href"),
    "https://api.likulabs.com/v1/downloads/core"
  );
  assert.equal(domA.map["[data-manifest-status]"][0].textContent, "Local manifest.json fallback");

  // Case B: Live /v1/manifest returns real byte sizes + 64-hex SHA-256
  const liveUrls = [];
  const domB = createMockDom();
  const realHash = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  script.runInNewContext({
    window: {},
    document: domB.document,
    fetch: async (url) => {
      liveUrls.push(url);
      return {
        ok: true,
        json: async () => ({
          latest_version: "1.0.2",
          core: {
            filename: "ApolloSetup-v1.0.2.exe",
            download_url: "https://api.likulabs.com/v1/downloads/core",
            size_bytes: 382730240,
            installed_size_mb: 950,
            sha256: realHash
          },
          model_pack: {
            filename: "Apollo-Offline-Models-v1.0.2.zip",
            size_bytes: 13636521165,
            sha256: realHash
          }
        })
      };
    }
  });
  await new Promise((resolve) => setTimeout(resolve, 25));

  assert.deepEqual(liveUrls, ["https://api.likulabs.com/v1/manifest"]);
  assert.equal(domB.map["[data-release-version]"][0].textContent, "v1.0.2");
  assert.equal(domB.map["[data-core-size]"][0].textContent, "365 MB");
  assert.equal(domB.map["[data-model-pack-size]"][0].textContent, "12.7 GB");
  assert.equal(domB.map["[data-core-sha256]"][0].textContent, realHash);
  assert.equal(domB.map["[data-core-sha256]"][0].getAttribute("data-sha256-state"), "verified");
  assert.equal(
    domB.map["[data-core-sha256-preview]"][0].textContent,
    "SHA-256: 0123456789ab...89abcdef"
  );
  assert.equal(
    domB.map["[data-manifest-link]"][0].getAttribute("href"),
    "https://api.likulabs.com/v1/manifest"
  );
  assert.equal(domB.map["[data-manifest-status]"][0].textContent, "Live /v1/manifest synced");
});

const DOCS_REQUIRED_SECTIONS = [
  "quickstart",
  "activation-models",
  "tutorial-first-song",
  "tutorial-mixer-recording",
  "tutorial-stems-pads",
  "tutorial-synth-fx",
  "auto-updater",
  "shortcuts-export",
  "faq"
];

const DOCS_LINKED_PAGES = [
  "index.html",
  "radio.html",
  "support.html",
  "success.html",
  "privacy.html",
  "refunds.html",
  "terms.html"
];

const TEXT_EXTENSIONS = new Set([
  ".html",
  ".css",
  ".js",
  ".mjs",
  ".json",
  ".svg",
  ".txt",
  ".md",
  ".xml"
]);

function sha256Hex(value) {
  return crypto.createHash("sha256").update(value, "utf8").digest("hex");
}

test("G23P4-01.1: docs.html, docs.css, and assets/docs/screenshots.json exist, are non-empty, and wire styles/app/lightbox cleanly", () => {
  for (const rel of ["docs.html", "docs.css", "assets/docs/screenshots.json"]) {
    const full = path.join(SITE_DIR, rel);
    assert.ok(fs.existsSync(full), `Missing Priority 4 documentation file: ${rel}`);
    const stat = fs.statSync(full);
    assert.ok(stat.size > 0, `Priority 4 documentation file is empty: ${rel}`);
  }

  const docsHtml = readSiteFile("docs.html");
  const stylesMatch = docsHtml.match(/href="styles\.css(?:\?[^"]*)?"/);
  const docsCssMatch = docsHtml.match(/href="docs\.css(?:\?[^"]*)?"/);
  assert.ok(stylesMatch, "docs.html must load styles.css");
  assert.ok(docsCssMatch && docsCssMatch.index > stylesMatch.index, "docs.html must load docs.css after styles.css");
  assert.ok(/src="app\.js(?:\?[^"]*)?"/.test(docsHtml), "docs.html must load app.js");
  assert.ok(docsHtml.includes('role="dialog"'), "docs.html must include accessible lightbox dialog");

  // Verify inline lightbox + TOC script compiles and works behaviorally in a mock DOM sandbox
  const inlineScripts = [...docsHtml.matchAll(/<script(?:\s[^>]*)?>([\s\S]*?)<\/script>/gi)].filter(
    (m) => !/\bsrc=/.test(m[0])
  );
  assert.ok(inlineScripts.length >= 1, "docs.html must contain inline lightbox/TOC script");

  const script = new vm.Script(inlineScripts[0][1], { filename: "docs.html:inline" });
  const listeners = new Map();
  const bodyClasses = new Set();
  const titleEl = { textContent: "" };
  const dimEl = { textContent: "", hidden: true };
  const captionEl = { textContent: "" };
  let closeFocused = false;
  let triggerFocused = false;
  const closeBtn = {
    listeners: {},
    focus() {
      closeFocused = true;
    },
    addEventListener(ev, fn) {
      this.listeners[ev] = fn;
    }
  };
  const stageEl = {
    children: [],
    appendChild(child) {
      this.children.push(child);
      return child;
    }
  };
  const dialogEl = {
    hidden: true,
    listeners: {},
    querySelector(sel) {
      if (sel === "[data-lightbox-stage]") return stageEl;
      if (sel === "[data-lightbox-dim]") return dimEl;
      if (sel === "[data-lightbox-caption]") return captionEl;
      if (sel === "[data-lightbox-close]") return closeBtn;
      return null;
    },
    addEventListener(ev, fn) {
      this.listeners[ev] = fn;
    }
  };
  const fakeThumb = {
    naturalWidth: 1600,
    naturalHeight: 920,
    alt: "Workspace screenshot",
    getAttribute(k) {
      if (k === "src") return "assets/docs/01-arrange-workspace.png";
      if (k === "alt") return "Workspace screenshot";
      if (k === "width") return "1600";
      if (k === "height") return "920";
      return null;
    }
  };
  const fakeFigure = {
    querySelector(sel) {
      if (sel === ".shot-bezel-title") return { textContent: "Arrange Workspace" };
      if (sel === "figcaption") return { textContent: "Full workspace caption" };
      return null;
    }
  };
  const triggerBtn = {
    listeners: {},
    focus() {
      triggerFocused = true;
    },
    querySelector(sel) {
      return sel === "img" ? fakeThumb : null;
    },
    closest(sel) {
      return sel === "figure" ? fakeFigure : null;
    },
    addEventListener(ev, fn) {
      this.listeners[ev] = fn;
    }
  };
  const tocLinkAttrs = new Map();
  const tocLinkClasses = new Set();
  const fakeTocLink = {
    getAttribute(k) {
      return k === "data-toc-link" ? "quickstart" : tocLinkAttrs.get(k) || null;
    },
    setAttribute(k, v) {
      tocLinkAttrs.set(k, String(v));
    },
    removeAttribute(k) {
      tocLinkAttrs.delete(k);
    },
    classList: {
      toggle(cls, on) {
        if (on) tocLinkClasses.add(cls);
        else tocLinkClasses.delete(cls);
      }
    }
  };
  let observedCallback = null;
  class MockIntersectionObserver {
    constructor(cb) {
      observedCallback = cb;
    }
    observe() {}
  }

  const sandbox = {
    window: {
      IntersectionObserver: MockIntersectionObserver,
      location: { hash: "" },
      addEventListener() {}
    },
    IntersectionObserver: MockIntersectionObserver,
    document: {
      readyState: "complete",
      body: {
        classList: {
          add(c) {
            bodyClasses.add(c);
          },
          remove(c) {
            bodyClasses.delete(c);
          }
        }
      },
      getElementById(id) {
        if (id === "docs-lightbox") return dialogEl;
        if (id === "docs-lightbox-title") return titleEl;
        if (id === "quickstart") return { id: "quickstart" };
        return null;
      },
      querySelector() {
        return null;
      },
      querySelectorAll(sel) {
        if (sel === "[data-toc-link]") return [fakeTocLink];
        if (sel === "[data-lightbox-trigger]") return [triggerBtn];
        return [];
      },
      createElement(tag) {
        return { tagName: tag.toUpperCase(), src: "", alt: "" };
      },
      addEventListener(ev, fn) {
        listeners.set(ev, fn);
      }
    }
  };

  script.runInNewContext(sandbox);

  // Trigger IntersectionObserver callback for #quickstart
  assert.ok(typeof observedCallback === "function", "IntersectionObserver must be registered");
  observedCallback([
    { target: { id: "quickstart" }, isIntersecting: true, boundingClientRect: { top: 96 } }
  ]);
  assert.ok(tocLinkClasses.has("is-active"), "TOC link should become active when chapter intersects");
  assert.equal(tocLinkAttrs.get("aria-current"), "location");

  // Open lightbox via trigger click, verify populated metadata & Esc close
  assert.equal(dialogEl.hidden, true);
  triggerBtn.listeners.click();
  assert.equal(dialogEl.hidden, false);
  assert.ok(bodyClasses.has("lightbox-open"));
  assert.equal(closeFocused, true);
  assert.equal(stageEl.children.length, 1);
  assert.equal(stageEl.children[0].src, "assets/docs/01-arrange-workspace.png");
  assert.equal(titleEl.textContent, "Arrange Workspace");
  assert.equal(dimEl.textContent, "1600 x 920 px");
  assert.equal(captionEl.textContent, "Full workspace caption");

  let prevented = false;
  listeners.get("keydown")({
    key: "Escape",
    preventDefault() {
      prevented = true;
    }
  });
  assert.equal(prevented, true);
  assert.equal(dialogEl.hidden, true);
  assert.equal(bodyClasses.has("lightbox-open"), false);
  assert.equal(triggerFocused, true);

  // Re-open and close via backdrop click
  triggerBtn.listeners.click();
  assert.equal(dialogEl.hidden, false);
  dialogEl.listeners.click({ target: dialogEl });
  assert.equal(dialogEl.hidden, true);
});

test("G23P4-01.2: all 8 required documentation sections exist, every TOC/internal #anchor resolves, and manifest specs stay synced", () => {
  const docsHtml = readSiteFile("docs.html");
  const manifest = JSON.parse(readSiteFile("manifest.json"));

  const allIds = new Set([...docsHtml.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));
  for (const sectionId of DOCS_REQUIRED_SECTIONS) {
    assert.ok(
      new RegExp(`<section\\b[^>]*\\bid="${sectionId}"`, "i").test(docsHtml),
      `docs.html missing required <section id="${sectionId}">`
    );
    assert.ok(
      docsHtml.includes(`href="#${sectionId}"`),
      `docs.html TOC missing anchor link href="#${sectionId}"`
    );
  }

  // Every desktop & mobile TOC link and every internal #anchor in docs.html must resolve
  const hashRefs = [...docsHtml.matchAll(/\bhref="#([^"]+)"/g)].map((m) => m[1]);
  assert.ok(hashRefs.length >= DOCS_REQUIRED_SECTIONS.length * 2, "Expected desktop and mobile TOC anchors");
  for (const anchor of hashRefs) {
    assert.ok(allIds.has(anchor), `Unresolved #${anchor} anchor in docs.html`);
  }

  // Every [data-copy-target="#..."] button must resolve to a valid element id
  const copyTargets = [...docsHtml.matchAll(/\bdata-copy-target="#([^"]+)"/g)].map((m) => m[1]);
  assert.ok(copyTargets.length >= 4, "Expected copyable PowerShell/curl/SHA-256 commands in docs.html");
  for (const targetId of copyTargets) {
    assert.ok(allIds.has(targetId), `Unresolved data-copy-target="#${targetId}" in docs.html`);
  }

  // Verified v1.0.1 release sizes and SHA-256 hashes stay aligned with manifest.json
  assert.ok(docsHtml.includes("163 MB"), "docs.html missing Bundle 1 Core download size (163 MB)");
  assert.ok(docsHtml.includes("354 MB"), "docs.html missing Bundle 1 Core installed size (354 MB)");
  assert.ok(docsHtml.includes("12.7 GB"), "docs.html missing Bundle 2 Model Pack size (12.7 GB)");
  assert.ok(
    docsHtml.includes("171,051,456"),
    "docs.html missing Authenticode-signed Core installer byte count (171,051,456)"
  );
  assert.ok(
    docsHtml.includes("371,060,824"),
    "docs.html missing Authenticode-signed Core installed byte count (371,060,824)"
  );
  assert.equal(
    docsHtml.includes("169,947,640"),
    false,
    "docs.html still contains pre-signing Core installer byte count (169,947,640)"
  );
  assert.equal(
    docsHtml.includes("366,525,350"),
    false,
    "docs.html still contains pre-signing Core installed byte count (366,525,350)"
  );
  assert.ok(docsHtml.includes(manifest.core.sha256), "docs.html Core SHA-256 out of sync with manifest.json");
  assert.ok(
    docsHtml.includes(manifest.model_pack.sha256),
    "docs.html Model Pack SHA-256 out of sync with manifest.json"
  );
});

test("G23P4-01.3: every screenshot in docs.html and screenshots.json is a valid 10KB-2MB PNG with matching dimensions, alt, and figcaption", () => {
  const docsHtml = readSiteFile("docs.html");
  const docsAssetsDir = path.join(SITE_DIR, "assets", "docs");
  const screenshots = JSON.parse(readSiteFile("assets/docs/screenshots.json"));

  assert.ok(Array.isArray(screenshots) && screenshots.length >= 6, "screenshots.json must list at least 6 screenshots");
  const validSectionSet = new Set(DOCS_REQUIRED_SECTIONS);
  const manifestBySrc = new Map();
  const seenIds = new Set();

  for (const entry of screenshots) {
    assert.ok(typeof entry.id === "string" && entry.id.trim().length > 0, "screenshot.id required");
    assert.equal(seenIds.has(entry.id), false, `Duplicate screenshot id: ${entry.id}`);
    seenIds.add(entry.id);
    assert.match(entry.filename, /^[a-z0-9-]+\.png$/i, `Unexpected screenshot filename: ${entry.filename}`);
    assert.ok(validSectionSet.has(entry.section), `Invalid screenshot section on ${entry.filename}: ${entry.section}`);
    assert.ok(typeof entry.title === "string" && entry.title.trim().length > 0);
    assert.ok(typeof entry.alt === "string" && entry.alt.trim().length > 0);
    assert.ok(typeof entry.caption === "string" && entry.caption.trim().length > 0);
    manifestBySrc.set(`assets/docs/${entry.filename}`, entry);
  }

  // Every .png on disk under web/site/assets/docs/ must be tracked in screenshots.json
  const diskPngs = fs
    .readdirSync(docsAssetsDir)
    .filter((name) => name.toLowerCase().endsWith(".png"))
    .sort();
  assert.deepEqual(
    diskPngs,
    screenshots.map((s) => s.filename).sort(),
    "Disk PNGs in web/site/assets/docs/ must match screenshots.json 1:1"
  );

  // Every <img> in docs.html must exist on disk
  const allImgTags = [...docsHtml.matchAll(/<img\b[^>]*>/gi)].map((m) => m[0]);
  assert.ok(allImgTags.length > screenshots.length, "docs.html should include logo + all doc screenshots");
  for (const imgTag of allImgTags) {
    const src = imgTag.match(/\bsrc="([^"]+)"/i)?.[1];
    assert.ok(src, `<img> missing src attribute: ${imgTag}`);
    const fullPath = path.resolve(SITE_DIR, src);
    assert.ok(fullPath.startsWith(SITE_DIR), `Image path escapes web/site: ${src}`);
    assert.ok(fs.existsSync(fullPath), `Missing image referenced in docs.html: ${src}`);
  }

  // Every <figure> screenshot must exist, pass PNG magic/size/dimension checks, and have non-empty alt + figcaption
  const figureMatches = [...docsHtml.matchAll(/<figure\b[^>]*>([\s\S]*?)<\/figure>/gi)];
  assert.equal(
    figureMatches.length,
    screenshots.length,
    `Expected ${screenshots.length} screenshot <figure> blocks in docs.html, found ${figureMatches.length}`
  );

  const embeddedSrcs = new Set();
  const pngMagic = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const minBytes = 10 * 1024;
  const maxBytes = 2 * 1024 * 1024;

  for (const match of figureMatches) {
    const figureHtml = match[1];
    const imgTag = figureHtml.match(/<img\b[^>]*>/i)?.[0];
    assert.ok(imgTag, "Screenshot <figure> missing <img> tag");

    const src = imgTag.match(/\bsrc="([^"]+)"/i)?.[1];
    const attrW = Number(imgTag.match(/\bwidth="(\d+)"/i)?.[1]);
    const attrH = Number(imgTag.match(/\bheight="(\d+)"/i)?.[1]);
    const alt = (imgTag.match(/\balt="([^"]*)"/i)?.[1] || "").trim();
    const captionRaw = figureHtml.match(/<figcaption\b[^>]*>([\s\S]*?)<\/figcaption>/i)?.[1] || "";
    const captionText = captionRaw.replace(/<[^>]+>/g, " ").replace(/\s+/g, " ").trim();

    assert.ok(src && src.startsWith("assets/docs/"), `Screenshot <img> must reference assets/docs/: ${src}`);
    assert.ok(alt.length > 0, `Screenshot <img> missing non-empty alt text: ${src}`);
    assert.ok(captionText.length > 0, `Screenshot <figure> missing non-empty <figcaption>: ${src}`);

    const meta = manifestBySrc.get(src);
    assert.ok(meta, `Screenshot ${src} not listed in assets/docs/screenshots.json`);
    assert.equal(embeddedSrcs.has(src), false, `Duplicate screenshot embed in docs.html: ${src}`);
    embeddedSrcs.add(src);

    const fullPath = path.join(SITE_DIR, src);
    assert.ok(fs.existsSync(fullPath), `Screenshot file missing on disk: ${src}`);
    const buf = fs.readFileSync(fullPath);

    // Valid PNG magic header (89 50 4E 47 0D 0A 1A 0A)
    assert.ok(buf.length >= 24, `PNG file truncated: ${src}`);
    assert.ok(buf.subarray(0, 8).equals(pngMagic), `Invalid PNG magic header in ${src}`);

    // Size between 10 KB and 2 MB and matches screenshots.json
    assert.ok(
      buf.length >= minBytes && buf.length <= maxBytes,
      `Screenshot ${src} size ${buf.length} bytes outside [10 KB, 2 MB]`
    );
    assert.equal(buf.length, meta.bytes, `Byte size mismatch between disk and screenshots.json for ${src}`);

    // PNG IHDR width/height matches screenshots.json and HTML width/height attributes
    const pngWidth = buf.readUInt32BE(16);
    const pngHeight = buf.readUInt32BE(20);
    assert.equal(pngWidth, meta.width, `PNG width mismatch vs screenshots.json for ${src}`);
    assert.equal(pngHeight, meta.height, `PNG height mismatch vs screenshots.json for ${src}`);
    assert.equal(attrW, pngWidth, `HTML width attr mismatch vs PNG IHDR for ${src}`);
    assert.equal(attrH, pngHeight, `HTML height attr mismatch vs PNG IHDR for ${src}`);
  }

  assert.equal(
    embeddedSrcs.size,
    screenshots.length,
    "All screenshots in screenshots.json must be embedded in docs.html"
  );
});

test("G23P4-01.4: docs.html is linked in both navigation and footer of all primary site HTML pages", () => {
  for (const page of DOCS_LINKED_PAGES) {
    const html = readSiteFile(page);
    assert.ok(
      /<nav\b[^>]*>[\s\S]*?<a\b[^>]*href="docs\.html"[^>]*>[\s\S]*?<\/a>[\s\S]*?<\/nav>/i.test(html),
      `${page} top <nav> must link to docs.html`
    );
    assert.ok(
      /<footer\b[^>]*>[\s\S]*?<a\b[^>]*href="docs\.html"[^>]*>[\s\S]*?<\/a>[\s\S]*?<\/footer>/i.test(html),
      `${page} <footer> must link to docs.html`
    );
  }
});

test("G23P4-01.5: strict zero-leak check across all web/site/ text files (repo hosts, street addresses, personal identity/paths, real license keys)", () => {
  const forbiddenHosts = [
    ["git", "hub.com"].join(""),
    ["git", "lab.com"].join(""),
    ["bit", "bucket.org"].join("")
  ];
  const streetPattern =
    /\b\d{3,5}\s+[A-Z][a-z]+\s+(?:St|Street|Ave|Avenue|Rd|Road|Blvd|Boulevard|Dr|Drive|Ln|Lane|Ct|Court|Way|Pl|Place)\b/;
  const userPathPattern = /[A-Za-z]:[\\/]Users[\\/]/i;
  const apolloKeyPattern = /\bAPOLLO-(?:PRO|FND|STU|DEV)-[A-Z0-9*]{4}-[A-Z0-9*]{4}-[A-Z0-9*]{4}\b/gi;
  const allowedPlaceholderKeys = new Set([
    "APOLLO-PRO-XXXX-XXXX-XXXX",
    "APOLLO-FND-XXXX-XXXX-XXXX",
    "APOLLO-PRO-****-****-XXXX",
    "APOLLO-FND-****-****-XXXX"
  ]);
  // SHA-256 digests of forbidden PII / sandbox key values (stored hashed so no sensitive strings live in web/site/)
  const forbiddenTokenHashes = new Set([
    "8bd4600383129ca7818682c5e9d43a4f9f8ab9e6a311cd9263281c8f983ec468",
    "fe4d1366977677a92babda71458fd6632314693c12ca90b478b30b7944b0fae2",
    "69d3990891913d8f43f0dc104384c89694b5557fe5a8855a61c86e131fb2bbdd"
  ]);

  const scannedRelPaths = new Set();
  for (const full of walkFiles(SITE_DIR)) {
    const ext = path.extname(full).toLowerCase();
    if (!TEXT_EXTENSIONS.has(ext)) continue;

    const rel = path.relative(SITE_DIR, full).replace(/\\/g, "/");
    scannedRelPaths.add(rel);
    const raw = fs.readFileSync(full, "utf8");
    const lower = raw.toLowerCase();

    for (const host of forbiddenHosts) {
      assert.equal(lower.includes(host), false, `Forbidden repository host (${host}) found in ${rel}`);
    }

    assert.equal(
      streetPattern.test(raw),
      false,
      `Possible personal street address detected in ${rel}`
    );

    assert.equal(
      userPathPattern.test(raw),
      false,
      `Personal Windows user directory path leaked in ${rel}`
    );

    // Every APOLLO-* key in web/site/ must be an approved placeholder, never a real minted/sandbox key
    const keyMatches = raw.match(apolloKeyPattern) || [];
    for (const key of keyMatches) {
      assert.ok(
        allowedPlaceholderKeys.has(key.toUpperCase()),
        `Non-placeholder Apollo license key leaked in ${rel}: ${key}`
      );
      assert.equal(
        forbiddenTokenHashes.has(sha256Hex(key.toLowerCase())),
        false,
        `Forbidden sandbox license key leaked in ${rel}`
      );
    }

    // Check individual alphanumeric tokens and adjacent pairs against forbidden PII digests
    const tokens = lower.match(/[a-z0-9]+/g) || [];
    for (let i = 0; i < tokens.length; i++) {
      assert.equal(
        forbiddenTokenHashes.has(sha256Hex(tokens[i])),
        false,
        `Forbidden personal identifier token leaked in ${rel}`
      );
      if (i + 1 < tokens.length) {
        assert.equal(
          forbiddenTokenHashes.has(sha256Hex(`${tokens[i]} ${tokens[i + 1]}`)),
          false,
          `Forbidden personal name leaked in ${rel}`
        );
        assert.equal(
          forbiddenTokenHashes.has(sha256Hex(`${tokens[i]}${tokens[i + 1]}`)),
          false,
          `Forbidden compact personal identifier leaked in ${rel}`
        );
      }
    }
  }

  for (const requiredTextFile of [
    "docs.html",
    "docs.css",
    "assets/docs/screenshots.json",
    "index.html",
    "radio.html",
    "support.html",
    "success.html",
    "privacy.html",
    "refunds.html",
    "terms.html"
  ]) {
    assert.ok(
      scannedRelPaths.has(requiredTextFile),
      `Zero-leak scan did not include ${requiredTextFile}`
    );
  }
});

test("G23G-01.1: trademark hygiene - no direct MPC product claims; visible MPC only appears in a nominative compatibility + non-affiliation sentence naming inMusic Brands", () => {
  const forbiddenClaims = [
    "16-Pad MPC",
    "MPC Chopper",
    "MPC Sampler",
    "MPC Deck",
    "MPC Workflow",
    "MPC projects",
    "MPC sample",
    "MPC Stem",
    "MPC Sample Track",
    "MPC Live",
    "MPC .xpm"
  ];

  let disclosureCount = 0;
  const scanned = [];
  for (const full of walkFiles(SITE_DIR)) {
    const ext = path.extname(full).toLowerCase();
    if (!TEXT_EXTENSIONS.has(ext)) continue;
    const rel = path.relative(SITE_DIR, full).replace(/\\/g, "/");
    if (rel === "test_site.mjs") continue;
    scanned.push(rel);

    const raw = fs.readFileSync(full, "utf8");
    const lowerRaw = raw.toLowerCase();
    for (const claim of forbiddenClaims) {
      assert.equal(
        lowerRaw.includes(claim.toLowerCase()),
        false,
        `Direct MPC product claim "${claim}" found in ${rel}`
      );
    }

    // Any uppercase MPC word must live on a line that is a nominative compatibility sentence with a non-affiliation statement.
    for (const line of raw.split(/\r?\n/)) {
      if (!/\bMPC\b/.test(line)) continue;
      disclosureCount += 1;
      assert.match(line, /not affiliated with/i, `MPC mentioned without non-affiliation statement in ${rel}: ${line.trim()}`);
      assert.match(line, /inMusic Brands/, `MPC mentioned without inMusic Brands in ${rel}: ${line.trim()}`);
      assert.match(line, /compatib|works with|including Akai MPC-style/i, `MPC mention is not a nominative compatibility sentence in ${rel}`);
    }

    // Lowercase/other-case MPC is only allowed as internal CSS class/identifier tokens (mpc-*), never as visible copy.
    // CSS/HTML comments are not visible copy, so internal source-file references there are tolerated.
    const withoutDisclosure = raw
      .replace(/\/\*[\s\S]*?\*\//g, "")
      .replace(/<!--[\s\S]*?-->/g, "")
      .split(/\r?\n/)
      .filter((line) => !/\bMPC\b/.test(line))
      .join("\n")
      .replace(/[A-Za-z0-9_.#-]*mpc-[A-Za-z0-9_-]+/gi, "");
    assert.equal(/mpc/i.test(withoutDisclosure), false, `Stray visible "MPC" text in ${rel}`);
  }

  assert.ok(scanned.includes("index.html") && scanned.includes("docs.html"), "Trademark scan must include index.html and docs.html");
  assert.ok(disclosureCount >= 2, "Expected the compatibility disclosure in both index.html and docs.html");

  for (const rel of ["index.html", "docs.html"]) {
    const html = readSiteFile(rel);
    const m = html.match(/id="compatibility-disclosure"[\s\S]*?(?=<\/div>\s*(?:<\/div>|<\/details>|<h|<section|<footer)|$)/);
    assert.ok(m, `${rel} is missing #compatibility-disclosure`);
    assert.match(m[0], /\bMPC\b/, `${rel} disclosure must contain the nominative MPC reference`);
    assert.match(m[0], /not affiliated with, sponsored by, or endorsed by inMusic Brands, Inc\./, `${rel} disclosure missing non-affiliation statement`);
  }
});

test("G23G-01.2: docs.html documents laptop-friendly navigation shortcuts alongside Home/End", () => {
  const html = readSiteFile("docs.html");
  const section = html.slice(html.indexOf('id="shortcuts-export"'));
  assert.ok(section.length > 100, "shortcuts-export section missing");
  const rows = [...section.matchAll(/<tr>([\s\S]*?)<\/tr>/g)].map((m) =>
    m[1]
      .replace(/<\/kbd>\s*\+\s*<kbd>/g, "+")
      .replace(/<[^>]+>/g, "")
      .replace(/&uarr;/g, "Up")
      .replace(/&darr;/g, "Down")
      .replace(/&larr;/g, "Left")
      .replace(/&rarr;/g, "Right")
      .replace(/\s+/g, " ")
      .trim()
  );
  const find = (re) => rows.find((r) => re.test(r));

  const start = find(/Shift\+Up/);
  assert.ok(start, "Shift+Up row missing");
  assert.match(start, /Ctrl\+Shift\+Left/);
  assert.match(start, /song start/i);

  const end = find(/Shift\+Down/);
  assert.ok(end, "Shift+Down row missing");
  assert.match(end, /Ctrl\+Shift\+Right/);
  assert.match(end, /track end/i);

  const loop = find(/Alt\+Left/);
  assert.ok(loop, "Alt+Left row missing");
  assert.match(loop, /Alt\+Right/);
  assert.match(loop, /loop region/i);

  assert.ok(find(/^Home \/ Shift\+Home/), "Home / Shift+Home row must remain");
  assert.ok(find(/^End \/ Shift\+End/), "End / Shift+End row must remain");
});

test("G23P5-01.1: radio.html and unified Apollo chevron page switcher are wired across all Apollo pages", () => {
  const radioHtml = readSiteFile("radio.html");
  for (const requiredId of [
    "radio-featured-hero",
    "radio-channels-dial",
    "radio-chart-list",
    "radio-submit-form",
    "radio-mini-player",
    "radio-mini-vote",
    "radio-mini-seek"
  ]) {
    assert.ok(radioHtml.includes(`id="${requiredId}"`), `radio.html missing id="${requiredId}"`);
  }
  assert.ok(radioHtml.includes('name="cover"'), "radio.html submission form must accept optional cover art");
  assert.ok(radioHtml.includes('name="notes"'), "radio.html submission form must accept creator DAW notes");

  for (const page of HTML_FILES) {
    const html = readSiteFile(page);
    assert.ok(html.includes("data-apollo-page-toggle"), `${page} missing unified Apollo chevron page toggle`);
    assert.ok(html.includes("data-apollo-page-menu"), `${page} missing unified Apollo chevron page menu`);
    assert.ok(/styles\.css\?v=/.test(html), `${page} missing cache-busted styles.css query param`);
    assert.ok(/app\.js\?v=/.test(html), `${page} missing cache-busted app.js query param`);
  }

  // Cross-subdomain theme cookie sync contract check: app.js must read & write string themePref via LIKULABS_AUTH
  const js = readSiteFile("app.js");
  assert.ok(js.includes('authApi.readSharedTheme("pastel")'), "app.js must read shared theme string from LIKULABS_AUTH");
  assert.ok(js.includes("authApi.writeSharedTheme(themePref)"), "app.js must write string themePref to LIKULABS_AUTH");
  assert.equal(js.includes("writeSharedTheme({"), false, "app.js must not pass an object to writeSharedTheme");
});

test("G23P5-01.2: remix.js SMF MIDI parser/encoder, key transposer, ZIP bundler, and radio.html Workbench DOM contract", async () => {
  const radioHtml = readSiteFile("radio.html");
  for (const id of [
    "remix-workbench",
    "wb-play-btn",
    "wb-bpm-slider",
    "wb-tr-down",
    "wb-tr-up",
    "wb-stems-host",
    "wb-piano-canvas",
    "wb-dl-midi",
    "wb-dl-zip",
    "wb-dl-wav",
    "wb-pub-form"
  ]) {
    assert.ok(radioHtml.includes(`id="${id}"`), `radio.html missing Remix Workbench id="${id}"`);
  }
  assert.ok(/src="remix\.js\?v=/.test(radioHtml), "radio.html must load cache-busted remix.js");

  const remixJs = readSiteFile("remix.js");
  const script = new vm.Script(remixJs, { filename: "remix.js" });
  const sandbox = { window: {}, TextEncoder, TextDecoder, Blob, Uint8Array, Uint32Array, DataView };
  script.runInNewContext(sandbox);
  const helpers = sandbox.window.APOLLO_REMIX_HELPERS;
  assert.ok(helpers, "remix.js must expose window.APOLLO_REMIX_HELPERS");

  assert.equal(helpers.midiNoteName(60), "C4");
  assert.equal(helpers.transposeKeyLabel("F Dorian", 2), "G Dorian");
  assert.equal(helpers.transposeKeyLabel("Bb Major", -1), "A Major");

  // Round-trip SMF MIDI encode -> parse with BPM change & +2 semitone transpose (drums channel 9 stays untransposed)
  const model = {
    ticksPerBeat: 480,
    bpm: 84,
    loopBars: 4,
    tracks: [
      { id: "drums", label: "Kit", channel: 9, program: 0, notes: [{ startTick: 0, durationTick: 120, pitch: 36, velocity: 100 }] },
      { id: "keys", label: "Rhodes", channel: 1, program: 4, notes: [{ startTick: 0, durationTick: 480, pitch: 60, velocity: 96 }] }
    ]
  };
  const encoded = helpers.encodeMidi(model, 96, 2);
  assert.equal(encoded[0], 0x4d); // 'M'
  assert.equal(encoded[1], 0x54); // 'T'
  assert.equal(encoded[2], 0x68); // 'h'
  assert.equal(encoded[3], 0x64); // 'd'
  const reparsed = helpers.parseMidi(encoded);
  assert.ok(reparsed, "encodeMidi output must parse cleanly via parseMidi");
  assert.equal(reparsed.bpm, 96);
  const drumsTrack = reparsed.tracks.find((t) => t.id === "drums");
  const keysTrack = reparsed.tracks.find((t) => t.id === "keys");
  assert.equal(drumsTrack.notes[0].pitch, 36, "Drums must remain untransposed");
  assert.equal(keysTrack.notes[0].pitch, 62, "Melodic track must transpose +2 semitones (60 -> 62)");

  // Pure-JS PKZIP bundler integrity
  const zipBlob = helpers.buildZip([
    { name: "remix.mid", data: encoded },
    { name: "recipe.json", data: new TextEncoder().encode('{"ok":true}') }
  ]);
  const zipBytes = new Uint8Array(await zipBlob.arrayBuffer());
  assert.equal(zipBytes[0], 0x50); // 'P'
  assert.equal(zipBytes[1], 0x4b); // 'K'
  assert.equal(zipBytes[2], 0x03);
  assert.equal(zipBytes[3], 0x04);
});

test("G23P5-01.3: zero third-party streaming brand names or developer OAuth jargon, plus centered Sign-In modal in auth.js", () => {
  const forbiddenPhrases = [
    "siriusxm",
    "apple music",
    "cloudflare secrets",
    "client credentials",
    "oauth is wired"
  ];
  for (const full of walkFiles(SITE_DIR)) {
    const ext = path.extname(full).toLowerCase();
    if (![".html", ".js", ".css"].includes(ext)) continue;
    const rel = path.relative(SITE_DIR, full).replace(/\\/g, "/");
    if (rel === "test_site.mjs") continue;
    const lower = fs.readFileSync(full, "utf8").toLowerCase();
    for (const phrase of forbiddenPhrases) {
      assert.equal(lower.includes(phrase), false, `Forbidden brand/jargon phrase "${phrase}" found in ${rel}`);
    }
  }

  const authJs = readSiteFile("auth.js");
  assert.ok(authJs.includes("openAuthModal"), "auth.js must provide centered openAuthModal dialog");
  assert.ok(authJs.includes("hasGoogle || hasGithub"), "auth.js must only render social OAuth buttons when enabled");
  assert.ok(authJs.includes("consumeOAuthErrorFromUrl"), "auth.js must parse and strip ?auth_error= redirects cleanly");
});

test("Track B (v1.0.1): docs.html signed byte-count sync, canonical custom-domain defaults, and zero stale sandbox fallback IDs", () => {
  const docsHtml = readSiteFile("docs.html");
  const appJs = readSiteFile("app.js");
  const manifestRaw = readSiteFile("manifest.json");
  const manifest = JSON.parse(manifestRaw);
  const sponsorFeed = JSON.parse(readSiteFile("assets/sponsor_feed_v1.json"));

  // 1. Authenticode-signed Core installer & installed byte counts locked across manifest.json and docs.html
  const signedCoreBytes = 171051456;
  const signedInstalledBytes = 371060824;
  const signedCoreFormatted = signedCoreBytes.toLocaleString("en-US");
  const signedInstalledFormatted = signedInstalledBytes.toLocaleString("en-US");

  assert.equal(manifest.size_bytes, signedCoreBytes);
  assert.equal(manifest.core.size_bytes, signedCoreBytes);
  assert.equal(manifest.core.installed_size_bytes, signedInstalledBytes);
  assert.equal(manifest.bundles.core.size_bytes, signedCoreBytes);
  assert.equal(manifest.bundles.core.installed_size_bytes, signedInstalledBytes);

  const coreByteCount = docsHtml.split(signedCoreFormatted).length - 1;
  const installedByteCount = docsHtml.split(signedInstalledFormatted).length - 1;
  assert.ok(
    coreByteCount >= 2,
    `docs.html must cite signed installer size ${signedCoreFormatted} in both intro prose and requirements table (found ${coreByteCount})`
  );
  assert.ok(
    installedByteCount >= 2,
    `docs.html must cite signed installed size ${signedInstalledFormatted} in both intro prose and requirements table (found ${installedByteCount})`
  );

  for (const staleBytes of ["169,947,640", "169947640", "366,525,350", "366525350"]) {
    assert.equal(
      docsHtml.includes(staleBytes),
      false,
      `docs.html must not contain pre-signing byte count ${staleBytes}`
    );
    assert.equal(
      manifestRaw.includes(staleBytes),
      false,
      `manifest.json must not contain pre-signing byte count ${staleBytes}`
    );
  }

  // 2. Zero stale Stripe sandbox fallback IDs in web/site/app.js; live production Stripe price IDs locked
  const staleSandboxIds = [
    "prod_VpSZxbrPOmAjHA",
    "price_1UnnerRV6rqYeqQEZ7Mk8DPT",
    "price_1UnnerRV6rqYeqQEI1KciYnV",
    "price_1UnnerRV6rqYeqQEGhZSJJKa",
    "price_1Unner"
  ];
  for (const staleId of staleSandboxIds) {
    assert.equal(
      appJs.includes(staleId),
      false,
      `app.js must not contain stale sandbox Stripe ID ${staleId}`
    );
  }

  const defaultSandbox = { window: {} };
  new vm.Script(appJs, { filename: "app.js" }).runInNewContext(defaultSandbox);
  const cfg = defaultSandbox.window.APOLLO_CONFIG;
  assert.equal(cfg.apiBaseUrl, "https://api.likulabs.com");
  assert.equal(cfg.customApiBaseUrl, "https://api.likulabs.com");
  assert.equal(cfg.downloadsBaseUrl, "https://api.likulabs.com");
  assert.equal(cfg.coreDownloadUrl, "https://api.likulabs.com/v1/downloads/core");
  assert.equal(cfg.manifestUrl, "https://api.likulabs.com/v1/manifest");
  assert.equal(cfg.supportEmail, "support@likulabs.com");
  assert.equal(cfg.plans.apollo_pro_monthly.stripePriceId, "price_1UpESiRi1Ut8a9igTmhvv52C");
  assert.equal(cfg.plans.apollo_pro_annual.stripePriceId, "price_1UpETHRi1Ut8a9igHKKd4a7x");
  assert.equal(cfg.plans.apollo_founder_lifetime.stripePriceId, "price_1UpETVRi1Ut8a9igxjkITnhX");

  // Backward-compatible override for legacy v1.0.0 Workers endpoint must remain functional
  const legacyOverride = {
    window: { APOLLO_CONFIG: { apiBaseUrl: "https://apollo-license-api.liku408.workers.dev" } }
  };
  new vm.Script(appJs, { filename: "app.js" }).runInNewContext(legacyOverride);
  assert.equal(
    legacyOverride.window.APOLLO_CONFIG.coreDownloadUrl,
    "https://apollo-license-api.liku408.workers.dev/v1/downloads/core"
  );
  assert.equal(
    legacyOverride.window.APOLLO_CONFIG.manifestUrl,
    "https://apollo-license-api.liku408.workers.dev/v1/manifest"
  );

  // 3. Zero legacy workers.dev / likulabs.cloud / pages.dev defaults in app.js, manifest.json, and docs.html
  const legacyDefaults = ["workers.dev", "likulabs.cloud", "pages.dev", "support@likulabs.cloud"];
  for (const [label, content] of [
    ["app.js", appJs],
    ["manifest.json", manifestRaw],
    ["docs.html", docsHtml]
  ]) {
    const lower = content.toLowerCase();
    for (const legacy of legacyDefaults) {
      assert.equal(
        lower.includes(legacy),
        false,
        `${label} must not contain legacy default host/email "${legacy}"`
      );
    }
  }

  assert.equal(manifest.api_base_url, "https://api.likulabs.com");
  assert.equal(manifest.downloads_base_url, "https://api.likulabs.com");
  assert.equal(manifest.download_url, "https://api.likulabs.com/v1/downloads/core");
  assert.equal(manifest.core.download_url, "https://api.likulabs.com/v1/downloads/core");
  assert.equal(manifest.model_pack.download_url, "https://api.likulabs.com/v1/downloads/model-pack");
  assert.equal(manifest.bundles.core.download_url, "https://api.likulabs.com/v1/downloads/core");
  assert.equal(manifest.bundles.offline_models.download_url, "https://api.likulabs.com/v1/downloads/model-pack");
  assert.equal(manifest.sponsor_feed_url, "https://apollo.likulabs.com/assets/sponsor_feed_v1.json");
  assert.equal(manifest.support_email, "support@likulabs.com");

  // 4. sponsor_feed_v1.json uses canonical apollo.likulabs.com for house click_urls while keeping v1.0.0 allowlist hosts
  assert.ok(sponsorFeed.allowed_click_hosts.includes("apollo.likulabs.com"));
  assert.ok(sponsorFeed.allowed_click_hosts.includes("likulabs.com"));
  assert.ok(
    sponsorFeed.allowed_click_hosts.includes("apollo.likulabs.cloud") &&
      sponsorFeed.allowed_click_hosts.includes("likulabs-apollo.pages.dev"),
    "sponsor_feed_v1.json must retain backward-compatible v1.0.0 hosts in allowed_click_hosts"
  );
  for (const slot of sponsorFeed.slots) {
    const clickLower = String(slot.click_url).toLowerCase();
    for (const legacy of legacyDefaults) {
      assert.equal(
        clickLower.includes(legacy),
        false,
        `sponsor_feed_v1.json slot ${slot.id} click_url must not use legacy default "${legacy}"`
      );
    }
    if (slot.network === "house") {
      assert.ok(
        slot.click_url.startsWith("https://apollo.likulabs.com/"),
        `House slot ${slot.id} must target https://apollo.likulabs.com/`
      );
    }
  }

  // 5. packaging/apollo_core.iss uses canonical likulabs.com / apollo.likulabs.com metadata with zero legacy hosts
  const issPath = path.resolve(SITE_DIR, "../../packaging/apollo_core.iss");
  if (fs.existsSync(issPath)) {
    const issText = fs.readFileSync(issPath, "utf8");
    const issLower = issText.toLowerCase();
    for (const legacy of legacyDefaults) {
      assert.equal(
        issLower.includes(legacy),
        false,
        `packaging/apollo_core.iss must not contain legacy default "${legacy}"`
      );
    }
    assert.ok(issText.includes('#define AppPublisherURL "https://likulabs.com"'));
    assert.ok(issText.includes('#define AppSupportURL "https://apollo.likulabs.com/support.html"'));
    assert.ok(issText.includes('#define AppUpdatesURL "https://apollo.likulabs.com/#download"'));
  }
});

test("G23P5-01.4: app-specific 1200x630 Open Graph PNGs and revolving /og/apollo.png Pages Worker", async () => {
  const pngMagic = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const ogAssets = [
    "assets/og/apollo-daw-1.png",
    "assets/og/apollo-daw-2.png",
    "assets/og/apollo-daw-3.png",
    "assets/og/apollo-daw-4.png",
    "assets/og/apollo-daw-5.png",
    "assets/og/apollo-radio.png",
    "assets/og/apollo-docs.png"
  ];
  for (const rel of ogAssets) {
    const buf = fs.readFileSync(path.join(SITE_DIR, rel));
    assert.ok(buf.length > 20_000, `OG asset too small: ${rel}`);
    assert.deepEqual(buf.subarray(0, 8), pngMagic, `Invalid PNG magic in ${rel}`);
    assert.equal(buf.readUInt32BE(16), 1200, `${rel} width must be 1200`);
    assert.equal(buf.readUInt32BE(20), 630, `${rel} height must be 630`);
  }

  const indexHtml = readSiteFile("index.html");
  assert.ok(indexHtml.includes('property="og:image" content="https://apollo.likulabs.com/og/apollo.png"'));
  assert.ok(indexHtml.includes('name="twitter:image" content="https://apollo.likulabs.com/og/apollo.png"'));
  assert.ok(indexHtml.includes('name="twitter:card" content="summary_large_image"'));

  const radioHtml = readSiteFile("radio.html");
  assert.ok(radioHtml.includes('property="og:image" content="https://apollo.likulabs.com/assets/og/apollo-radio.png"'));
  assert.ok(radioHtml.includes('name="twitter:image" content="https://apollo.likulabs.com/assets/og/apollo-radio.png"'));

  const docsHtml = readSiteFile("docs.html");
  assert.ok(docsHtml.includes('property="og:image" content="https://apollo.likulabs.com/assets/og/apollo-docs.png"'));
  assert.ok(docsHtml.includes('name="twitter:image" content="https://apollo.likulabs.com/assets/og/apollo-docs.png"'));

  for (const page of ["support.html", "success.html"]) {
    const html = readSiteFile(page);
    assert.ok(html.includes('property="og:image"'), `${page} must declare og:image`);
    assert.ok(html.includes('name="twitter:card" content="summary_large_image"'), `${page} must declare twitter:card`);
  }

  // Test Cloudflare Pages Advanced Mode _worker.js rotation & routing
  const workerMod = await import(new URL("./_worker.js", import.meta.url));
  const { selectApolloOgViewIndex } = workerMod;
  const worker = workerMod.default;
  const tenMin = 10 * 60 * 1000;

  assert.equal(selectApolloOgViewIndex(new URL("https://apollo.likulabs.com/og/apollo.png"), 0), 0);
  assert.equal(selectApolloOgViewIndex(new URL("https://apollo.likulabs.com/og/apollo.png"), tenMin), 1);
  assert.equal(selectApolloOgViewIndex(new URL("https://apollo.likulabs.com/og/apollo.png"), tenMin * 4), 4);
  assert.equal(selectApolloOgViewIndex(new URL("https://apollo.likulabs.com/og/apollo.png"), tenMin * 5), 0);
  assert.equal(selectApolloOgViewIndex(new URL("https://apollo.likulabs.com/og/apollo.png?view=3"), 0), 2);
  assert.equal(selectApolloOgViewIndex(new URL("https://apollo.likulabs.com/og/apollo.png?view=5"), 0), 4);

  const fetchedUrls = [];
  const fakeAssets = {
    async fetch(req) {
      const u = new URL(req.url);
      fetchedUrls.push(`${req.method} ${u.pathname}`);
      if (u.pathname.startsWith("/assets/og/apollo-daw-")) {
        return new Response(new Uint8Array([0x89, 0x50, 0x4e, 0x47]), {
          status: 200,
          headers: { "Content-Type": "image/png" }
        });
      }
      return new Response("ok-static", { status: 200 });
    }
  };

  const ogGet = await worker.fetch(new Request("https://apollo.likulabs.com/og/apollo.png?view=4"), { ASSETS: fakeAssets });
  assert.equal(ogGet.status, 200);
  assert.equal(ogGet.headers.get("Content-Type"), "image/png");
  assert.equal(ogGet.headers.get("X-Apollo-Og-View"), "4/5");
  assert.match(ogGet.headers.get("Cache-Control") || "", /max-age=300/);
  assert.equal((await ogGet.arrayBuffer()).byteLength, 4);

  const ogHead = await worker.fetch(new Request("https://apollo.likulabs.com/og/apollo.png?view=2", { method: "HEAD" }), { ASSETS: fakeAssets });
  assert.equal(ogHead.status, 200);
  assert.equal(ogHead.headers.get("X-Apollo-Og-View"), "2/5");
  assert.equal((await ogHead.arrayBuffer()).byteLength, 0);

  const staticRes = await worker.fetch(new Request("https://apollo.likulabs.com/radio.html"), { ASSETS: fakeAssets });
  assert.equal(await staticRes.text(), "ok-static");
  assert.deepEqual(fetchedUrls, [
    "GET /assets/og/apollo-daw-4.png",
    "HEAD /assets/og/apollo-daw-2.png",
    "GET /radio.html"
  ]);

  // Verify hardened HTTP security headers on both dynamic OG route and static passthrough
  for (const res of [ogGet, ogHead, staticRes]) {
    assert.match(res.headers.get("Strict-Transport-Security") || "", /max-age=31536000/);
    assert.match(res.headers.get("Content-Security-Policy") || "", /default-src 'self'/);
    assert.equal(res.headers.get("X-Content-Type-Options"), "nosniff");
    assert.equal(res.headers.get("X-Frame-Options"), "DENY");
    assert.equal(res.headers.get("Referrer-Policy"), "strict-origin-when-cross-origin");
    assert.match(res.headers.get("Permissions-Policy") || "", /camera=\(\)/);
  }

  const headersFile = readSiteFile("_headers");
  assert.ok(headersFile.includes("Strict-Transport-Security: max-age=31536000"));
  assert.ok(headersFile.includes("Content-Security-Policy:"));
  assert.ok(headersFile.includes("Permissions-Policy:"));
});
