import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const HUB_DIR = __dirname;

const REQUIRED_FILES = [
  "index.html",
  "security.html",
  "security.js",
  "styles.css",
  "auth.js",
  "app.js",
  "_headers",
  "assets/likulabs-mark.svg",
  "assets/apollo-logo.svg",
  "assets/audio/apollo-drums.mp3",
  "assets/audio/apollo-bass.mp3",
  "assets/audio/apollo-keys.mp3",
  "assets/audio/apollo-lead.mp3",
  "assets/apollo/01-arrange-workspace.png",
  "assets/apollo/02-mixer-console.png",
  "assets/apollo/03-piano-roll-midi.png",
  "assets/apollo/04-stem-studio-chopper.png",
  "assets/apollo/05-synth-fx-rack.png",
  "assets/apollo/06-settings-license-updater.png",
  "assets/apollo/07-neural-gpu-settings.png",
  "assets/og/likulabs-hub.png",
  "assets/previews/apollo-radio-charts.png",
  "assets/previews/showoff-dual-studio.png",
  "assets/previews/presenter-builder-overview.png",
  "assets/previews/audience-poll-and-questions.png",
  "assets/previews/civicbrief-map-hub.png",
  "assets/previews/civicbrief-311-boundary.png",
  "assets/previews/resident-dashboard.png",
  "assets/previews/benefit-passport-los-altos.png",
  "test_hub.mjs"
];

const TEXT_EXTENSIONS = new Set([".html", ".css", ".js", ".mjs", ".svg", ".json"]);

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

function readHubFile(relPath) {
  return fs.readFileSync(path.join(HUB_DIR, relPath), "utf8");
}

test("HUB-01: all required likulabs.com hub, audio stem, and screenshot files exist", () => {
  for (const rel of REQUIRED_FILES) {
    const full = path.join(HUB_DIR, rel);
    assert.ok(fs.existsSync(full), `Missing required hub file: ${rel}`);
    assert.ok(fs.statSync(full).size > 0, `Hub file is empty: ${rel}`);
  }
});

test("HUB-02: strictly zero external CDNs, trackers, repository-host links, or PII leaks", () => {
  const forbiddenSubstrings = [
    ["git", "hub.com"].join(""),
    ["git", "lab.com"].join(""),
    ["bit", "bucket.org"].join(""),
    "gstatic.com",
    "tailwindcss",
    "fonts.googleapis.com",
    "googletagmanager.com",
    "google-analytics.com",
    "likulabs.cloud",
    "workers.dev",
    "pages.dev"
  ];
  const streetPattern =
    /\b\d{3,5}\s+[A-Z][a-z]+\s+(?:St|Street|Ave|Avenue|Rd|Road|Blvd|Boulevard|Dr|Drive|Ln|Lane|Ct|Court|Way|Pl|Place)\b/;
  const userPathPattern = /[A-Za-z]:[\\/]Users[\\/]/i;

  for (const full of walkFiles(HUB_DIR)) {
    const rel = path.relative(HUB_DIR, full).replace(/\\/g, "/");
    if (rel === "test_hub.mjs") continue;
    if (!TEXT_EXTENSIONS.has(path.extname(full).toLowerCase())) continue;
    const raw = fs.readFileSync(full, "utf8");
    const lower = raw.toLowerCase();

    for (const token of forbiddenSubstrings) {
      assert.equal(lower.includes(token), false, `Forbidden reference "${token}" found in ${rel}`);
    }
    assert.equal(streetPattern.test(raw), false, `Possible street address detected in ${rel}`);
    assert.equal(userPathPattern.test(raw), false, `Local Windows user path leaked in ${rel}`);
  }
});

