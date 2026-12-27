import test from "node:test";
import assert from "node:assert/strict";
import worker, { sanitizeReturnUrl } from "../src/index.ts";

/**
 * Minimal deterministic in-memory D1 + KV harness for auth-worker contract tests.
 */
function createMockEnv(overrides = {}) {
  const users = new Map(); // id -> row
  const sessions = new Map(); // token_hash -> row
  const licenses = new Map(); // `${user_id}:${license_key}` -> row
  const oauth = new Map(); // `${provider}:${provider_user_id}` -> user_id
  const kvStore = new Map();

  const AUTH_DB = {
    prepare(sql) {
      let params = [];
      const stmt = {
        bind(...vals) {
          params = vals;
          return stmt;
        },
        async first() {
          const q = sql.replace(/\s+/g, " ").trim();
          if (q.startsWith("SELECT id FROM users WHERE email = ?")) {
            for (const u of users.values()) if (u.email === params[0]) return { id: u.id };
            return null;
          }
          if (q.includes("FROM users WHERE email = ?")) {
            for (const u of users.values()) if (u.email === params[0]) return u;
            return null;
          }
          if (q.includes("FROM sessions s JOIN users u")) {
            const sess = sessions.get(params[0]);
            if (!sess) return null;
            const u = users.get(sess.user_id);
            if (!u) return null;
            return { ...u, session_id: sess.id, session_expires_at: sess.expires_at };
          }
          if (q.includes("FROM oauth_identities WHERE provider = ?")) {
            const uid = oauth.get(`${params[0]}:${params[1]}`);
            return uid ? { user_id: uid } : null;
          }
          return null;
        },
        async all() {
          const q = sql.replace(/\s+/g, " ").trim();
          if (q.includes("FROM user_licenses WHERE user_id = ?")) {
            const rows = [...licenses.values()].filter((r) => r.user_id === params[0]);
            return { results: rows, success: true };
          }
          return { results: [], success: true };
        },
        async run() {
          const q = sql.replace(/\s+/g, " ").trim();
          if (q.startsWith("INSERT INTO users")) {
            if (q.includes("password_hash")) {
              const [id, email, display_name, password_hash, password_salt, created_at, updated_at] = params;
              users.set(id, {
                id,
                email,
                email_verified: 0,
                display_name,
                avatar_url: null,
                password_hash,
                password_salt,
                created_at,
                updated_at
              });
            } else {
              const [id, email, display_name, avatar_url, created_at, updated_at] = params;
              users.set(id, {
                id,
                email,
                email_verified: 1,
                display_name,
                avatar_url,
                password_hash: null,
                password_salt: null,
                created_at,
                updated_at
              });
            }
          } else if (q.startsWith("INSERT INTO sessions")) {
            const [id, user_id, token_hash, expires_at, created_at, last_seen_at, user_agent] = params;
            sessions.set(token_hash, { id, user_id, token_hash, expires_at, created_at, last_seen_at, user_agent });
          } else if (q.startsWith("DELETE FROM sessions WHERE id = ?")) {
            for (const [k, v] of sessions.entries()) {
              if (v.id === params[0]) sessions.delete(k);
            }
          } else if (q.startsWith("INSERT OR REPLACE INTO user_licenses")) {
            const [id, user_id, license_key, license_key_masked, tier, linked_at] = params;
            licenses.set(`${user_id}:${license_key}`, {
              id,
              user_id,
              app_id: "apollo",
              license_key,
              license_key_masked,
              tier,
              linked_at
            });
          } else if (q.startsWith("INSERT OR IGNORE INTO oauth_identities")) {
            const [, user_id, provider, provider_user_id] = params;
            oauth.set(`${provider}:${provider_user_id}`, user_id);
          }
          return { results: [], success: true };
        }
      };
      return stmt;
    }
  };

  const APOLLO_LICENSES = {
    async get(key, type) {
      const val = kvStore.get(key);
      if (val === undefined) return null;
      return type === "json" ? JSON.parse(val) : val;
    }
  };

  return {
    env: {
      AUTH_DB,
      APOLLO_LICENSES,
      AUTH_ORIGIN: "https://auth.likulabs.com",
      DEFAULT_RETURN_URL: "https://www.likulabs.com/",
      COOKIE_DOMAIN: ".likulabs.com",
      AUTH_COOKIE_SECRET: "test-secret-32-bytes-minimum-value-ok",
      ...overrides
    },
    kvStore,
    sessions
  };
}

