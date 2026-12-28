import {
  constantTimeEqual,
  hashPassword,
  randomToken,
  sha256Base64Url,
  sha256Hex,
  signPayload,
  verifyPassword,
  verifySignedPayload
} from "./crypto.ts";
import type { AuthEnv, LicenseRow, UserRow } from "./types.ts";

const SESSION_COOKIE_NAME = "likulabs_session";
const OAUTH_TX_COOKIE_NAME = "likulabs_oauth_tx";
const SESSION_TTL_SECONDS = 60 * 60 * 24 * 30; // 30 days
const OAUTH_TX_TTL_SECONDS = 60 * 10; // 10 minutes
const MAX_JSON_BODY_BYTES = 16_384;

const DEFAULT_ALLOWED_ORIGINS = [
  "https://www.likulabs.com",
  "https://likulabs.com",
  "https://apollo.likulabs.com",
  "https://showoff.likulabs.com",
  "https://civicbrief.likulabs.com",
  "https://likulabs-hub.pages.dev",
  "https://likulabs-apollo.pages.dev",
  "https://likulabs-showoff.pages.dev",
  "https://likulabs-civicbrief.pages.dev"
];

function getAllowedOrigins(env: AuthEnv): Set<string> {
  const raw = env.ALLOWED_ORIGINS;
  if (!raw || !raw.trim()) return new Set(DEFAULT_ALLOWED_ORIGINS);
  return new Set(
    raw
      .split(",")
      .map((s) => s.trim())
      .filter(Boolean)
  );
}

function getCorsHeaders(request: Request, env: AuthEnv): Record<string, string> {
  const origin = request.headers.get("Origin");
  const allowed = getAllowedOrigins(env);
  const headers: Record<string, string> = {
    Vary: "Origin",
    "Cache-Control": "no-store",
    "X-Content-Type-Options": "nosniff"
  };
  if (origin && allowed.has(origin)) {
    headers["Access-Control-Allow-Origin"] = origin;
    headers["Access-Control-Allow-Credentials"] = "true";
    headers["Access-Control-Allow-Methods"] = "GET, POST, OPTIONS";
    headers["Access-Control-Allow-Headers"] = "Content-Type";
  }
  return headers;
}

function jsonResponse(
  request: Request,
  env: AuthEnv,
  body: Record<string, unknown>,
  status = 200,
  extraHeaders?: Record<string, string>
): Response {
  const headers = new Headers(getCorsHeaders(request, env));
  headers.set("Content-Type", "application/json; charset=utf-8");
  if (extraHeaders) {
    for (const [k, v] of Object.entries(extraHeaders)) {
      headers.append(k, v);
    }
  }
  return new Response(JSON.stringify(body), { status, headers });
}

function parseCookies(request: Request): Record<string, string> {
  const header = request.headers.get("Cookie") || "";
  const out: Record<string, string> = {};
  for (const part of header.split(";")) {
    const idx = part.indexOf("=");
    if (idx < 0) continue;
    const key = part.slice(0, idx).trim();
    const val = part.slice(idx + 1).trim();
    if (key) out[key] = decodeURIComponent(val);
  }
  return out;
}

function buildCookie(
  name: string,
  value: string,
  options: { maxAge: number; domain?: string; sameSite?: "Lax" | "Strict" }
): string {
  const parts = [
    `${name}=${encodeURIComponent(value)}`,
    "Path=/",
    "HttpOnly",
    "Secure",
    `SameSite=${options.sameSite || "Lax"}`,
    `Max-Age=${options.maxAge}`
  ];
  if (options.domain) {
    parts.push(`Domain=${options.domain}`);
  }
  return parts.join("; ");
}

function getCookieDomain(env: AuthEnv): string | undefined {
  const d = (env.COOKIE_DOMAIN || ".likulabs.com").trim();
  return d || undefined;
}

function trimmedSecret(value: string | undefined): string {
  return (value || "").trim();
}

function getProviderAvailability(env: AuthEnv): {
  email: boolean;
  google: boolean;
  github: boolean;
} {
  return {
    email: true,
    google: Boolean(trimmedSecret(env.GOOGLE_CLIENT_ID) && trimmedSecret(env.GOOGLE_CLIENT_SECRET)),
    github: Boolean(trimmedSecret(env.GITHUB_CLIENT_ID) && trimmedSecret(env.GITHUB_CLIENT_SECRET))
  };
}

