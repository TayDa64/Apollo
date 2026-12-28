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
          } else if (q.startsWith("UPDATE users SET email_verified = 1")) {
            const [avatar_url, updated_at, id] = params;
            const existing = users.get(id);
            if (existing) {
              existing.email_verified = 1;
              if (!existing.avatar_url && avatar_url) existing.avatar_url = avatar_url;
              existing.updated_at = updated_at;
            }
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

function getSetCookies(headers) {
  if (typeof headers.getSetCookie === "function") return headers.getSetCookie();
  const single = headers.get("Set-Cookie");
  return single ? [single] : [];
}

async function withMockFetch(handler, fn) {
  const originalFetch = globalThis.fetch;
  globalThis.fetch = handler;
  try {
    return await fn();
  } finally {
    globalThis.fetch = originalFetch;
  }
}

test("AUTH-05: /v1/auth/providers handles unconfigured, whitespace-only, single, and dual OAuth credentials", async () => {
  const { env: emptyEnv } = createMockEnv({
    GOOGLE_CLIENT_ID: "   \r\n",
    GOOGLE_CLIENT_SECRET: "secret",
    GITHUB_CLIENT_ID: "id",
    GITHUB_CLIENT_SECRET: "   "
  });
  const res1 = await worker.fetch(new Request("https://auth.likulabs.com/v1/auth/providers"), emptyEnv);
  assert.equal(res1.status, 200);
  assert.deepEqual((await res1.json()).providers, { email: true, google: false, github: false });

  const startDisabled = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/oauth/github/start?return_to=https://www.likulabs.com/"),
    emptyEnv
  );
  assert.equal(startDisabled.status, 503);
  const bodyDisabled = await startDisabled.json();
  assert.equal(bodyDisabled.configured, false);
  assert.equal(JSON.stringify(bodyDisabled).toLowerCase().includes("secret"), false);

  const { env: bothEnv } = createMockEnv({
    GOOGLE_CLIENT_ID: "  g-client-123.apps.googleusercontent.com \r\n",
    GOOGLE_CLIENT_SECRET: " g-secret-456 ",
    GITHUB_CLIENT_ID: " Ov23li_test_gh ",
    GITHUB_CLIENT_SECRET: " gh-secret-789 "
  });
  const res2 = await worker.fetch(new Request("https://auth.likulabs.com/v1/auth/providers"), bothEnv);
  assert.deepEqual((await res2.json()).providers, { email: true, google: true, github: true });
});

test("AUTH-06: GitHub OAuth /start emits PKCE S256, trimmed client_id, and strips stale auth_error from return_to", async () => {
  const { env } = createMockEnv({
    GITHUB_CLIENT_ID: "  Ov23li_github_trimmed  ",
    GITHUB_CLIENT_SECRET: "gh-secret"
  });

  const cleanReturn = sanitizeReturnUrl(
    "https://apollo.likulabs.com/radio.html?track=1&auth_error=cancelled#player",
    env
  );
  assert.equal(cleanReturn, "https://apollo.likulabs.com/radio.html?track=1#player");

  const startRes = await worker.fetch(
    new Request(
      "https://auth.likulabs.com/v1/auth/oauth/github/start?return_to=" +
        encodeURIComponent("https://civicbrief.likulabs.com/?auth_error=cancelled")
    ),
    env
  );
  assert.equal(startRes.status, 302);
  const loc = new URL(startRes.headers.get("Location") || "");
  assert.equal(loc.origin + loc.pathname, "https://github.com/login/oauth/authorize");
  assert.equal(loc.searchParams.get("client_id"), "Ov23li_github_trimmed");
  assert.equal(loc.searchParams.get("redirect_uri"), "https://auth.likulabs.com/v1/auth/oauth/github/callback");
  assert.equal(loc.searchParams.get("scope"), "read:user user:email");
  assert.equal(loc.searchParams.get("code_challenge_method"), "S256");
  assert.ok((loc.searchParams.get("code_challenge") || "").length >= 43);
  assert.ok((loc.searchParams.get("state") || "").length >= 24);
  assert.match(startRes.headers.get("Set-Cookie") || "", /likulabs_oauth_tx=/);
});

