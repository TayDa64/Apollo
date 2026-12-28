#!/usr/bin/env node
/**
 * LikuLabs Auth Worker — OAuth Provisioning & Live Verification Utility
 *
 * Security guarantees:
 * - Never accepts secrets via CLI arguments (prevents shell-history & process-list exposure).
 * - Never prints secret values to stdout/stderr or writes them to disk.
 * - Uses project-local wrangler (never creates %USERPROFILE%\.wrangler).
 *
 * Usage:
 *   node scripts/configure_oauth.mjs --verify-only
 *   node scripts/configure_oauth.mjs --provider google
 *   node scripts/configure_oauth.mjs --provider github
 *   node scripts/configure_oauth.mjs --provider both
 *
 * Non-interactive CI/automation alternative (secrets via process env, never CLI args):
 *   LIKULABS_GOOGLE_CLIENT_ID=... LIKULABS_GOOGLE_CLIENT_SECRET=... \
 *   LIKULABS_GITHUB_CLIENT_ID=... LIKULABS_GITHUB_CLIENT_SECRET=... \
 *   node scripts/configure_oauth.mjs --provider both --from-env
 */
import fs from "node:fs";
import path from "node:path";
import readline from "node:readline";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const AUTH_WORKER_DIR = path.resolve(__dirname, "..");
const AUTH_ORIGIN = "https://auth.likulabs.com";
const SUITE_ORIGINS = [
  "https://www.likulabs.com",
  "https://apollo.likulabs.com",
  "https://showoff.likulabs.com",
  "https://civicbrief.likulabs.com"
];

function printHelp() {
  console.log(`LikuLabs Social OAuth Provisioner & Verifier (auth.likulabs.com)

Required OAuth App Settings:
  Google Cloud Console (APIs & Services -> Credentials -> OAuth 2.0 Web Client):
    - Authorized JavaScript origins: https://auth.likulabs.com
    - Authorized redirect URI:       ${AUTH_ORIGIN}/v1/auth/oauth/google/callback

  GitHub Developer Settings (Settings -> Developer settings -> OAuth Apps):
    - Homepage URL:                  https://www.likulabs.com
    - Authorization callback URL:    ${AUTH_ORIGIN}/v1/auth/oauth/github/callback

Commands:
  node scripts/configure_oauth.mjs --verify-only
  node scripts/configure_oauth.mjs --provider google
  node scripts/configure_oauth.mjs --provider github
  node scripts/configure_oauth.mjs --provider both
  node scripts/configure_oauth.mjs --provider both --from-env
`);
}

function resolveWranglerJs() {
  const candidates = [
    path.join(AUTH_WORKER_DIR, "node_modules", "wrangler", "bin", "wrangler.js"),
    path.resolve(AUTH_WORKER_DIR, "..", "worker", "node_modules", "wrangler", "bin", "wrangler.js"),
    path.resolve(AUTH_WORKER_DIR, "..", "civicbrief-worker", "node_modules", "wrangler", "bin", "wrangler.js")
  ];
  for (const candidate of candidates) {
    if (fs.existsSync(candidate)) return candidate;
  }
  throw new Error(
    "Could not locate local wrangler/bin/wrangler.js under web/auth-worker, web/worker, or web/civicbrief-worker."
  );
}