export function sanitizeReturnUrl(raw: string | null, env: AuthEnv): string {
  const fallback = env.DEFAULT_RETURN_URL || "https://www.likulabs.com/";
  if (!raw) return fallback;
  try {
    const parsed = new URL(raw);
    if (parsed.protocol !== "https:") return fallback;
    const host = parsed.hostname.toLowerCase();
    const allowed =
      host === "likulabs.com" ||
      host.endsWith(".likulabs.com") ||
      getAllowedOrigins(env).has(parsed.origin);
    if (!allowed) return fallback;
    if (parsed.searchParams.has("auth_error")) {
      parsed.searchParams.delete("auth_error");
    }
    return parsed.toString();
  } catch {
    return fallback;
  }
}

function redirectWithOAuthError(
  returnTo: string | null,
  errorCode: "cancelled" | "oauth_state_invalid" | "oauth_email_unverified" | "oauth_failed" | "oauth_unavailable",
  env: AuthEnv
): Response {
  const safeUrl = new URL(sanitizeReturnUrl(returnTo, env));
  safeUrl.searchParams.set("auth_error", errorCode);
  const headers = new Headers();
  headers.set("Location", safeUrl.toString());
  headers.set("Cache-Control", "no-store");
  headers.append(
    "Set-Cookie",
    buildCookie(OAUTH_TX_COOKIE_NAME, "", { maxAge: 0, sameSite: "Lax" })
  );
  return new Response(null, { status: 302, headers });
}

function isValidEmail(email: string): boolean {
  return /^[^\s@]+@[^\s@]+\.[^\s@]{2,}$/.test(email) && email.length <= 254;
}

function maskLicenseKey(key: string): string {
  const trimmed = key.trim().toUpperCase();
  const parts = trimmed.split("-");
  if (parts.length >= 4) {
    return `${parts[0]}-${parts[1]}-****-****-${parts[parts.length - 1]}`;
  }
  if (trimmed.length <= 8) return "****";
  return `${trimmed.slice(0, 6)}****${trimmed.slice(-4)}`;
}

async function readJsonBody(request: Request): Promise<Record<string, unknown> | null> {
  const lenHeader = Number(request.headers.get("Content-Length") || "0");
  if (lenHeader > MAX_JSON_BODY_BYTES) return null;
  const text = await request.text();
  if (text.length > MAX_JSON_BODY_BYTES) return null;
  try {
    const parsed = JSON.parse(text || "{}");
    return parsed && typeof parsed === "object" && !Array.isArray(parsed)
      ? (parsed as Record<string, unknown>)
      : null;
  } catch {
    return null;
  }
}

function verifyCsrfOrigin(request: Request, env: AuthEnv): boolean {
  const origin = request.headers.get("Origin");
  if (!origin) return true; // Non-browser clients / same-origin CLI tests
  return getAllowedOrigins(env).has(origin);
}

async function createSession(
  env: AuthEnv,
  userId: string,
  userAgent: string
): Promise<{ token: string; cookieHeader: string }> {
  const token = randomToken(32);
  const tokenHash = await sha256Hex(token);
  const now = new Date();
  const expires = new Date(now.getTime() + SESSION_TTL_SECONDS * 1000);
  const id = crypto.randomUUID();

  await env.AUTH_DB.prepare(
    "INSERT INTO sessions (id, user_id, token_hash, expires_at, created_at, last_seen_at, user_agent) VALUES (?, ?, ?, ?, ?, ?, ?)"
  )
    .bind(
      id,
      userId,
      tokenHash,
      expires.toISOString(),
      now.toISOString(),
      now.toISOString(),
      userAgent.slice(0, 200)
    )
    .run();

  const cookieHeader = buildCookie(SESSION_COOKIE_NAME, token, {
    maxAge: SESSION_TTL_SECONDS,
    domain: getCookieDomain(env),
    sameSite: "Lax"
  });
  return { token, cookieHeader };
}