test("AUTH-07: Google OAuth start -> callback creates session across *.likulabs.com and rejects unverified email", async () => {
  const { env } = createMockEnv({
    GOOGLE_CLIENT_ID: "g-id-123.apps.googleusercontent.com",
    GOOGLE_CLIENT_SECRET: "g-secret-123"
  });

  const startRes = await worker.fetch(
    new Request(
      "https://auth.likulabs.com/v1/auth/oauth/google/start?return_to=" +
        encodeURIComponent("https://apollo.likulabs.com/radio.html")
    ),
    env
  );
  const loc = new URL(startRes.headers.get("Location") || "");
  const state = loc.searchParams.get("state");
  const txCookie = extractCookieValue(startRes.headers.get("Set-Cookie"), "likulabs_oauth_tx");

  // Unverified Google email must fail closed with auth_error=oauth_email_unverified
  await withMockFetch(
    async (url) => {
      if (String(url) === "https://oauth2.googleapis.com/token") {
        return new Response(JSON.stringify({ access_token: "g-tok-unverified" }), { status: 200 });
      }
      if (String(url) === "https://openidconnect.googleapis.com/v1/userinfo") {
        return new Response(
          JSON.stringify({ sub: "sub-unverified", email: "unverified@example.com", name: "NoVerify" }),
          { status: 200 }
        );
      }
      return new Response("not found", { status: 404 });
    },
    async () => {
      const cbFail = await worker.fetch(
        new Request(`https://auth.likulabs.com/v1/auth/oauth/google/callback?code=c1&state=${state}`, {
          headers: { Cookie: `likulabs_oauth_tx=${txCookie}` }
        }),
        env
      );
      assert.equal(cbFail.status, 302);
      assert.equal(
        cbFail.headers.get("Location"),
        "https://apollo.likulabs.com/radio.html?auth_error=oauth_email_unverified"
      );
      assert.match(cbFail.headers.get("Set-Cookie") || "", /likulabs_oauth_tx=.*Max-Age=0/);
    }
  );

  // Verified Google profile succeeds, sets .likulabs.com session cookie, clears tx cookie
  await withMockFetch(
    async (url, init) => {
      if (String(url) === "https://oauth2.googleapis.com/token") {
        const bodyText = String(init?.body || "");
        assert.match(bodyText, /code_verifier=/);
        return new Response(JSON.stringify({ access_token: "g-tok-ok" }), { status: 200 });
      }
      if (String(url) === "https://openidconnect.googleapis.com/v1/userinfo") {
        return new Response(
          JSON.stringify({
            sub: "google-sub-99",
            email: "Artist@Example.com",
            email_verified: true,
            name: "Apollo Artist",
            picture: "https://lh3.googleusercontent.com/a/avatar"
          }),
          { status: 200 }
        );
      }
      return new Response("not found", { status: 404 });
    },
    async () => {
      const cbOk = await worker.fetch(
        new Request(`https://auth.likulabs.com/v1/auth/oauth/google/callback?code=c2&state=${state}`, {
          headers: { Cookie: `likulabs_oauth_tx=${txCookie}` }
        }),
        env
      );
      assert.equal(cbOk.status, 302);
      assert.equal(cbOk.headers.get("Location"), "https://apollo.likulabs.com/radio.html");
      const cookies = getSetCookies(cbOk.headers);
      const sessCookieHeader = cookies.find((c) => c.startsWith("likulabs_session=")) || "";
      const clearTxHeader = cookies.find((c) => c.startsWith("likulabs_oauth_tx=")) || "";
      assert.match(sessCookieHeader, /Domain=\.likulabs\.com/);
      assert.match(clearTxHeader, /Max-Age=0/);

      const sessionToken = extractCookieValue(sessCookieHeader, "likulabs_session");
      const sessRes = await worker.fetch(
        new Request("https://auth.likulabs.com/v1/auth/session", {
          headers: { Origin: "https://showoff.likulabs.com", Cookie: `likulabs_session=${sessionToken}` }
        }),
        env
      );
      const sessBody = await sessRes.json();
      assert.equal(sessBody.authenticated, true);
      assert.equal(sessBody.user.email, "artist@example.com");
      assert.equal(sessBody.user.displayName, "Apollo Artist");
      assert.equal(sessBody.user.emailVerified, true);
    }
  );
});