test("HUB-03: canonical LikuLabs branding, Vision menu, lightbox modal, and zero visible HIG label", () => {
  const html = readHubFile("index.html");
  assert.ok(html.includes("LikuLabs"));
  assert.ok(html.includes("support@likulabs.com"));
  assert.ok(html.includes("https://apollo.likulabs.com"));
  assert.ok(html.includes('id="brand-dropdown"'));
  assert.ok(html.includes('data-menu-panel="settings"'));
  assert.ok(html.includes('data-menu-panel="login"'));
  assert.ok(html.includes('data-menu-panel="about"'));
  assert.ok(html.includes('id="interface-lightbox"'));
  assert.match(html, /src="auth\.js(\?v=[^"]+)?"/);
  assert.ok(html.includes(">Vision<"));
  assert.ok(html.includes('id="dock-prev-btn"'));
  assert.ok(html.includes('id="dock-next-btn"'));

  for (const mode of ["pastel", "light", "dark", "system"]) {
    assert.ok(html.includes(`data-theme-choice="${mode}"`), `Missing appearance mode: ${mode}`);
  }
  for (const cvd of ["normal", "deuteranopia", "protanopia", "tritanopia"]) {
    assert.ok(html.includes(`data-cvd-choice="${cvd}"`), `Missing vision filter choice: ${cvd}`);
  }

  const bodyOnly = html.slice(html.indexOf("<body"));
  assert.equal(/>[^<]*\bHIG\b[^<]*</.test(bodyOnly), false, "Visible UI must not display 'HIG' label");
});

test("HUB-04: app.js wires real subdomains, 4 audio stems, 7 Apollo interface screens, and carousel wrap", () => {
  const js = readHubFile("app.js");
  const script = new vm.Script(js, { filename: "web/hub/app.js" });
  const sandbox = { window: {} };
  script.runInNewContext(sandbox);

  const hub = sandbox.window.LIKULABS_HUB;
  assert.ok(hub, "window.LIKULABS_HUB must be initialized");
  assert.deepEqual(
    Array.from(hub.APPS, (a) => a.id),
    ["studio", "apollo", "showoff", "civicbrief"]
  );
  assert.equal(hub.DEFAULT_MANIFEST_URL, "https://api.likulabs.com/v1/manifest");
  assert.equal(hub.DEFAULT_CORE_DOWNLOAD_URL, "https://api.likulabs.com/v1/downloads/core");

  const showoff = hub.APPS.find((a) => a.id === "showoff");
  const civic = hub.APPS.find((a) => a.id === "civicbrief");
  assert.match(showoff.tagline, /look ma, no clickers/i);
  assert.match(civic.tagline, /civicpulse/i);
  assert.equal(showoff.domain, "showoff.likulabs.com");
  assert.equal(showoff.primaryCta.href, "https://showoff.likulabs.com");
  assert.equal(civic.domain, "civicbrief.likulabs.com");
  assert.equal(civic.primaryCta.href, "https://civicbrief.likulabs.com");

  assert.equal(hub.APOLLO_STEM_CONFIG.length, 4);
  assert.equal(hub.APOLLO_SCREENS.length, 7);
  for (const scr of hub.APOLLO_SCREENS) {
    assert.ok(scr.hotspots.length >= 2, `Screen ${scr.id} must define interactive hotspots`);
    assert.ok(fs.existsSync(path.join(HUB_DIR, scr.src)), `Missing screen asset: ${scr.src}`);
  }

  // Infinite carousel index wrap-around
  assert.equal(hub.stepCarouselIndex(0, -1, 4), 3);
  assert.equal(hub.stepCarouselIndex(3, 1, 4), 0);
  assert.equal(hub.resolveAppIndexFromHash("#apollo"), 1);
  assert.equal(hub.resolveAppIndexFromHash("#showoff"), 2);
  assert.equal(hub.resolveAppIndexFromHash("#civicbrief"), 3);
  assert.equal(hub.formatByteSize(169975168, "162 MB"), "162 MB");
});