function extractCookieValue(setCookieHeader, name) {
  const match = new RegExp(`${name}=([^;]+)`).exec(setCookieHeader || "");
  return match ? decodeURIComponent(match[1]) : "";
}

test("AUTH-01: /health and strict CORS credentials allowlist across *.likulabs.com", async () => {
  const { env } = createMockEnv();
  const allowedOrigins = [
    "https://www.likulabs.com",
    "https://apollo.likulabs.com",
    "https://showoff.likulabs.com",
    "https://civicbrief.likulabs.com"
  ];
  for (const origin of allowedOrigins) {
    const res = await worker.fetch(
      new Request("https://auth.likulabs.com/health", { headers: { Origin: origin } }),
      env
    );
    assert.equal(res.status, 200);
    assert.equal(res.headers.get("Access-Control-Allow-Origin"), origin);
    assert.equal(res.headers.get("Access-Control-Allow-Credentials"), "true");
  }

  const bad = await worker.fetch(
    new Request("https://auth.likulabs.com/health", { headers: { Origin: "https://evil.example.com" } }),
    env
  );
  assert.equal(bad.headers.get("Access-Control-Allow-Origin"), null);
});

test("AUTH-02: email signup -> cross-subdomain .likulabs.com cookie -> session persistence -> logout revocation", async () => {
  const { env } = createMockEnv();

  // Signup from www.likulabs.com
  const signupRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/signup", {
      method: "POST",
      headers: {
        Origin: "https://www.likulabs.com",
        "Content-Type": "application/json"
      },
      body: JSON.stringify({
        displayName: "Tay Liku",
        email: "tay@example.com",
        password: "strong-password-123"
      })
    }),
    env
  );
  assert.equal(signupRes.status, 201);
  const setCookie = signupRes.headers.get("Set-Cookie") || "";
  assert.match(setCookie, /likulabs_session=/);
  assert.match(setCookie, /Domain=\.likulabs\.com/);
  assert.match(setCookie, /HttpOnly/);
  assert.match(setCookie, /Secure/);
  assert.match(setCookie, /SameSite=Lax/);
  const token = extractCookieValue(setCookie, "likulabs_session");
  assert.ok(token.length >= 32);

  // Duplicate email rejected with 409
  const dupRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/signup", {
      method: "POST",
      headers: { Origin: "https://www.likulabs.com", "Content-Type": "application/json" },
      body: JSON.stringify({ displayName: "Dup", email: "tay@example.com", password: "strong-password-123" })
    }),
    env
  );
  assert.equal(dupRes.status, 409);

  // Session persists cleanly on showoff.likulabs.com & civicbrief.likulabs.com
  for (const origin of ["https://showoff.likulabs.com", "https://civicbrief.likulabs.com", "https://apollo.likulabs.com"]) {
    const sessRes = await worker.fetch(
      new Request("https://auth.likulabs.com/v1/auth/session", {
        headers: { Origin: origin, Cookie: `likulabs_session=${token}` }
      }),
      env
    );
    assert.equal(sessRes.status, 200);
    const body = await sessRes.json();
    assert.equal(body.authenticated, true);
    assert.equal(body.user.email, "tay@example.com");
    assert.equal(body.user.displayName, "Tay Liku");
  }

  // Wrong password rejected
  const badLogin = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/login", {
      method: "POST",
      headers: { Origin: "https://www.likulabs.com", "Content-Type": "application/json" },
      body: JSON.stringify({ email: "tay@example.com", password: "wrong-password" })
    }),
    env
  );
  assert.equal(badLogin.status, 401);

  // Correct password succeeds
  const okLogin = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/login", {
      method: "POST",
      headers: { Origin: "https://civicbrief.likulabs.com", "Content-Type": "application/json" },
      body: JSON.stringify({ email: "tay@example.com", password: "strong-password-123" })
    }),
    env
  );
  assert.equal(okLogin.status, 200);

  // Logout revokes session
  const logoutRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/logout", {
      method: "POST",
      headers: { Origin: "https://www.likulabs.com", Cookie: `likulabs_session=${token}` }
    }),
    env
  );
  assert.equal(logoutRes.status, 200);
  assert.match(logoutRes.headers.get("Set-Cookie") || "", /Max-Age=0/);

  const afterLogout = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/session", {
      headers: { Origin: "https://www.likulabs.com", Cookie: `likulabs_session=${token}` }
    }),
    env
  );
  assert.equal((await afterLogout.json()).authenticated, false);
});