test("AUTH-08: GitHub OAuth callback blocks unverified public email takeover and links verified primary email", async () => {
  const { env } = createMockEnv({
    GITHUB_CLIENT_ID: "gh-id-123",
    GITHUB_CLIENT_SECRET: "gh-secret-123"
  });

  // Pre-existing email/password user
  await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/signup", {
      method: "POST",
      headers: { Origin: "https://www.likulabs.com", "Content-Type": "application/json" },
      body: JSON.stringify({ displayName: "Victim User", email: "victim@example.com", password: "strong-password-1" })
    }),
    env
  );

  const startRes = await worker.fetch(
    new Request(
      "https://auth.likulabs.com/v1/auth/oauth/github/start?return_to=" +
        encodeURIComponent("https://showoff.likulabs.com/")
    ),
    env
  );
  const loc = new URL(startRes.headers.get("Location") || "");
  const state = loc.searchParams.get("state");
  const txCookie = extractCookieValue(startRes.headers.get("Set-Cookie"), "likulabs_oauth_tx");

  // Adversarial: attacker sets unverified public GitHub profile email to victim@example.com,
  // and /user/emails returns no verified emails -> MUST BE REJECTED!
  await withMockFetch(
    async (url) => {
      if (String(url) === "https://github.com/login/oauth/access_token") {
        return new Response(JSON.stringify({ access_token: "gh-tok-attacker" }), { status: 200 });
      }
      if (String(url) === "https://api.github.com/user") {
        return new Response(
          JSON.stringify({ id: 666, login: "attacker", email: "victim@example.com" }),
          { status: 200 }
        );
      }
      if (String(url) === "https://api.github.com/user/emails") {
        return new Response(
          JSON.stringify([{ email: "victim@example.com", primary: true, verified: false }]),
          { status: 200 }
        );
      }
      return new Response("not found", { status: 404 });
    },
    async () => {
      const cbBlocked = await worker.fetch(
        new Request(`https://auth.likulabs.com/v1/auth/oauth/github/callback?code=bad&state=${state}`, {
          headers: { Cookie: `likulabs_oauth_tx=${txCookie}` }
        }),
        env
      );
      assert.equal(cbBlocked.status, 302);
      assert.equal(
        cbBlocked.headers.get("Location"),
        "https://showoff.likulabs.com/?auth_error=oauth_email_unverified"
      );
      const cookies = getSetCookies(cbBlocked.headers);
      assert.equal(cookies.some((c) => c.startsWith("likulabs_session=")), false);
    }
  );

  // Legitimate: verified primary email links cleanly to existing account and passes PKCE code_verifier
  await withMockFetch(
    async (url, init) => {
      if (String(url) === "https://github.com/login/oauth/access_token") {
        assert.match(String(init?.body || ""), /code_verifier=/);
        return new Response(JSON.stringify({ access_token: "gh-tok-ok" }), { status: 200 });
      }
      if (String(url) === "https://api.github.com/user") {
        return new Response(
          JSON.stringify({
            id: 4242,
            login: "tayda",
            name: "Victim User",
            avatar_url: "https://avatars.githubusercontent.com/u/4242"
          }),
          { status: 200 }
        );
      }
      if (String(url) === "https://api.github.com/user/emails") {
        return new Response(
          JSON.stringify([
            { email: "unverified@example.com", primary: false, verified: false },
            { email: "victim@example.com", primary: true, verified: true }
          ]),
          { status: 200 }
        );
      }
      return new Response("not found", { status: 404 });
    },
    async () => {
      const cbOk = await worker.fetch(
        new Request(`https://auth.likulabs.com/v1/auth/oauth/github/callback?code=good&state=${state}`, {
          headers: { Cookie: `likulabs_oauth_tx=${txCookie}` }
        }),
        env
      );
      assert.equal(cbOk.status, 302);
      assert.equal(cbOk.headers.get("Location"), "https://showoff.likulabs.com/");
      const cookies = getSetCookies(cbOk.headers);
      const sessHeader = cookies.find((c) => c.startsWith("likulabs_session=")) || "";
      const token = extractCookieValue(sessHeader, "likulabs_session");
      const sessRes = await worker.fetch(
        new Request("https://auth.likulabs.com/v1/auth/session", {
          headers: { Origin: "https://civicbrief.likulabs.com", Cookie: `likulabs_session=${token}` }
        }),
        env
      );
      const body = await sessRes.json();
      assert.equal(body.authenticated, true);
      assert.equal(body.user.email, "victim@example.com");
      assert.equal(body.user.emailVerified, true);
      assert.equal(body.user.avatarUrl, "https://avatars.githubusercontent.com/u/4242");
    }
  );
});

test("AUTH-09: OAuth cancellation and tampered state preserve safe returnTo, set auth_error, and clear tx cookie", async () => {
  const { env } = createMockEnv({
    GOOGLE_CLIENT_ID: "g-id",
    GOOGLE_CLIENT_SECRET: "g-sec"
  });

  const startRes = await worker.fetch(
    new Request(
      "https://auth.likulabs.com/v1/auth/oauth/google/start?return_to=" +
        encodeURIComponent("https://civicbrief.likulabs.com/#map")
    ),
    env
  );
  const txCookie = extractCookieValue(startRes.headers.get("Set-Cookie"), "likulabs_oauth_tx");

  // User clicks Cancel on Google consent screen
  const cancelRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/oauth/google/callback?error=access_denied&state=any", {
      headers: { Cookie: `likulabs_oauth_tx=${txCookie}` }
    }),
    env
  );
  assert.equal(cancelRes.status, 302);
  assert.equal(
    cancelRes.headers.get("Location"),
    "https://civicbrief.likulabs.com/?auth_error=cancelled#map"
  );
  assert.match(cancelRes.headers.get("Set-Cookie") || "", /likulabs_oauth_tx=.*Max-Age=0/);

  // Tampered state rejected
  const badStateRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/oauth/google/callback?code=abc&state=wrong-state", {
      headers: { Cookie: `likulabs_oauth_tx=${txCookie}` }
    }),
    env
  );
  assert.equal(badStateRes.status, 302);
  assert.equal(
    badStateRes.headers.get("Location"),
    "https://civicbrief.likulabs.com/?auth_error=oauth_state_invalid#map"
  );
  assert.match(badStateRes.headers.get("Set-Cookie") || "", /likulabs_oauth_tx=.*Max-Age=0/);

  // Missing tx cookie falls back cleanly to DEFAULT_RETURN_URL
  const missingTxRes = await worker.fetch(
    new Request("https://auth.likulabs.com/v1/auth/oauth/google/callback?code=abc&state=abc"),
    env
  );
  assert.equal(missingTxRes.status, 302);
  assert.equal(
    missingTxRes.headers.get("Location"),
    "https://www.likulabs.com/?auth_error=oauth_state_invalid"
  );
});
