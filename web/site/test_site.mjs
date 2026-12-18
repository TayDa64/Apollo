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
    "162 MB",
    "350 MB",
    "ApolloSetup-v1.0.0.exe",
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

test("G23E-D1.2: index.html highlights SHA-256 verified In-App Auto-Updater in Download and FAQ sections", () => {
  const html = readSiteFile("index.html");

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

  const faqMatch = html.match(/<section\b[^>]*\bid="faq"[\s\S]*?<\/section>/i);
  assert.ok(faqMatch, "Missing #faq section");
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
  assert.equal(manifest.latest_version, "1.0.0");
  assert.ok(manifest.download_url.endsWith("/v1/downloads/core"));
  assert.equal(manifest.core.estimated_size_mb, 162);
  assert.equal(manifest.core.installed_size_mb, 350);
  assert.equal(manifest.core.size_bytes, 169947640);
  assert.match(manifest.core.sha256, /^[a-f0-9]{64}$/);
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
    "https://apollo-license-api.liku408.workers.dev/v1/manifest",
    "./manifest.json"
  ]);
  assert.equal(domA.map["[data-core-size]"][0].textContent, "162 MB");
  assert.equal(domA.map["[data-model-pack-size]"][0].textContent, "12.7 GB");
  assert.equal(
    domA.map["[data-core-download]"][0].getAttribute("href"),
    "https://apollo-license-api.liku408.workers.dev/v1/downloads/core"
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
            download_url: "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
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

  assert.deepEqual(liveUrls, ["https://apollo-license-api.liku408.workers.dev/v1/manifest"]);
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
    "https://apollo-license-api.liku408.workers.dev/v1/manifest"
  );
  assert.equal(domB.map["[data-manifest-status]"][0].textContent, "Live /v1/manifest synced");
});
