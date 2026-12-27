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
  "assets/screenshots/resident-dashboard.png",
  "assets/screenshots/incident-intake.png",
  "assets/screenshots/benefit-passport-los-altos.png",
  "assets/screenshots/rent-draft-ab1482.png"
];

test("CIVIC-01: all subdomain assets and 4 real screenshots exist with valid PNG signatures", () => {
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

test("CIVIC-02: zero external CDNs, trackers, or HIG labels; links cleanly across LikuLabs suite", () => {
  const html = fs.readFileSync(path.join(DIR, "index.html"), "utf8");
  assert.ok(html.includes("civicbrief.likulabs.com"));
  assert.ok(html.includes("https://www.likulabs.com"));
  assert.ok(html.includes("https://apollo.likulabs.com"));
  assert.ok(html.includes("https://showoff.likulabs.com"));
  assert.match(html, /src="auth\.js(\?v=[^"]+)?"/);
  assert.equal(html.toLowerCase().includes("github.com"), false);
  assert.equal(html.toLowerCase().includes("tailwindcss"), false);
  const body = html.slice(html.indexOf("<body"));
  assert.equal(/>[^<]*\bHIG\b[^<]*</.test(body), false);
});

test("CIVIC-03: anonymous screener resolves Los Altos 94022 (with CSA), rejects ZIP+4 and unsupported ZIPs without guessing", () => {
  const js = fs.readFileSync(path.join(DIR, "app.js"), "utf8");
  const sandbox = { window: {} };
  new vm.Script(js, { filename: "web/civicbrief/app.js" }).runInNewContext(sandbox);
  const { evaluateBenefitScreen, SCREENS } = sandbox.window.LIKULABS_CIVICBRIEF;

  assert.equal(SCREENS.length, 4);

  const la = evaluateBenefitScreen("94022", 3, 3400);
  assert.equal(la.resolved, true);
  assert.match(la.city, /Los Altos/i);
  assert.ok(la.programs.some((p) => p.name.includes("CSA")));

  const zipPlus4 = evaluateBenefitScreen("94022-1234", 3, 3400);
  assert.equal(zipPlus4.resolved, false);
  assert.match(zipPlus4.reason, /not silently shortened/i);

  const unknown = evaluateBenefitScreen("10001", 2, 2000);
  assert.equal(unknown.resolved, false);
  assert.match(unknown.reason, /unresolved/i);
});