async function resolveSessionUser(
  request: Request,
  env: AuthEnv
): Promise<{ user: UserRow; sessionId: string } | null> {
  const cookies = parseCookies(request);
  const token = cookies[SESSION_COOKIE_NAME];
  if (!token) return null;

  const tokenHash = await sha256Hex(token);
  const row = await env.AUTH_DB.prepare(
    `SELECT s.id AS session_id, s.expires_at AS session_expires_at,
            u.id, u.email, u.email_verified, u.display_name, u.avatar_url,
            u.password_hash, u.password_salt, u.created_at, u.updated_at
       FROM sessions s
       JOIN users u ON u.id = s.user_id
      WHERE s.token_hash = ?
      LIMIT 1`
  )
    .bind(tokenHash)
    .first<UserRow & { session_id: string; session_expires_at: string }>();

  if (!row) return null;
  if (Date.parse(row.session_expires_at) <= Date.now()) {
    await env.AUTH_DB.prepare("DELETE FROM sessions WHERE id = ?").bind(row.session_id).run();
    return null;
  }

  return { user: row, sessionId: row.session_id };
}

async function fetchUserLicenses(env: AuthEnv, userId: string): Promise<LicenseRow[]> {
  const res = await env.AUTH_DB.prepare(
    "SELECT id, app_id, license_key_masked, tier, linked_at FROM user_licenses WHERE user_id = ? ORDER BY linked_at DESC"
  )
    .bind(userId)
    .all<LicenseRow>();
  return res.results || [];
}

function publicUser(user: UserRow): Record<string, unknown> {
  return {
    id: user.id,
    email: user.email,
    emailVerified: Boolean(user.email_verified),
    displayName: user.display_name,
    avatarUrl: user.avatar_url,
    createdAt: user.created_at
  };
}

interface OAuthTxPayload {
  [key: string]: unknown;
  provider: "google" | "github";
  state: string;
  verifier: string;
  returnTo: string;
  exp: number;
}

async function handleOAuthStart(
  request: Request,
  env: AuthEnv,
  provider: "google" | "github"
): Promise<Response> {
  const availability = getProviderAvailability(env);
  if (!availability[provider]) {
    return jsonResponse(
      request,
      env,
      {
        error: `${provider === "google" ? "Google" : "GitHub"} sign-in isn't available right now. Please sign in with email.`,
        provider,
        configured: false
      },
      503
    );
  }
  const secret = env.AUTH_COOKIE_SECRET;
  if (!secret) {
    return jsonResponse(request, env, { error: "Auth signing secret is not configured." }, 503);
  }

  const url = new URL(request.url);
  const returnTo = sanitizeReturnUrl(url.searchParams.get("return_to"), env);
  const state = randomToken(24);
  const verifier = randomToken(32);
  const challenge = await sha256Base64Url(verifier);
  const authOrigin = env.AUTH_ORIGIN || url.origin;
  const redirectUri = `${authOrigin}/v1/auth/oauth/${provider}/callback`;

  const txToken = await signPayload(
    {
      provider,
      state,
      verifier,
      returnTo,
      exp: Date.now() + OAUTH_TX_TTL_SECONDS * 1000
    },
    secret
  );

  let authorizeUrl: URL;
  if (provider === "google") {
    authorizeUrl = new URL("https://accounts.google.com/o/oauth2/v2/auth");
    authorizeUrl.searchParams.set("client_id", trimmedSecret(env.GOOGLE_CLIENT_ID));
    authorizeUrl.searchParams.set("redirect_uri", redirectUri);
    authorizeUrl.searchParams.set("response_type", "code");
    authorizeUrl.searchParams.set("scope", "openid email profile");
    authorizeUrl.searchParams.set("state", state);
    authorizeUrl.searchParams.set("code_challenge", challenge);
    authorizeUrl.searchParams.set("code_challenge_method", "S256");
    authorizeUrl.searchParams.set("prompt", "select_account");
  } else {
    authorizeUrl = new URL("https://github.com/login/oauth/authorize");
    authorizeUrl.searchParams.set("client_id", trimmedSecret(env.GITHUB_CLIENT_ID));
    authorizeUrl.searchParams.set("redirect_uri", redirectUri);
    authorizeUrl.searchParams.set("scope", "read:user user:email");
    authorizeUrl.searchParams.set("state", state);
    authorizeUrl.searchParams.set("code_challenge", challenge);
    authorizeUrl.searchParams.set("code_challenge_method", "S256");
  }

  const headers = new Headers();
  headers.set("Location", authorizeUrl.toString());
  headers.set("Cache-Control", "no-store");
  headers.set(
    "Set-Cookie",
    buildCookie(OAUTH_TX_COOKIE_NAME, txToken, {
      maxAge: OAUTH_TX_TTL_SECONDS,
      sameSite: "Lax"
    })
  );
  return new Response(null, { status: 302, headers });
}