test("AUTH-03: CSRF origin guard rejects untrusted POST origins and open-redirect guard blocks external return_to", async () => {
  const { env } = createMockEnv({
    GOOGLE_CLIENT_ID: "test-google-id",
    GOOGLE_CLIENT_SECRET: "test-google-secret"
  });

  const csrfBlocked = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/login", {
      method: "POST",
      headers: { Origin: "https://phishing.example.com", "Content-Type": "application/json" },
      body: JSON.stringify({ email: "a@b.com", password: "password123" })
    }),
    env
  );
  assert.equal(csrfBlocked.status, 403);

  assert.equal(sanitizeReturnUrl("https://evil.example.com/steal", env), "https://www.likulabs.com/");
  assert.equal(sanitizeReturnUrl("javascript:alert(1)", env), "https://www.likulabs.com/");
  assert.equal(sanitizeReturnUrl("https://showoff.likulabs.com/#demo", env), "https://showoff.likulabs.com/#demo");

  const startRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/oauth/google/start?return_to=https://showoff.likulabs.com/"),
    env
  );
  assert.equal(startRes.status, 302);
  const loc = startRes.headers.get("Location") || "";
  assert.ok(loc.startsWith("https://accounts.google.com/o/oauth2/v2/auth?"));
  assert.match(loc, /code_challenge_method=S256/);
  assert.match(startRes.headers.get("Set-Cookie") || "", /likulabs_oauth_tx=/);
});

test("AUTH-04: Apollo license key linking validates against APOLLO_LICENSES KV and persists on session", async () => {
  const { env, kvStore } = createMockEnv();
  kvStore.set(
    "lic:APOLLO-PRO-AAAA-BBBB-CCCC",
    JSON.stringify({ license_key: "APOLLO-PRO-AAAA-BBBB-CCCC", plan_tier: "pro", status: "active" })
  );

  const signupRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/signup", {
      method: "POST",
      headers: { Origin: "https://apollo.likulabs.com", "Content-Type": "application/json" },
      body: JSON.stringify({ displayName: "Producer", email: "prod@example.com", password: "password1234" })
    }),
    env
  );
  const token = extractCookieValue(signupRes.headers.get("Set-Cookie"), "likulabs_session");

  const linkRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/link-license", {
      method: "POST",
      headers: {
        Origin: "https://apollo.likulabs.com",
        Cookie: `likulabs_session=${token}`,
        "Content-Type": "application/json"
      },
      body: JSON.stringify({ licenseKey: "APOLLO-PRO-AAAA-BBBB-CCCC" })
    }),
    env
  );
  assert.equal(linkRes.status, 200);
  const linked = await linkRes.json();
  assert.equal(linked.licenses.length, 1);
  assert.equal(linked.licenses[0].tier, "Pro");
  assert.equal(linked.licenses[0].license_key_masked, "APOLLO-PRO-****-****-CCCC");
});