test("HUB-05: real Apollo audio stems & PNG screenshots pass binary integrity checks", () => {
  const pngMagic = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  for (const rel of REQUIRED_FILES) {
    const full = path.join(HUB_DIR, rel);
    const buf = fs.readFileSync(full);
    if (rel.endsWith(".mp3")) {
      assert.ok(buf.length > 50_000, `MP3 stem too small: ${rel} (${buf.length} B)`);
      const isId3 = buf.subarray(0, 3).toString("ascii") === "ID3";
      const isMpegSync = buf[0] === 0xff && (buf[1] & 0xe0) === 0xe0;
      assert.ok(isId3 || isMpegSync, `Invalid MP3 header in ${rel}`);
    } else if (rel.endsWith(".png")) {
      assert.ok(buf.length > 10_000, `PNG too small: ${rel}`);
      assert.deepEqual(buf.subarray(0, 8), pngMagic, `Invalid PNG signature in ${rel}`);
    }
  }
});

test("HUB-06: auth.js compiles cleanly, toggles OAuth buttons by provider availability, and handles auth_error cleanly", async () => {
  const authJs = readHubFile("auth.js");
  const stylesCss = readHubFile("styles.css");
  assert.ok(stylesCss.includes(".liku-auth-modal"), "hub styles.css must style centered .liku-auth-modal");

  let replacedUrl = null;
  let mockProviders = { email: true, google: false, github: false };
  const script = new vm.Script(authJs, { filename: "web/hub/auth.js" });
  const sandbox = {
    URLSearchParams,
    fetch: async () => ({
      ok: true,
      status: 200,
      async json() {
        return { authenticated: false, user: null, licenses: [], providers: mockProviders };
      }
    }),
    window: {
      location: { hostname: "www.likulabs.com", pathname: "/", search: "?auth_error=cancelled", hash: "#apollo" },
      history: {
        replaceState(_s, _t, nextUrl) {
          replacedUrl = nextUrl;
        }
      }
    },
    document: { cookie: "" }
  };
  script.runInNewContext(sandbox);

  const auth = sandbox.window.LIKULABS_AUTH;
  assert.ok(auth, "window.LIKULABS_AUTH must exist");
  assert.equal(auth.DEFAULT_AUTH_ORIGIN, "https://auth.likulabs.com");
  assert.equal(auth.initialsFor("Tay Liku", "tay@likulabs.com"), "TL");
  const client = auth.createAuthClient();
  assert.equal(client.getState().authenticated, false);
  assert.equal(typeof client.openAuthModal, "function");
  assert.match(client.getState().message, /cancelled/i);
  assert.equal(replacedUrl, "/#apollo");
  assert.equal(authJs.toLowerCase().includes("cloudflare secrets"), false);
  assert.equal(authJs.toLowerCase().includes("oauth is wired"), false);

  const container = { innerHTML: "", querySelectorAll: () => [], querySelector: () => null, addEventListener() {} };
  client.mountPanel(container);
  await client.refreshSession();
  assert.equal(container.innerHTML.includes('data-auth-oauth="google"'), false);
  assert.equal(container.innerHTML.includes('data-auth-oauth="github"'), false);

  mockProviders = { email: true, google: true, github: true };
  await client.refreshSession();
  assert.equal(container.innerHTML.includes('data-auth-oauth="google"'), true);
  assert.equal(container.innerHTML.includes('data-auth-oauth="github"'), true);
  assert.equal(container.innerHTML.includes("Continue with Google"), true);
  assert.equal(container.innerHTML.includes("Continue with GitHub"), true);
});