type OAuthProfileResult =
  | {
      ok: true;
      profile: {
        providerUserId: string;
        email: string;
        displayName: string;
        avatarUrl: string | null;
      };
    }
  | {
      ok: false;
      errorCode: "oauth_email_unverified" | "oauth_failed";
    };

async function exchangeOAuthProfile(
  provider: "google" | "github",
  code: string,
  verifier: string,
  redirectUri: string,
  env: AuthEnv
): Promise<OAuthProfileResult> {
  if (provider === "google") {
    const tokenResp = await fetch("https://oauth2.googleapis.com/token", {
      method: "POST",
      headers: { "Content-Type": "application/x-www-form-urlencoded" },
      body: new URLSearchParams({
        code,
        client_id: trimmedSecret(env.GOOGLE_CLIENT_ID),
        client_secret: trimmedSecret(env.GOOGLE_CLIENT_SECRET),
        redirect_uri: redirectUri,
        grant_type: "authorization_code",
        code_verifier: verifier
      })
    });
    if (!tokenResp.ok) return { ok: false, errorCode: "oauth_failed" };
    const tokenJson = (await tokenResp.json()) as { access_token?: string };
    if (!tokenJson.access_token) return { ok: false, errorCode: "oauth_failed" };

    const infoResp = await fetch("https://openidconnect.googleapis.com/v1/userinfo", {
      headers: { Authorization: `Bearer ${tokenJson.access_token}` }
    });
    if (!infoResp.ok) return { ok: false, errorCode: "oauth_failed" };
    const info = (await infoResp.json()) as {
      sub?: string;
      email?: string;
      email_verified?: boolean;
      name?: string;
      picture?: string;
    };
    if (!info.sub) return { ok: false, errorCode: "oauth_failed" };
    if (!info.email || info.email_verified !== true) {
      return { ok: false, errorCode: "oauth_email_unverified" };
    }
    const email = info.email.trim().toLowerCase();
    if (!isValidEmail(email)) return { ok: false, errorCode: "oauth_email_unverified" };
    return {
      ok: true,
      profile: {
        providerUserId: String(info.sub),
        email,
        displayName: (info.name || email.split("@")[0]).trim().slice(0, 60),
        avatarUrl: info.picture || null
      }
    };
  }

  // GitHub OAuth (with PKCE S256 + strict verified email requirement)
  const tokenResp = await fetch("https://github.com/login/oauth/access_token", {
    method: "POST",
    headers: {
      Accept: "application/json",
      "Content-Type": "application/x-www-form-urlencoded"
    },
    body: new URLSearchParams({
      code,
      client_id: trimmedSecret(env.GITHUB_CLIENT_ID),
      client_secret: trimmedSecret(env.GITHUB_CLIENT_SECRET),
      redirect_uri: redirectUri,
      code_verifier: verifier
    })
  });
  if (!tokenResp.ok) return { ok: false, errorCode: "oauth_failed" };
  const tokenJson = (await tokenResp.json()) as { access_token?: string };
  if (!tokenJson.access_token) return { ok: false, errorCode: "oauth_failed" };

  const ghHeaders = {
    Authorization: `Bearer ${tokenJson.access_token}`,
    Accept: "application/vnd.github+json",
    "User-Agent": "LikuLabs-Auth/1.0"
  };
  const [userResp, emailsResp] = await Promise.all([
    fetch("https://api.github.com/user", { headers: ghHeaders }),
    fetch("https://api.github.com/user/emails", { headers: ghHeaders })
  ]);
  if (!userResp.ok) return { ok: false, errorCode: "oauth_failed" };
  const ghUser = (await userResp.json()) as {
    id?: number;
    login?: string;
    name?: string;
    email?: string;
    avatar_url?: string;
  };
  if (!ghUser.id) return { ok: false, errorCode: "oauth_failed" };

  // Security: NEVER trust unverified public ghUser.email; require verified entry from /user/emails
  let verifiedEmail = "";
  if (emailsResp.ok) {
    const emails = (await emailsResp.json()) as Array<{
      email?: string;
      primary?: boolean;
      verified?: boolean;
    }>;
    if (Array.isArray(emails)) {
      const primaryVerified =
        emails.find((e) => e && e.primary === true && e.verified === true && typeof e.email === "string") ||
        emails.find((e) => e && e.verified === true && typeof e.email === "string");
      if (primaryVerified && primaryVerified.email) {
        verifiedEmail = primaryVerified.email.trim().toLowerCase();
      }
    }
  }
  if (!verifiedEmail || !isValidEmail(verifiedEmail)) {
    return { ok: false, errorCode: "oauth_email_unverified" };
  }
  return {
    ok: true,
    profile: {
      providerUserId: String(ghUser.id),
      email: verifiedEmail,
      displayName: (ghUser.name || ghUser.login || verifiedEmail.split("@")[0]).trim().slice(0, 60),
      avatarUrl: ghUser.avatar_url || null
    }
  };
}