function promptInput(label, { hidden = false } = {}) {
  return new Promise((resolve, reject) => {
    if (!process.stdin.isTTY) {
      reject(new Error(`Interactive TTY required to prompt for ${label}. Use --from-env for non-interactive runs.`));
      return;
    }
    if (!hidden) {
      const rl = readline.createInterface({ input: process.stdin, output: process.stdout });
      rl.question(`${label}: `, (answer) => {
        rl.close();
        resolve(answer.trim());
      });
      return;
    }

    process.stdout.write(`${label} (hidden): `);
    const stdin = process.stdin;
    const wasRaw = stdin.isRaw;
    stdin.setRawMode(true);
    stdin.resume();
    stdin.setEncoding("utf8");
    let buf = "";

    const cleanup = () => {
      stdin.setRawMode(Boolean(wasRaw));
      stdin.pause();
      stdin.removeListener("data", onData);
    };

    const onData = (ch) => {
      if (ch === "\u0003") {
        cleanup();
        process.stdout.write("\n");
        reject(new Error("Cancelled by user."));
        return;
      }
      if (ch === "\r" || ch === "\n") {
        cleanup();
        process.stdout.write("\n");
        resolve(buf.trim());
        return;
      }
      if (ch === "\u007f" || ch === "\b") {
        if (buf.length > 0) buf = buf.slice(0, -1);
        return;
      }
      buf += ch;
    };

    stdin.on("data", onData);
  });
}

function putWranglerSecret(wranglerJs, name, rawValue) {
  const value = String(rawValue || "").trim();
  if (!value) {
    throw new Error(`Refusing to upload empty secret for ${name}.`);
  }
  const result = spawnSync(process.execPath, [wranglerJs, "secret", "put", name], {
    cwd: AUTH_WORKER_DIR,
    input: value,
    encoding: "utf8",
    shell: false,
    stdio: ["pipe", "pipe", "pipe"]
  });
  if (result.status !== 0) {
    const errText = (result.stderr || result.stdout || "").trim();
    throw new Error(`wrangler secret put ${name} failed (exit ${result.status}): ${errText}`);
  }
  console.log(`  [ok] Uploaded Cloudflare secret: ${name} (length=${value.length}, value redacted)`);
}

function validateCredentialPair(provider, clientId, clientSecret) {
  const id = String(clientId || "").trim();
  const secret = String(clientSecret || "").trim();
  if (!id || !secret) {
    throw new Error(`${provider}: both Client ID and Client Secret are required.`);
  }
  if (/\s/.test(id) || /\s/.test(secret)) {
    throw new Error(`${provider}: credentials must not contain internal whitespace.`);
  }
  if (provider === "google" && !id.endsWith(".apps.googleusercontent.com")) {
    throw new Error(
      `google: Client ID should end with ".apps.googleusercontent.com" (received prefix "${id.slice(0, 8)}...").`
    );
  }
  if (secret.length < 12) {
    throw new Error(`${provider}: Client Secret appears too short (length=${secret.length}).`);
  }
  return { id, secret };
}