test("HUB-07: overflow detection enables infinite-carousel arrows and updates state cleanly in mock DOM", () => {
  const js = readHubFile("app.js");
  const script = new vm.Script(js, { filename: "web/hub/app.js" });

  function makeEl(id = "") {
    const attrs = new Map();
    const listeners = {};
    const classes = new Set();
    const children = [];
    const el = {
      id,
      hidden: false,
      checked: false,
      textContent: "",
      innerHTML: "",
      offsetLeft: 0,
      offsetWidth: 110,
      scrollWidth: 440,
      clientWidth: 320,
      scrollLeft: 0,
      dataset: {},
      style: {
        props: {},
        setProperty(k, v) {
          this.props[k] = v;
        }
      },
      classList: {
        add(c) { classes.add(c); },
        remove(c) { classes.delete(c); },
        toggle(c, force) {
          if (typeof force === "boolean") {
            if (force) classes.add(c);
            else classes.delete(c);
            return force;
          }
          if (classes.has(c)) { classes.delete(c); return false; }
          classes.add(c); return true;
        },
        contains(c) { return classes.has(c); }
      },
      setAttribute(k, v) { attrs.set(k, String(v)); },
      getAttribute(k) { return attrs.has(k) ? attrs.get(k) : null; },
      addEventListener(ev, fn) { (listeners[ev] = listeners[ev] || []).push(fn); },
      dispatch(ev, payload = {}) {
        for (const fn of listeners[ev] || []) fn(payload);
      },
      appendChild(child) {
        child.offsetLeft = children.length * 110;
        children.push(child);
        return child;
      },
      querySelector() { return null; },
      querySelectorAll() { return []; },
      contains() { return false; },
      scrollTo(opts) {
        if (opts && typeof opts.left === "number") el.scrollLeft = opts.left;
      },
      _children: children,
      _attrs: attrs
    };
    return el;
  }

  const byId = {
    "likulabs-shell": makeEl("likulabs-shell"),
    "stage-content": makeEl("stage-content"),
    "dock-carousel": makeEl("dock-carousel"),
    "liquid-dock": makeEl("liquid-dock"),
    "liquid-lens": makeEl("liquid-lens"),
    "dock-prev-btn": makeEl("dock-prev-btn"),
    "dock-next-btn": makeEl("dock-next-btn"),
    "dock-hint": makeEl("dock-hint"),
    "top-context-label": makeEl("top-context-label"),
    "brand-menu-btn": makeEl("brand-menu-btn"),
    "brand-chevron": makeEl("brand-chevron"),
    "brand-dropdown": makeEl("brand-dropdown"),
    "menu-settings-badge": makeEl("menu-settings-badge"),
    "menu-immersive-btn": makeEl("menu-immersive-btn"),
    "menu-immersive-label": makeEl("menu-immersive-label"),
    "menu-immersive-badge": makeEl("menu-immersive-badge"),
    "btn-exit-immersive": makeEl("btn-exit-immersive"),
    "btn-mode-window": makeEl("btn-mode-window"),
    "btn-mode-immersive": makeEl("btn-mode-immersive"),
    "toggle-reduced-transparency": makeEl("toggle-reduced-transparency"),
    "toggle-reduced-motion": makeEl("toggle-reduced-motion"),
    "panel-settings": makeEl("panel-settings"),
    "panel-login": makeEl("panel-login"),
    "panel-about": makeEl("panel-about")
  };
  byId["brand-dropdown"].hidden = true;

  const doc = {
    readyState: "complete",
    documentElement: makeEl("html"),
    getElementById(id) { return byId[id] || null; },
    createElement() { return makeEl(); },
    querySelector() { return null; },
    querySelectorAll() { return []; },
    addEventListener() {}
  };

  const sandbox = {
    window: {
      location: { hash: "", pathname: "/" },
      addEventListener() {},
      matchMedia: () => ({ matches: false, addEventListener() {} })
    },
    document: doc,
    setTimeout: (fn) => fn(),
    setInterval: () => 1,
    clearInterval() {}
  };

  script.runInNewContext(sandbox);
  const hub = sandbox.window.LIKULABS_HUB;

  assert.equal(hub.getState().overflowing, true);
  assert.equal(byId["stage-content"].innerHTML.includes("Explore Apollo"), false);
  assert.equal(byId["stage-content"].innerHTML.includes('class="hero-actions"'), false);

  byId["brand-dropdown"].hidden = false;
  byId["menu-immersive-btn"].dispatch("click");
  assert.equal(hub.getState().isImmersive, true);
  assert.equal(byId["brand-dropdown"].hidden, true);
  assert.equal(byId["menu-immersive-label"].textContent, "Exit Immersive Stage");
  byId["menu-immersive-btn"].dispatch("click");
  assert.equal(hub.getState().isImmersive, false);

  byId["dock-prev-btn"].dispatch("click");
  assert.equal(hub.getState().activeAppId, "civicbrief");
  byId["dock-next-btn"].dispatch("click");
  assert.equal(hub.getState().activeAppId, "studio");

  byId["liquid-dock"].clientWidth = 560;
  hub.syncDockMetrics();
  assert.equal(hub.getState().overflowing, false);
});