async function handleOAuthCallback(
  request: Request,
  env: AuthEnv,
  provider: "google" | "github"
): Promise<Response> {
  const secret = env.AUTH_COOKIE_SECRET;
  const availability = getProviderAvailability(env);
  if (!secret || !availability[provider]) {
    return redirectWithOAuthError(null, "oauth_unavailable", env);
  }

  const url = new URL(request.url);
  const cookies = parseCookies(request);
  const rawTx = cookies[OAUTH_TX_COOKIE_NAME];
  const tx = rawTx ? await verifySignedPayload<OAuthTxPayload>(rawTx, secret) : null;
  const safeReturnTo = tx && tx.provider === provider ? tx.returnTo : null;

  const oauthError = url.searchParams.get("error");
  if (oauthError) {
    const code = oauthError === "access_denied" ? "cancelled" : "oauth_failed";
    return redirectWithOAuthError(safeReturnTo, code, env);
  }

  const code = url.searchParams.get("code");
  const state = url.searchParams.get("state");
  if (!code || !state || !tx || tx.provider !== provider || tx.exp <= Date.now()) {
    return redirectWithOAuthError(safeReturnTo, "oauth_state_invalid", env);
  }
  const stateOk = await constantTimeEqual(state, tx.state);
  if (!stateOk) {
    return redirectWithOAuthError(tx.returnTo, "oauth_state_invalid", env);
  }

  const authOrigin = env.AUTH_ORIGIN || url.origin;
  const redirectUri = `${authOrigin}/v1/auth/oauth/${provider}/callback`;
  const profileResult = await exchangeOAuthProfile(provider, code, tx.verifier, redirectUri, env);
  if (!profileResult.ok) {
    return redirectWithOAuthError(tx.returnTo, profileResult.errorCode, env);
  }
  const profile = profileResult.profile;

  const now = new Date().toISOString();
  const existingIdentity = await env.AUTH_DB.prepare(
    "SELECT user_id FROM oauth_identities WHERE provider = ? AND provider_user_id = ? LIMIT 1"
  )
    .bind(provider, profile.providerUserId)
    .first<{ user_id: string }>();

  let userId = existingIdentity?.user_id || "";
  if (!userId) {
    const existingByEmail = await env.AUTH_DB.prepare(
      "SELECT id FROM users WHERE email = ? LIMIT 1"
    )
      .bind(profile.email)
      .first<{ id: string }>();
    if (existingByEmail) {
      userId = existingByEmail.id;
      await env.AUTH_DB.prepare(
        "UPDATE users SET email_verified = 1, avatar_url = COALESCE(avatar_url, ?), updated_at = ? WHERE id = ?"
      )
        .bind(profile.avatarUrl, now, userId)
        .run();
    } else {
      userId = crypto.randomUUID();
      await env.AUTH_DB.prepare(
        "INSERT INTO users (id, email, email_verified, display_name, avatar_url, created_at, updated_at) VALUES (?, ?, 1, ?, ?, ?, ?)"
      )
        .bind(userId, profile.email, profile.displayName, profile.avatarUrl, now, now)
        .run();
    }
    await env.AUTH_DB.prepare(
      "INSERT OR IGNORE INTO oauth_identities (id, user_id, provider, provider_user_id, provider_email, created_at) VALUES (?, ?, ?, ?, ?, ?)"
    )
      .bind(crypto.randomUUID(), userId, provider, profile.providerUserId, profile.email, now)
      .run();
  }

  const session = await createSession(env, userId, request.headers.get("User-Agent") || "");
  const headers = new Headers();
  headers.set("Location", sanitizeReturnUrl(tx.returnTo, env));
  headers.set("Cache-Control", "no-store");
  headers.append("Set-Cookie", session.cookieHeader);
  headers.append(
    "Set-Cookie",
    buildCookie(OAUTH_TX_COOKIE_NAME, "", { maxAge: 0, sameSite: "Lax" })
  );
  return new Response(null, { status: 302, headers });
}

