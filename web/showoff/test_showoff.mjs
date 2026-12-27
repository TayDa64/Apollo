import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { fileURLToPath } from "node:url";

const DIR = path.dirname(fileURLToPath(import.meta.url));
const PNG_MAGIC = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

const REQUIRED = [
  "index.html",
  "styles.css",
  "auth.js",
  "app.js",
  "assets/likulabs-mark.svg",
  "assets/screenshots/presenter-builder-overview.png",
  "assets/screenshots/semantic-parse-workflow.png",
  "assets/screenshots/deck-authoring-workflow.png",
  "assets/screenshots/live-session-started.png",
  "assets/screenshots/audience-poll-and-questions.png",
  "assets/screenshots/audience-captions.png",
  "assets/screenshots/presenter-auth-enterprise.png"
];

test("SHOWOFF-01: all subdomain assets and 7 real screenshots exist with valid PNG signatures", () => {
  for (const rel of REQUIRED) {
    const full = path.join(DIR, rel);
    assert.ok(fs.existsSync(full), `Missing ${rel}`);
    const buf = fs.readFileSync(full);
    assert.ok(buf.length > 0, `Empty ${rel}`);
    if (rel.endsWith(".png")) {
      assert.deepEqual(buf.subarray(0, 8), PNG_MAGIC, `Invalid PNG: ${rel}`);
    }
  }
});

test("SHOWOFF-02: zero external CDNs, trackers, or HIG labels; links cleanly across LikuLabs suite", () => {
  const html = fs.readFileSync(path.join(DIR, "index.html"), "utf8");
  assert.ok(html.includes("showoff.likulabs.com"));
  assert.ok(html.includes("https://www.likulabs.com"));
  assert.ok(html.includes("https://apollo.likulabs.com"));
  assert.ok(html.includes("https://civicbrief.likulabs.com"));
  assert.match(html, /src="auth\.js(\?v=[^"]+)?"/);
  assert.equal(html.toLowerCase().includes("github.com"), false);
  assert.equal(html.toLowerCase().includes("tailwindcss"), false);
  const body = html.slice(html.indexOf("<body"));
  assert.equal(/>[^<]*\bHIG\b[^<]*</.test(body), false);
});

test("SHOWOFF-03: app.js compiles and exposes 4 simulator slides and 7 hotspot screens", () => {
  const js = fs.readFileSync(path.join(DIR, "app.js"), "utf8");
  const sandbox = { window: {} };
  new vm.Script(js, { filename: "web/showoff/app.js" }).runInNewContext(sandbox);
  assert.equal(sandbox.window.LIKULABS_SHOWOFF.SIM_SLIDES.length, 4);
  assert.equal(sandbox.window.LIKULABS_SHOWOFF.SCREENS.length, 7);
});