test("HUB-08: Studio Hub facelift removes hero Explore Apollo, places Immersive between Login & About, and wires 1200x630 OG & revolving suite previews", () => {
  const html = readHubFile("index.html");
  const js = readHubFile("app.js");

  // 1. Open Graph & Twitter summary_large_image metadata + valid 1200x630 PNG dimensions
  assert.ok(html.includes('property="og:image" content="https://www.likulabs.com/assets/og/likulabs-hub.png"'));
  assert.ok(html.includes('property="og:image:width" content="1200"'));
  assert.ok(html.includes('property="og:image:height" content="630"'));
  assert.ok(html.includes('name="twitter:card" content="summary_large_image"'));
  assert.ok(html.includes('name="twitter:image" content="https://www.likulabs.com/assets/og/likulabs-hub.png"'));

  const ogPng = fs.readFileSync(path.join(HUB_DIR, "assets/og/likulabs-hub.png"));
  assert.equal(ogPng.readUInt32BE(16), 1200, "likulabs-hub.png width must be 1200");
  assert.equal(ogPng.readUInt32BE(20), 630, "likulabs-hub.png height must be 630");

  // 2. Enter Immersive Stage sits inside chevron menu strictly after Login and before About Us
  const loginIdx = html.indexOf('data-menu-panel="login"');
  const immersiveIdx = html.indexOf('id="menu-immersive-btn"');
  const aboutIdx = html.indexOf('data-menu-panel="about"');
  assert.ok(loginIdx > 0 && immersiveIdx > 0 && aboutIdx > 0, "Chevron menu must contain Login, Immersive, and About Us");
  assert.ok(
    loginIdx < immersiveIdx && immersiveIdx < aboutIdx,
    "Enter Immersive Stage must be placed strictly below Login and above About Us"
  );

  // 3. Studio Hub omits hero primaryCta/secondaryCta; suite apps define rich summaries & revolving preview assets
  const sandbox = { window: {} };
  new vm.Script(js, { filename: "web/hub/app.js" }).runInNewContext(sandbox);
  const apps = sandbox.window.LIKULABS_HUB.APPS;
  const studio = apps.find((a) => a.id === "studio");
  assert.equal(studio.primaryCta ?? null, null);
  assert.equal(studio.secondaryCta ?? null, null);

  const expectedCounts = { apollo: 5, showoff: 3, civicbrief: 3 };
  for (const [id, minCount] of Object.entries(expectedCounts)) {
    const app = apps.find((a) => a.id === id);
    assert.ok(app.cardSummary && app.cardSummary.length >= 60, `${id} must define descriptive cardSummary`);
    assert.ok(Array.isArray(app.cardPreviews) && app.cardPreviews.length >= minCount, `${id} must define >= ${minCount} cardPreviews`);
    for (const slide of app.cardPreviews) {
      assert.ok(slide.label && slide.src, `${id} preview slide needs label and src`);
      assert.ok(fs.existsSync(path.join(HUB_DIR, slide.src)), `Missing suite preview asset: ${slide.src}`);
    }
  }
});