export async function handleRequest(request: Request, env: AuthEnv): Promise<Response> {
  const url = new URL(request.url);
  const path = url.pathname;
  const method = request.method.toUpperCase();

  if (method === "OPTIONS") {
    return new Response(null, { status: 204, headers: getCorsHeaders(request, env) });
  }

  if (method === "GET" && path === "/health") {
    return jsonResponse(request, env, {
      ok: true,
      service: "likulabs-auth-api",
      version: "1.0.0",
      providers: getProviderAvailability(env)
    });
  }

  if (method === "GET" && path === "/v1/auth/providers") {
    return jsonResponse(request, env, {
      providers: getProviderAvailability(env)
    });
  }

  if (method === "GET" && path === "/v1/auth/session") {
    const resolved = await resolveSessionUser(request, env);
    const providers = getProviderAvailability(env);
    if (!resolved) {
      return jsonResponse(request, env, {
        authenticated: false,
        user: null,
        licenses: [],
        providers
      });
    }
    const licenses = await fetchUserLicenses(env, resolved.user.id);
    return jsonResponse(request, env, {
      authenticated: true,
      user: publicUser(resolved.user),
      licenses,
      providers
    });
  }

  if (method === "POST" && !verifyCsrfOrigin(request, env)) {
    return jsonResponse(request, env, { error: "Origin not permitted." }, 403);
  }

  if (method === "POST" && path === "/v1/auth/signup") {
    const body = await readJsonBody(request);
    if (!body) {
      return jsonResponse(request, env, { error: "Invalid JSON request body." }, 400);
    }
    const email = String(body.email || "").trim().toLowerCase();
    const password = String(body.password || "");
    const displayName = String(body.displayName || "").trim();

    if (!isValidEmail(email)) {
      return jsonResponse(request, env, { error: "Please enter a valid email address." }, 400);
    }
    if (password.length < 8 || password.length > 128) {
      return jsonResponse(request, env, { error: "Password must be 8–128 characters." }, 400);
    }
    if (displayName.length < 2 || displayName.length > 60) {
      return jsonResponse(request, env, { error: "Display name must be 2–60 characters." }, 400);
    }

    const existing = await env.AUTH_DB.prepare("SELECT id FROM users WHERE email = ? LIMIT 1")
      .bind(email)
      .first<{ id: string }>();
    if (existing) {
      return jsonResponse(
        request,
        env,
        { error: "An account with this email already exists. Please sign in." },
        409
      );
    }

    const { hash, salt } = await hashPassword(password);
    const userId = crypto.randomUUID();
    const now = new Date().toISOString();

    await env.AUTH_DB.prepare(
      "INSERT INTO users (id, email, email_verified, display_name, password_hash, password_salt, created_at, updated_at) VALUES (?, ?, 0, ?, ?, ?, ?, ?)"
    )
      .bind(userId, email, displayName, hash, salt, now, now)
      .run();

    const session = await createSession(env, userId, request.headers.get("User-Agent") || "");
    const userRow: UserRow = {
      id: userId,
      email,
      email_verified: 0,
      display_name: displayName,
      avatar_url: null,
      password_hash: null,
      password_salt: null,
      created_at: now,
      updated_at: now
    };

    return jsonResponse(
      request,
      env,
      {
        authenticated: true,
        user: publicUser(userRow),
        licenses: [],
        providers: getProviderAvailability(env)
      },
      201,
      { "Set-Cookie": session.cookieHeader }
    );
  }

  if (method === "POST" && path === "/v1/auth/login") {
    const body = await readJsonBody(request);
    if (!body) {
      return jsonResponse(request, env, { error: "Invalid JSON request body." }, 400);
    }
    const email = String(body.email || "").trim().toLowerCase();
    const password = String(body.password || "");
    if (!isValidEmail(email) || !password) {
      return jsonResponse(request, env, { error: "Invalid email or password." }, 401);
    }

    const user = await env.AUTH_DB.prepare(
      "SELECT id, email, email_verified, display_name, avatar_url, password_hash, password_salt, created_at, updated_at FROM users WHERE email = ? LIMIT 1"
    )
      .bind(email)
      .first<UserRow>();

    if (!user || !user.password_hash || !user.password_salt) {
      return jsonResponse(request, env, { error: "Invalid email or password." }, 401);
    }

    const valid = await verifyPassword(password, user.password_hash, user.password_salt);
    if (!valid) {
      return jsonResponse(request, env, { error: "Invalid email or password." }, 401);
    }

    const session = await createSession(env, user.id, request.headers.get("User-Agent") || "");
    const licenses = await fetchUserLicenses(env, user.id);

    return jsonResponse(
      request,
      env,
      {
        authenticated: true,
        user: publicUser(user),
        licenses,
        providers: getProviderAvailability(env)
      },
      200,
      { "Set-Cookie": session.cookieHeader }
    );
  }

  if (method === "POST" && path === "/v1/auth/logout") {
    const resolved = await resolveSessionUser(request, env);
    if (resolved) {
      await env.AUTH_DB.prepare("DELETE FROM sessions WHERE id = ?")
        .bind(resolved.sessionId)
        .run();
    }
    const clearCookie = buildCookie(SESSION_COOKIE_NAME, "", {
      maxAge: 0,
      domain: getCookieDomain(env),
      sameSite: "Lax"
    });
    return jsonResponse(request, env, { ok: true, authenticated: false }, 200, {
      "Set-Cookie": clearCookie
    });
  }

  if (method === "POST" && path === "/v1/auth/link-license") {
    const resolved = await resolveSessionUser(request, env);
    if (!resolved) {
      return jsonResponse(request, env, { error: "Sign in required to link a license." }, 401);
    }
    const body = await readJsonBody(request);
    const licenseKey = String(body?.licenseKey || "").trim().toUpperCase();
    if (!/^APOLLO-(?:PRO|FND)-[A-Z0-9-]+$/.test(licenseKey)) {
      return jsonResponse(
        request,
        env,
        { error: "Enter a valid Apollo license key (APOLLO-PRO-... or APOLLO-FND-...)." },
        400
      );
    }
    if (!env.APOLLO_LICENSES) {
      return jsonResponse(request, env, { error: "License store unavailable." }, 503);
    }

    const recordRaw = await env.APOLLO_LICENSES.get(`lic:${licenseKey}`, "json");
    const record =
      recordRaw && typeof recordRaw === "object"
        ? (recordRaw as { plan_tier?: string; tier?: string; status?: string })
        : null;
    if (!record || record.status === "revoked" || record.status === "canceled") {
      return jsonResponse(
        request,
        env,
        { error: "License key not found or inactive. Verify your key and try again." },
        404
      );
    }

    const plan = String(record.plan_tier || record.tier || "pro").toLowerCase();
    const tier = plan === "founder" ? "Founder" : "Pro";
    const masked = maskLicenseKey(licenseKey);
    const now = new Date().toISOString();

    await env.AUTH_DB.prepare(
      "INSERT OR REPLACE INTO user_licenses (id, user_id, app_id, license_key, license_key_masked, tier, linked_at) VALUES (?, ?, 'apollo', ?, ?, ?, ?)"
    )
      .bind(crypto.randomUUID(), resolved.user.id, licenseKey, masked, tier, now)
      .run();

    const licenses = await fetchUserLicenses(env, resolved.user.id);
    return jsonResponse(request, env, { ok: true, licenses });
  }

  const oauthStartMatch = /^\/v1\/auth\/oauth\/(google|github)\/start$/.exec(path);
  if (method === "GET" && oauthStartMatch) {
    return handleOAuthStart(request, env, oauthStartMatch[1] as "google" | "github");
  }

  const oauthCbMatch = /^\/v1\/auth\/oauth\/(google|github)\/callback$/.exec(path);
  if (method === "GET" && oauthCbMatch) {
    return handleOAuthCallback(request, env, oauthCbMatch[1] as "google" | "github");
  }

  return jsonResponse(request, env, { error: "Not found" }, 404);
}

export default {
  async fetch(request: Request, env: AuthEnv): Promise<Response> {
    try {
      return await handleRequest(request, env);
    } catch (err) {
      console.error(
        JSON.stringify({
          level: "error",
          event: "auth_worker_unhandled",
          message: err instanceof Error ? err.message : String(err)
        })
      );
      return jsonResponse(request, env, { error: "Internal authentication error." }, 500);
    }
  }
};