async function verifyLive({ expectedProviders = {} } = {}) {
  let failures = 0;
  const check = (ok, msg) => {
    if (ok) {
      console.log(`  [PASS] ${msg}`);
    } else {
      failures++;
      console.error(`  [FAIL] ${msg}`);
    }
  };

  console.log(`\nVerifying live ${AUTH_ORIGIN} and *.likulabs.com auth endpoints...`);

  const healthRes = await fetch(`${AUTH_ORIGIN}/health`);
  const health = healthRes.ok ? await healthRes.json() : null;
  check(healthRes.status === 200 && Boolean(health?.ok), `GET /health -> HTTP ${healthRes.status}`);

  const provRes = await fetch(`${AUTH_ORIGIN}/v1/auth/providers`);
  const provData = provRes.ok ? await provRes.json() : null;
  const providers = provData?.providers || {};
  check(
    provRes.status === 200 && providers.email === true,
    `GET /v1/auth/providers -> ${JSON.stringify(providers)}`
  );

  for (const [name, expected] of Object.entries(expectedProviders)) {
    check(
      providers[name] === expected,
      `Provider "${name}" expected=${expected}, actual=${providers[name]}`
    );
  }

  for (const origin of SUITE_ORIGINS) {
    const sessRes = await fetch(`${AUTH_ORIGIN}/v1/auth/session`, {
      headers: { Origin: origin }
    });
    const acao = sessRes.headers.get("Access-Control-Allow-Origin");
    const acac = sessRes.headers.get("Access-Control-Allow-Credentials");
    check(
      sessRes.status === 200 && acao === origin && acac === "true",
      `CORS /v1/auth/session for ${origin} -> HTTP ${sessRes.status} (ACAO=${acao || "missing"})`
    );
  }

  for (const provider of ["google", "github"]) {
    const startUrl = `${AUTH_ORIGIN}/v1/auth/oauth/${provider}/start?return_to=${encodeURIComponent(
      "https://www.likulabs.com/"
    )}`;
    const res = await fetch(startUrl, { redirect: "manual" });
    if (providers[provider]) {
      const loc = res.headers.get("Location") || "";
      const setCookie = res.headers.get("Set-Cookie") || "";
      const expectedHost = provider === "google" ? "https://accounts.google.com/o/oauth2/v2/auth" : "https://github.com/login/oauth/authorize";
      const expectedCallback = `${AUTH_ORIGIN}/v1/auth/oauth/${provider}/callback`;
      let parsedLoc = null;
      try {
        parsedLoc = new URL(loc);
      } catch {
        parsedLoc = null;
      }
      check(
        res.status === 302 &&
          Boolean(parsedLoc) &&
          `${parsedLoc.origin}${parsedLoc.pathname}` === expectedHost &&
          parsedLoc.searchParams.get("redirect_uri") === expectedCallback &&
          parsedLoc.searchParams.get("code_challenge_method") === "S256" &&
          /likulabs_oauth_tx=/.test(setCookie),
        `OAuth ${provider} /start -> 302 to ${expectedHost} with PKCE S256 & callback ${expectedCallback}`
      );
    } else {
      const bodyText = await res.text();
      check(
        res.status === 503 && !/secret|wrangler|cloudflare/i.test(bodyText),
        `OAuth ${provider} /start (not yet configured) -> clean HTTP ${res.status} without internal jargon`
      );
    }
  }

  for (const origin of SUITE_ORIGINS) {
    const siteRes = await fetch(`${origin}/`);
    check(siteRes.status === 200, `Live site ${origin}/ -> HTTP ${siteRes.status}`);
  }

  if (failures > 0) {
    console.error(`\nVerification completed with ${failures} failure(s).`);
    process.exitCode = 1;
  } else {
    console.log("\nAll live auth & suite checks PASSED.");
  }
}

async function main() {
  const args = process.argv.slice(2);
  if (args.includes("--help") || args.includes("-h")) {
    printHelp();
    return;
  }

  const verifyOnly = args.includes("--verify-only");
  const fromEnv = args.includes("--from-env");
  const providerIdx = args.indexOf("--provider");
  const providerArg = providerIdx >= 0 ? String(args[providerIdx + 1] || "").toLowerCase() : "";

  if (verifyOnly) {
    await verifyLive();
    return;
  }

  if (!["google", "github", "both"].includes(providerArg)) {
    printHelp();
    process.exitCode = 2;
    return;
  }

  const targets = providerArg === "both" ? ["google", "github"] : [providerArg];
  const wranglerJs = resolveWranglerJs();
  const expectedProviders = {};

  for (const provider of targets) {
    const upper = provider.toUpperCase();
    const rawId = fromEnv
      ? process.env[`LIKULABS_${upper}_CLIENT_ID`]
      : await promptInput(`${upper}_CLIENT_ID`);
    const rawSecret = fromEnv
      ? process.env[`LIKULABS_${upper}_CLIENT_SECRET`]
      : await promptInput(`${upper}_CLIENT_SECRET`, { hidden: true });

    const { id, secret } = validateCredentialPair(provider, rawId, rawSecret);
    console.log(`\nProvisioning ${provider} OAuth secrets on likulabs-auth-api...`);
    putWranglerSecret(wranglerJs, `${upper}_CLIENT_ID`, id);
    putWranglerSecret(wranglerJs, `${upper}_CLIENT_SECRET`, secret);
    expectedProviders[provider] = true;
  }

  await verifyLive({ expectedProviders });
}

main().catch((err) => {
  console.error(`Error: ${err instanceof Error ? err.message : String(err)}`);
  process.exitCode = 1;
});