test("HUB-09: zero repeated cards in LikuLabs lineup, honest Security & Trust page, and strict _headers", () => {
  const indexHtml = readHubFile("index.html");
  const securityHtml = readHubFile("security.html");
  const securityJs = readHubFile("security.js");
  const headersRaw = readHubFile("_headers");
  const js = readHubFile("app.js");

  // 1. Lineup deduplication & zero repeated preview images across Showoff/CivicBrief tabs
  const sandbox = { window: {} };
  new vm.Script(js, { filename: "web/hub/app.js" }).runInNewContext(sandbox);
  const hub = sandbox.window.LIKULABS_HUB;

  const suiteApps = hub.APPS.slice(1);
  assert.deepEqual(
    Array.from(suiteApps, (a) => a.id),
    ["apollo", "showoff", "civicbrief"],
    "LikuLabs suite lineup must contain strictly the 3 unique apps with zero duplicates"
  );
  assert.equal(new Set(suiteApps.map((a) => a.id)).size, suiteApps.length);

  const showoffImgs = hub.SHOWOFF_BEATS.map((b) => b.previewSrc);
  assert.equal(new Set(showoffImgs).size, showoffImgs.length, "SHOWOFF_BEATS must not repeat preview images");

  const civicImgs = Object.values(hub.CIVIC_LENSES).map((l) => l.previewSrc);
  assert.equal(new Set(civicImgs).size, civicImgs.length, "CIVIC_LENSES must not repeat preview images");

  // 2. Security & Trust page linked from hub About panel & footer, zero inline scripts, compiles cleanly
  assert.ok(indexHtml.includes('href="security.html"'), "index.html must link to security.html");
  assert.equal(/<script(?:\s[^>]*)?>\s*[^<\s]/.test(securityHtml), false, "security.html must contain zero inline scripts");
  new vm.Script(securityJs, { filename: "web/hub/security.js" });

  // 3. Honest trust posture: Stripe PCI-DSS Level 1, exact app data flows (strictly once each), zero false compliance claims
  assert.ok(securityHtml.includes("PCI-DSS Level 1"), "security.html must note Stripe PCI-DSS Level 1");
  assert.ok(securityHtml.includes("PBKDF2-SHA256"), "security.html must document exact PBKDF2-SHA256 password hashing");
  assert.ok(securityHtml.includes("PKCE (S256)"), "security.html must document OAuth PKCE (S256)");
  assert.ok(securityHtml.includes("EXIF"), "security.html must document CivicBrief EXIF scrubbing");
  assert.ok(securityHtml.includes("6-character room code"), "security.html must document Showoff room codes");
  assert.ok(securityHtml.includes("Protected Health Information (PHI)"), "security.html must clearly state non-PHI scope");
  assert.equal(/we are hipaa certified|hipaa-certified platform|soc 2-aligned|hsts preload|signed sha-256 manifests/i.test(securityHtml), false, "security.html must not contain overstated compliance/crypto claims");
  assert.equal(/preload/i.test(headersRaw), false, "web/hub/_headers must not declare HSTS preload before hstspreload.org submission");

  const trustAppMatches = Array.from(securityHtml.matchAll(/data-trust-app="([^"]+)"/g), (m) => m[1]);
  assert.deepEqual(trustAppMatches, ["apollo", "showoff", "civicbrief"], "security.html must list each suite app strictly once");

  // 4. Hardened _headers for www.likulabs.com
  for (const requiredHeader of [
    "Strict-Transport-Security:",
    "Content-Security-Policy:",
    "script-src 'self'",
    "X-Content-Type-Options: nosniff",
    "X-Frame-Options: DENY",
    "Referrer-Policy: strict-origin-when-cross-origin",
    "Permissions-Policy:"
  ]) {
    assert.ok(headersRaw.includes(requiredHeader), `web/hub/_headers missing ${requiredHeader}`);
  }
});
