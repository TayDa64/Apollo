/**
 * LikuLabs CivicBrief API — Dedicated D1 Civic Data, AI Advisor & User Workspace Worker
 * Domain: https://civic-api.likulabs.com
 * Auth: Verifies shared `.likulabs.com` HttpOnly session cookie via AUTH_SERVICE binding.
 */
import { draftCommentWithOptionalGemini, runAdvisorQuery } from "./advisor.ts";
import { getSyncStatus, upsertBundleToD1, type SyncBundle } from "./sync/adapters.ts";

export interface AuthUser {
  id: string;
  email: string;
  displayName: string;
}

export interface AuthSessionResponse {
  authenticated: boolean;
  user: AuthUser | null;
}

export interface CivicSyncParams {
  triggerSource: "cron" | "manual";
  scope: "meetings" | "sco" | "all";
  cities?: string[];
  fiscalYears?: number[];
  cron?: string;
}

export interface Env {
  CIVIC_DB: D1Database;
  AUTH_SERVICE: Fetcher;
  CIVIC_SYNC_WORKFLOW?: Workflow<CivicSyncParams>;
  SYNC_ADMIN_TOKEN?: string;
  GEMINI_API_KEY?: string;
  GOOGLE_MAPS_API_KEY?: string;
  GOOGLE_MAPS_MAP_ID?: string;
}

async function constantTimeSecretEquals(provided: string, expected: string): Promise<boolean> {
  if (!provided || !expected) return false;
  const enc = new TextEncoder();
  const [aBuf, bBuf] = await Promise.all([
    crypto.subtle.digest("SHA-256", enc.encode(provided)),
    crypto.subtle.digest("SHA-256", enc.encode(expected)),
  ]);
  const a = new Uint8Array(aBuf);
  const b = new Uint8Array(bBuf);
  let diff = 0;
  for (let i = 0; i < a.length; i += 1) {
    diff |= a[i] ^ b[i];
  }
  return diff === 0;
}

const PLACEHOLDER_MAPS_KEYS = new Set([
  "MY_GOOGLE_MAPS_API_KEY",
  "YOUR_GOOGLE_MAPS_API_KEY",
  "YOUR_API_KEY",
  "changeme",
]);

const VALID_GOOGLE_MAPS_KEY_RE = /^AIza[0-9A-Za-z_-]{30,60}$/;

const EXACT_ALLOWED_ORIGINS = new Set([
  "https://civicbrief.likulabs.com",
  "https://www.likulabs.com",
  "https://likulabs.com",
  "https://apollo.likulabs.com",
  "https://showoff.likulabs.com",
]);

const SUBDOMAIN_LIKULABS_RE = /^https:\/\/[a-z0-9-]+\.likulabs\.com$/i;
const PAGES_PREVIEW_RE = /^https:\/\/[a-z0-9-]+\.likulabs-civicbrief\.pages\.dev$/i;
const LOCALHOST_RE = /^http:\/\/(localhost|127\.0\.0\.1)(:\d+)?$/i;

function isOriginAllowed(origin: string): boolean {
  if (!origin) return false;
  return (
    EXACT_ALLOWED_ORIGINS.has(origin) ||
    SUBDOMAIN_LIKULABS_RE.test(origin) ||
    PAGES_PREVIEW_RE.test(origin) ||
    LOCALHOST_RE.test(origin)
  );
}

function corsHeaders(request: Request): Record<string, string> {
  const origin = request.headers.get("Origin") || "";
  const headers: Record<string, string> = {
    "Access-Control-Allow-Methods": "GET, POST, PUT, DELETE, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type",
    "Access-Control-Allow-Credentials": "true",
    Vary: "Origin",
  };
  if (isOriginAllowed(origin)) {
    headers["Access-Control-Allow-Origin"] = origin;
  }
  return headers;
}

function json(data: unknown, request: Request, status = 200): Response {
  return new Response(JSON.stringify(data), {
    status,
    headers: {
      "Content-Type": "application/json; charset=utf-8",
      "Cache-Control": "no-store",
      ...corsHeaders(request),
    },
  });
}

// Canonical jurisdiction alias map (single canonical row per jurisdiction in D1)
const JURISDICTION_ALIAS_MAP: Record<string, string> = {
  us: "us_nation",
  us_nation: "us_nation",
  "united-states": "us_nation",
  ca_state: "ca_state",
  "ca-state": "ca_state",
  california: "ca_state",
  ca: "ca_state",
  ba_region: "ba_region",
  "bay-area": "ba_region",
  sc_county: "ca-county-06085",
  "santa-clara-county": "ca-county-06085",
  sf_county: "ca-county-06075",
  "san-francisco-county": "ca-county-06075",
  alameda_county: "ca-county-06001",
  sac_county: "ca-county-06067",
  "ca-county-06037": "la_county",
  "los-angeles-county": "la_county",
  la_county: "la_county",
  mv: "mountain-view",
  mountainview: "mountain-view",
  pa: "palo-alto",
  paloalto: "palo-alto",
  sj: "san-jose",
  sanjose: "san-jose",
  santaclara: "santa-clara",
  losaltos: "los-altos",
  morganhill: "morgan-hill",
  losgatos: "los-gatos",
  losaltoshills: "los-altos-hills",
  montesereno: "monte-sereno",
  dalycity: "daly-city",
  sanmateo: "san-mateo",
  redwoodcity: "redwood-city",
  southsanfrancisco: "south-san-francisco",
  sanbruno: "san-bruno",
  eastpaloalto: "east-palo-alto",
  fostercity: "foster-city",
  halfmoonbay: "half-moon-bay",
  menlopark: "menlo-park",
  portolavalley: "portola-valley",
  sancarlos: "san-carlos",
  sanfrancisco: "san-francisco",
  "mt-shasta": "mount-shasta",
  mtshasta: "mount-shasta",
  mountshasta: "mount-shasta",
  "tule-lake": "tulelake",
  "clear-lake": "clearlake",
  "lake-port": "lakeport",
  "city-of-angels": "angels-camp",
  angels: "angels-camp",
};

export function resolveJurisdictionId(rawId: string): string {
  const clean = (rawId || "").trim().toLowerCase();
  if (!clean) return "";
  return JURISDICTION_ALIAS_MAP[clean] ?? clean;
}

async function resolveJurisdictionFromDb(db: D1Database, rawId: string): Promise<Record<string, unknown> | null> {
  const canonical = resolveJurisdictionId(rawId);
  if (!canonical) return null;
  const direct = await db
    .prepare("SELECT * FROM jurisdictions WHERE id = ?")
    .bind(canonical)
    .first<Record<string, unknown>>();
  if (direct) return direct;

  // Fallback: check aliases_json on canonical rows
  const rawLower = rawId.trim().toLowerCase();
  const candidates = await db
    .prepare("SELECT * FROM jurisdictions WHERE aliases_json LIKE ? LIMIT 5")
    .bind(`%${rawLower}%`)
    .all<Record<string, unknown>>();
  for (const row of candidates.results || []) {
    try {
      const aliases = JSON.parse(String(row.aliases_json || "[]")) as unknown[];
      if (aliases.some((a) => String(a).toLowerCase() === rawLower)) {
        return row;
      }
    } catch {
      // ignore malformed JSON
    }
  }
  return null;
}

async function resolveSession(request: Request, env: Env): Promise<AuthSessionResponse> {
  const cookie = request.headers.get("Cookie");
  if (!cookie || !cookie.includes("likulabs_session=")) {
    return { authenticated: false, user: null };
  }
  try {
    const res = await env.AUTH_SERVICE.fetch("https://auth.likulabs.com/v1/auth/session", {
      method: "GET",
      headers: {
        Cookie: cookie,
        Origin: "https://civicbrief.likulabs.com",
      },
    });
    if (!res.ok) return { authenticated: false, user: null };
    const data = (await res.json()) as AuthSessionResponse;
    return data && data.authenticated && data.user
      ? { authenticated: true, user: data.user }
      : { authenticated: false, user: null };
  } catch {
    return { authenticated: false, user: null };
  }
}

/* ---------- Civic Time / Deadline Helpers ---------- */

function parseCommentDeadline(raw: string | null | undefined): Date | null {
  if (!raw || typeof raw !== "string") return null;
  const trimmed = raw.trim();
  if (!trimmed) return null;
  try {
    const match = trimmed.match(/^(\d{4})-(\d{2})-(\d{2})(?:[T\s]+(\d{1,2}):(\d{2})(?::(\d{2}))?)?/);
    if (!match) return null;
    const [, y, m, d, rawH = "16", rawMin = "30", rawSec = "00"] = match;
    const isoString = `${y}-${m.padStart(2, "0")}-${d.padStart(2, "0")}T${rawH.padStart(2, "0")}:${rawMin.padStart(2, "0")}:${(rawSec || "00").padStart(2, "0")}`;
    const utcDate = new Date(`${isoString}Z`);
    if (Number.isNaN(utcDate.getTime())) return null;
    const formatter = new Intl.DateTimeFormat("en-US", {
      timeZone: "America/Los_Angeles",
      year: "numeric",
      month: "2-digit",
      day: "2-digit",
      hour: "2-digit",
      minute: "2-digit",
      second: "2-digit",
      hour12: false,
    });
    const p: Record<string, string> = {};
    for (const part of formatter.formatToParts(utcDate)) {
      p[part.type] = part.value;
    }
    const localHour = p.hour === "24" ? "00" : p.hour;
    const localAsUtc = new Date(`${p.year}-${p.month}-${p.day}T${localHour}:${p.minute}:${p.second}Z`);
    const offsetMs = utcDate.getTime() - localAsUtc.getTime();
    const exact = new Date(utcDate.getTime() + offsetMs);
    return Number.isNaN(exact.getTime()) ? null : exact;
  } catch {
    return null;
  }
}

function hoursUntil(raw: string | null | undefined, now: Date = new Date()): number | null {
  const d = parseCommentDeadline(raw);
  if (!d) return null;
  const h = (d.getTime() - now.getTime()) / (1000 * 60 * 60);
  return Number.isNaN(h) ? null : Math.round(h * 10) / 10;
}

function deadlineUrgency(raw: string | null | undefined, now: Date = new Date()): "none" | "past" | "soon" | "open" {
  const h = hoursUntil(raw, now);
  if (h === null) return "none";
  if (h < 0) return "past";
  if (h <= 48) return "soon";
  return "open";
}

function formatDeadlineLabel(raw: string | null | undefined, now: Date = new Date()): string {
  const date = parseCommentDeadline(raw);
  if (!date) return "No posted comment deadline";
  if (deadlineUrgency(raw, now) === "past") return "Deadline passed";
  try {
    const formatted = new Intl.DateTimeFormat("en-US", {
      timeZone: "America/Los_Angeles",
      weekday: "short",
      month: "short",
      day: "numeric",
      hour: "numeric",
      minute: "2-digit",
      hour12: true,
    })
      .format(date)
      .replace(/^([A-Za-z]+),/, "$1");
    return `Comment by ${formatted} PT`;
  } catch {
    return "No posted comment deadline";
  }
}

function sourceEventIdLookupKeys(eventId: string, jurisdictionId?: string | null): string[] {
  const raw = eventId.trim();
  if (!raw) return [];
  const keys = new Set<string>([raw]);
  const stripped = raw.replace(/^(?:legistar_|iqm2_)/, "");
  if (stripped !== raw) keys.add(stripped);
  if (/^\d+$/.test(stripped)) {
    if (jurisdictionId) {
      keys.add(`${jurisdictionId}_${stripped}`);
      if (jurisdictionId === "mountain-view") keys.add(`mv_${stripped}`);
    }
    if (raw.startsWith("legistar_") && !raw.slice("legistar_".length).includes("_")) {
      keys.add(`mv_${stripped}`);
      keys.add(`mountain-view_${stripped}`);
    }
  }
  return [...keys];
}

function fiscalYearLabel(fy: number): string {
  return `FY ${fy - 1}-${String(fy).slice(-2)}`;
}

async function readLedgerRows(db: D1Database, rawId: string, rollup = false) {
  const jur = await resolveJurisdictionFromDb(db, rawId);
  const canonical = jur ? String(jur.id) : resolveJurisdictionId(rawId);
  if (!canonical) return [];

  let targetIds = [canonical];
  if (rollup) {
    const allJurs = await db
      .prepare("SELECT id, parent_id FROM jurisdictions")
      .all<{ id: string; parent_id: string | null }>();
    const rows = allJurs.results || [];
    const childrenOf = (pid: string): string[] => {
      const children = rows.filter((r) => r.parent_id === pid);
      return children.flatMap((c) => [c.id, ...childrenOf(c.id)]);
    };
    targetIds = [...new Set([canonical, ...childrenOf(canonical)])];
  }

  const placeholders = targetIds.map(() => "?").join(",");
  const ledgerRes = await db
    .prepare(
      `SELECT ml.id, e.name AS entity_name, e.type AS entity_type, j.name AS jurisdiction_name,
              e.jurisdiction_id, ml.fiscal_year, ml.fiscal_year_label, ml.type, ml.category,
              ml.fund_type, ml.fund_scope, ml.positions, ml.amount, ml.amount_usd, ml.unit,
              ml.basis, ml.line_item, ml.source_url, ml.retrieved_at, ml.source_id, ml.notes,
              ml.sums_with_group, ml.source_page, ml.description
       FROM metrics_ledger ml
       JOIN entities e ON ml.entity_id = e.id
       JOIN jurisdictions j ON e.jurisdiction_id = j.id
       WHERE e.jurisdiction_id IN (${placeholders})
       ORDER BY ml.fiscal_year DESC, COALESCE(ml.amount_usd, ml.amount) DESC`
    )
    .bind(...targetIds)
    .all<Record<string, unknown>>();

  return (ledgerRes.results || []).map((row) => {
    const amountUsd =
      typeof row.amount_usd === "number"
        ? row.amount_usd
        : typeof row.amount === "number" && Number.isFinite(row.amount)
          ? Math.round(row.amount * 1_000_000)
          : null;
    return {
      ...row,
      fiscal_year_label: row.fiscal_year_label || fiscalYearLabel(Number(row.fiscal_year || 2026)),
      line_item: row.line_item || row.category,
      amount_usd: amountUsd,
      unit: amountUsd === null ? null : "usd",
    };
  });
}

const OFFICIAL_MEASURE_SOURCES = [
  {
    jurisdiction_id: "mountain-view",
    source: "city_clerk",
    label: "City of Mountain View elections / City Clerk",
    url: "https://www.mountainview.gov/our-city/departments/city-clerk",
  },
  {
    jurisdiction_id: "sunnyvale",
    source: "city_clerk",
    label: "City of Sunnyvale City Clerk",
    url: "https://www.sunnyvale.ca.gov/our-city/city-clerk",
  },
  {
    jurisdiction_id: "ca-county-06085",
    source: "registrar",
    label: "Santa Clara County Registrar of Voters",
    url: "https://vote.santaclaracounty.gov/list-local-measures-4",
  },
  {
    jurisdiction_id: "ca_state",
    source: "sos",
    label: "California Secretary of State — Qualified Statewide Ballot Measures",
    url: "https://www.sos.ca.gov/elections/ballot-measures/qualified-ballot-measures",
  },
  {
    jurisdiction_id: "ca_state",
    source: "sos_vig",
    label: "California Official Voter Information Guide",
    url: "https://voterguide.sos.ca.gov/",
  },
];

async function readMeasuresWithDetails(db: D1Database, jurisdictionId: string) {
  const jurIds = jurisdictionId === "ca_state" ? ["ca_state"] : [jurisdictionId, "ca_state"];
  const placeholders = jurIds.map(() => "?").join(",");
  const measuresRes = await db
    .prepare(
      `SELECT * FROM civic_measures WHERE jurisdiction_id IN (${placeholders}) ORDER BY election_date IS NULL, election_date ASC`
    )
    .bind(...jurIds)
    .all<Record<string, unknown>>();
  const measures = measuresRes.results || [];
  if (measures.length === 0) return [];

  const ids = measures.map((m) => String(m.id));
  const idPlaceholders = ids.map(() => "?").join(",");
  const [secRes, resRes] = await Promise.all([
    db
      .prepare(
        `SELECT measure_id, section, heading, body, attribution, source_url FROM civic_measure_sections WHERE measure_id IN (${idPlaceholders})`
      )
      .bind(...ids)
      .all<Record<string, unknown>>(),
    db
      .prepare(
        `SELECT measure_id, jurisdiction_id, area_id, area_name, yes_votes, no_votes, yes_percent, no_percent,
                reporting, reporting_time, as_of, status, source, source_url, certified_source_url, fetched_at
         FROM measure_results WHERE measure_id IN (${idPlaceholders}) ORDER BY measure_id, area_id`
      )
      .bind(...ids)
      .all<Record<string, unknown>>(),
  ]);

  const secMap = new Map<string, Record<string, unknown>[]>();
  for (const s of secRes.results || []) {
    const mid = String(s.measure_id);
    const list = secMap.get(mid) || [];
    list.push(s);
    secMap.set(mid, list);
  }
  const resMap = new Map<string, Record<string, unknown>[]>();
  for (const r of resRes.results || []) {
    const mid = String(r.measure_id);
    const list = resMap.get(mid) || [];
    list.push(r);
    resMap.set(mid, list);
  }

  return measures.map((m) => ({
    ...m,
    sections: secMap.get(String(m.id)) || [],
    results: resMap.get(String(m.id)) || [],
  }));
}

export default {
  async fetch(request: Request, env: Env): Promise<Response> {
    if (request.method === "OPTIONS") {
      return new Response(null, { status: 204, headers: corsHeaders(request) });
    }

    const url = new URL(request.url);
    const path = url.pathname;

    try {
      /* Public runtime feature/map config (browser-safe Maps JS key restricted to *.likulabs.com) */
      if (path === "/v1/config" && (request.method === "GET" || request.method === "HEAD")) {
        const rawKey = String(env.GOOGLE_MAPS_API_KEY || "").trim();
        const isEmptyOrPlaceholder = !rawKey || PLACEHOLDER_MAPS_KEYS.has(rawKey);
        const isIncompatibleExpressKey = !isEmptyOrPlaceholder && /^AQ\./i.test(rawKey);
        const isValidMapsKey =
          !isEmptyOrPlaceholder && !isIncompatibleExpressKey && VALID_GOOGLE_MAPS_KEY_RE.test(rawKey);
        const googleMapsApiKey = isValidMapsKey ? rawKey : "";
        const googleMapsMapId = String(env.GOOGLE_MAPS_MAP_ID || "").trim();
        const googleMapsKeyStatus = isEmptyOrPlaceholder
          ? "unconfigured"
          : isIncompatibleExpressKey
            ? "incompatible_express_key"
            : isValidMapsKey
              ? "configured"
              : "invalid_key_format";
        return new Response(
          request.method === "HEAD"
            ? null
            : JSON.stringify({
                googleMapsApiKey,
                googleMapsMapId,
                googleMapsEnabled: googleMapsApiKey.length > 0,
                googleMapsKeyStatus,
                aiEnabled: Boolean(env.GEMINI_API_KEY && env.GEMINI_API_KEY.trim()),
              }),
          {
            status: 200,
            headers: {
              "Content-Type": "application/json; charset=utf-8",
              "Cache-Control": "public, max-age=300",
              ...corsHeaders(request),
            },
          }
        );
      }

      /* Health check */
      if (path === "/health" && (request.method === "GET" || request.method === "HEAD")) {
        const [totalRow, citiesRow, countiesRow] = await Promise.all([
          env.CIVIC_DB.prepare("SELECT COUNT(*) AS count FROM jurisdictions").first<{ count: number }>(),
          env.CIVIC_DB.prepare("SELECT COUNT(*) AS count FROM jurisdictions WHERE tier = 'Municipal'").first<{
            count: number;
          }>(),
          env.CIVIC_DB.prepare(
            "SELECT COUNT(*) AS count FROM jurisdictions WHERE tier = 'County' AND coverage_status = 'live'"
          ).first<{ count: number }>(),
        ]);
        return json(
          {
            ok: true,
            service: "likulabs-civicbrief-api",
            database: "likulabs-civicbrief-db",
            jurisdictions: totalRow?.count ?? 0,
            cities: citiesRow?.count ?? 0,
            counties: countiesRow?.count ?? 0,
          },
          request
        );
      }

      /* Public read-only Cloudflare Workflow auto-sync telemetry & freshness */
      if (path === "/v1/sync/status" && request.method === "GET") {
        const statusPayload = await getSyncStatus(env.CIVIC_DB);
        return json(statusPayload, request);
      }

      /* Protected on-demand Cloudflare Workflow trigger */
      if (path === "/v1/admin/sync/trigger" && request.method === "POST") {
        const expectedToken = (env.SYNC_ADMIN_TOKEN || "").trim();
        if (!expectedToken) {
          return json({ error: "Sync trigger token is not configured." }, request, 503);
        }
        const authHeader = request.headers.get("Authorization") || "";
        const bearer = authHeader.startsWith("Bearer ") ? authHeader.slice(7).trim() : "";
        const valid = await constantTimeSecretEquals(bearer, expectedToken);
        if (!valid) {
          return json({ error: "Unauthorized." }, request, 401);
        }
        if (!env.CIVIC_SYNC_WORKFLOW) {
          return json({ error: "Workflow binding CIVIC_SYNC_WORKFLOW is unavailable." }, request, 503);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const rawScope = String(body.scope || "meetings").trim().toLowerCase();
        const scope: CivicSyncParams["scope"] =
          rawScope === "sco" || rawScope === "all" ? rawScope : "meetings";
        const cities = Array.isArray(body.cities)
          ? body.cities.map((c) => resolveJurisdictionId(String(c))).filter(Boolean).slice(0, 80)
          : undefined;
        const fiscalYears = Array.isArray(body.fiscalYears)
          ? body.fiscalYears.map((y) => Number(y)).filter((y) => Number.isInteger(y)).slice(0, 6)
          : undefined;

        const instanceId = `manual-${scope}-${Date.now().toString(36)}-${crypto.randomUUID().slice(0, 6)}`;
        const instance = await env.CIVIC_SYNC_WORKFLOW.create({
          id: instanceId,
          params: {
            triggerSource: "manual",
            scope,
            ...(cities && cities.length > 0 ? { cities } : {}),
            ...(fiscalYears && fiscalYears.length > 0 ? { fiscalYears } : {}),
          },
        });
        const status = await instance.status();
        return json({ ok: true, instanceId: instance.id, scope, status }, request, 202);
      }

      const syncRunMatch = path.match(/^\/v1\/admin\/sync\/runs\/([a-z0-9_-]+)$/i);
      if (syncRunMatch && request.method === "GET") {
        const expectedToken = (env.SYNC_ADMIN_TOKEN || "").trim();
        if (!expectedToken) {
          return json({ error: "Sync trigger token is not configured." }, request, 503);
        }
        const authHeader = request.headers.get("Authorization") || "";
        const bearer = authHeader.startsWith("Bearer ") ? authHeader.slice(7).trim() : "";
        const valid = await constantTimeSecretEquals(bearer, expectedToken);
        if (!valid) {
          return json({ error: "Unauthorized." }, request, 401);
        }
        if (!env.CIVIC_SYNC_WORKFLOW) {
          return json({ error: "Workflow binding CIVIC_SYNC_WORKFLOW is unavailable." }, request, 503);
        }
        const instance = await env.CIVIC_SYNC_WORKFLOW.get(syncRunMatch[1]);
        const status = await instance.status();
        return json({ ok: true, instanceId: syncRunMatch[1], status }, request);
      }

      /* Protected direct-to-D1 push ingest for non-CF-edge runners (e.g., GitHub Actions Legistar/CivicClerk) */
      if (path === "/v1/admin/sync/ingest" && request.method === "POST") {
        const expectedToken = (env.SYNC_ADMIN_TOKEN || "").trim();
        if (!expectedToken) {
          return json({ error: "Sync ingest token is not configured." }, request, 503);
        }
        const authHeader = request.headers.get("Authorization") || "";
        const bearer = authHeader.startsWith("Bearer ") ? authHeader.slice(7).trim() : "";
        const valid = await constantTimeSecretEquals(bearer, expectedToken);
        if (!valid) {
          return json({ error: "Unauthorized." }, request, 401);
        }
        const body = (await request.json().catch(() => null)) as Partial<SyncBundle> & {
          triggerSource?: string;
          feedsAttempted?: number;
          feedsSucceeded?: number;
        } | null;
        if (!body || (!Array.isArray(body.events) && !Array.isArray(body.items) && !Array.isArray(body.votes))) {
          return json({ error: "Payload must include events, items, or votes arrays." }, request, 400);
        }
        const bundle: SyncBundle = {
          events: Array.isArray(body.events) ? body.events.slice(0, 500) : [],
          items: Array.isArray(body.items) ? body.items.slice(0, 2000) : [],
          votes: Array.isArray(body.votes) ? body.votes.slice(0, 2000) : [],
        };
        const counts = await upsertBundleToD1(env.CIVIC_DB, bundle);
        const runId = `push-${Date.now().toString(36)}-${crypto.randomUUID().slice(0, 6)}`;
        const attempted = Number(body.feedsAttempted) || Math.max(1, new Set(bundle.events.map((e) => e.jurisdictionId)).size);
        const succeeded = Number(body.feedsSucceeded) || attempted;
        await env.CIVIC_DB.prepare(
          `INSERT INTO civic_sync_runs
            (id, trigger_source, scope, status, started_at, finished_at,
             feeds_attempted, feeds_succeeded, events_upserted, agenda_items_upserted, votes_upserted, sco_rows_upserted, summary_json)
           VALUES (?, ?, 'meetings', 'completed', strftime('%Y-%m-%dT%H:%M:%SZ','now'), strftime('%Y-%m-%dT%H:%M:%SZ','now'), ?, ?, ?, ?, ?, 0, ?)`
        )
          .bind(
            runId,
            String(body.triggerSource || "push-ingest").slice(0, 40),
            attempted,
            succeeded,
            counts.events,
            counts.items,
            counts.votes,
            JSON.stringify({ runId, ...counts })
          )
          .run();
        return json({ ok: true, runId, ...counts }, request);
      }

      /* Hierarchical jurisdictions list (canonical rows only) */
      if (path === "/v1/jurisdictions" && request.method === "GET") {
        const stateFilter = (url.searchParams.get("state") || "").trim().toUpperCase();
        const tierFilter = (url.searchParams.get("tier") || "").trim();
        const coverageFilter = (url.searchParams.get("coverage") || "").trim().toLowerCase();

        const whereClauses: string[] = [];
        const binds: string[] = [];
        if (stateFilter) {
          whereClauses.push("(state_code = ? OR tier = 'National')");
          binds.push(stateFilter);
        }
        if (tierFilter) {
          whereClauses.push("tier = ?");
          binds.push(tierFilter);
        }
        if (coverageFilter) {
          whereClauses.push("coverage_status = ?");
          binds.push(coverageFilter);
        }

        const whereSql = whereClauses.length ? `WHERE ${whereClauses.join(" AND ")}` : "";
        const sql = `SELECT id, name, tier, state_code, parent_id, coverage_status, clerk_url, budget_url,
                            comment_deadline, rent_program, county_id, fips, center_lat, center_lng,
                            bounds_json, aliases_json, crm_provider_json, licensing_json, rent_json,
                            safety_net_json, budget_note, sources_json
                     FROM jurisdictions ${whereSql}
                     ORDER BY CASE tier WHEN 'National' THEN 0 WHEN 'State' THEN 1 WHEN 'Regional' THEN 2 WHEN 'County' THEN 3 ELSE 4 END, name ASC`;
        const rows = await env.CIVIC_DB.prepare(sql).bind(...binds).all();
        const reqStats = await env.CIVIC_DB.prepare(
          "SELECT state_code, city_name, zip, COUNT(*) AS requests FROM coverage_requests GROUP BY state_code, city_name, zip ORDER BY requests DESC, created_at DESC LIMIT 20"
        ).all();
        return json({ jurisdictions: rows.results, coverageQueue: reqStats.results }, request);
      }

      /* Detailed civic brief for a jurisdiction (alias-normalized) */
      const briefMatch = path.match(/^\/v1\/jurisdictions\/([^/]+)\/brief$/i);
      if (briefMatch && request.method === "GET") {
        const jur = await resolveJurisdictionFromDb(env.CIVIC_DB, decodeURIComponent(briefMatch[1]));
        if (!jur) {
          return json({ error: "Jurisdiction not found." }, request, 404);
        }
        const jid = String(jur.id);

        const breadcrumb: Array<{ id: string; name: string; tier: string }> = [];
        let cursor: Record<string, unknown> | null = jur;
        let guard = 0;
        while (cursor && guard < 8) {
          breadcrumb.unshift({
            id: String(cursor.id),
            name: String(cursor.name),
            tier: String(cursor.tier),
          });
          if (!cursor.parent_id) break;
          cursor = await env.CIVIC_DB.prepare("SELECT id, name, tier, parent_id FROM jurisdictions WHERE id = ?")
            .bind(String(cursor.parent_id))
            .first<Record<string, unknown>>();
          guard += 1;
        }

        const [metrics, proposals, events, filings, zips, measures, votes, stateCash] = await Promise.all([
          readLedgerRows(env.CIVIC_DB, jid, false),
          env.CIVIC_DB.prepare(
            `SELECT id, jurisdiction_id, title, description, cost_impact, type, category, status, citizen_sentiment, equity_score, agent_analysis
             FROM policy_proposals WHERE jurisdiction_id = ? ORDER BY status ASC, title ASC LIMIT 30`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            `SELECT id, jurisdiction_id, body_name, title, starts_at, location, agenda_url, comment_deadline, source, source_event_id, packet_url
             FROM civic_events WHERE jurisdiction_id = ? ORDER BY starts_at DESC LIMIT 20`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            `SELECT id, jurisdiction_id, filing_type, title, agency, official_url, how_to_submit, fee_hint, contact, source, source_note
             FROM civic_filings WHERE jurisdiction_id = ? ORDER BY filing_type ASC`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            "SELECT zip, city_label, service_tags_json FROM zip_jurisdictions WHERE jurisdiction_id = ? ORDER BY zip ASC"
          )
            .bind(jid)
            .all(),
          readMeasuresWithDetails(env.CIVIC_DB, jid),
          env.CIVIC_DB.prepare(
            "SELECT id, jurisdiction_id, source, source_event_id, matter_id, person_name, office_title, vote_value, event_date, matter_title, source_url FROM official_votes WHERE jurisdiction_id = ? ORDER BY event_date DESC, person_name ASC LIMIT 40"
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare("SELECT * FROM state_cash_snapshots WHERE state_code = 'CA' LIMIT 1").first(),
        ]);

        return json(
          {
            jurisdiction: jur,
            breadcrumb,
            metrics: metrics.slice(0, 40),
            proposals: proposals.results,
            events: events.results,
            filings: filings.results,
            zips: zips.results,
            measures,
            votes: votes.results,
            stateCash: stateCash ?? null,
          },
          request
        );
      }

      /* Strict 5-digit ZIP resolution (zero silent guessing) */
      const zipMatch = path.match(/^\/v1\/zip\/([^/]+)$/);
      if (zipMatch && request.method === "GET") {
        const rawZip = decodeURIComponent(zipMatch[1]).trim();
        if (!/^\d{5}$/.test(rawZip)) {
          return json(
            {
              resolved: false,
              zip: rawZip,
              reason: "invalid_format",
              message: "Enter a five-digit US ZIP code (ZIP+4 is not silently truncated).",
            },
            request,
            400
          );
        }
        const row = await env.CIVIC_DB.prepare(
          `SELECT z.zip, z.jurisdiction_id, z.city_label, z.county_name, z.state_code, z.service_tags_json,
                  j.name AS jurisdiction_name, j.tier, j.coverage_status, j.rent_program, j.clerk_url
           FROM zip_jurisdictions z
           JOIN jurisdictions j ON j.id = z.jurisdiction_id
           WHERE z.zip = ?`
        )
          .bind(rawZip)
          .first<Record<string, unknown>>();
        if (!row) {
          return json(
            {
              resolved: false,
              zip: rawZip,
              reason: "not_yet_covered",
              message:
                `ZIP ${rawZip} is not yet in CivicBrief's live database. CivicBrief never guesses nearby cities — you can request national rollout coverage below.`,
            },
            request
          );
        }
        let serviceTags: string[] = [];
        try {
          serviceTags = JSON.parse(String(row.service_tags_json || "[]"));
        } catch {
          serviceTags = [];
        }
        return json(
          {
            resolved: true,
            zip: row.zip,
            jurisdictionId: row.jurisdiction_id,
            jurisdictionName: row.jurisdiction_name,
            cityLabel: row.city_label,
            countyName: row.county_name,
            stateCode: row.state_code,
            coverageStatus: row.coverage_status,
            rentProgram: row.rent_program,
            clerkUrl: row.clerk_url,
            serviceTags,
          },
          request
        );
      }

      /* Census Geocode Proxy */
      if (path === "/v1/geocode" && request.method === "GET") {
        const address = (url.searchParams.get("address") || "").trim();
        if (!address || address.length > 180) {
          return json({ error: "Enter a street address (1-180 characters)." }, request, 400);
        }
        const params = new URLSearchParams({
          address,
          benchmark: "Public_AR_Current",
          format: "json",
        });
        try {
          const upstream = await fetch(
            `https://geocoding.geo.census.gov/geocoder/locations/onelineaddress?${params.toString()}`,
            {
              signal: AbortSignal.timeout(8000),
              headers: { Accept: "application/json" },
            }
          );
          if (!upstream.ok) {
            return json({ error: "Census geocoder did not answer." }, request, 502);
          }
          const payload = (await upstream.json()) as {
            result?: {
              addressMatches?: Array<{
                matchedAddress?: unknown;
                coordinates?: { x?: unknown; y?: unknown };
              }>;
            };
          };
          const first = payload?.result?.addressMatches?.[0];
          const lat = first?.coordinates?.y;
          const lng = first?.coordinates?.x;
          const matchedAddress = first?.matchedAddress;
          if (
            typeof lat !== "number" ||
            typeof lng !== "number" ||
            !Number.isFinite(lat) ||
            !Number.isFinite(lng) ||
            typeof matchedAddress !== "string" ||
            !matchedAddress.trim()
          ) {
            return json({ error: "No Census match for that address." }, request, 404);
          }
          return json({ lat, lng, matchedAddress: matchedAddress.trim() }, request);
        } catch {
          return json({ error: "Census geocoder did not answer." }, request, 502);
        }
      }

      /* Events by eventId: brief, comment-draft, promote-proposal */
      const eventBriefMatch = path.match(/^\/v1\/events\/by-id\/([^/]+)\/brief$/i);
      if (eventBriefMatch && request.method === "GET") {
        const eventId = decodeURIComponent(eventBriefMatch[1]);
        const event = await env.CIVIC_DB.prepare("SELECT * FROM civic_events WHERE id = ?")
          .bind(eventId)
          .first<Record<string, unknown>>();
        if (!event) {
          return json({ error: "Event not found." }, request, 404);
        }
        const itemsRes = await env.CIVIC_DB.prepare(
          "SELECT * FROM civic_agenda_items WHERE event_id = ? ORDER BY id ASC"
        )
          .bind(eventId)
          .all<Record<string, unknown>>();
        const items = itemsRes.results || [];
        const voteKeys = sourceEventIdLookupKeys(
          String(event.source_event_id || event.id),
          String(event.jurisdiction_id || "")
        );
        const votes =
          voteKeys.length === 0
            ? []
            : (
                await env.CIVIC_DB.prepare(
                  `SELECT * FROM official_votes WHERE source_event_id IN (${voteKeys.map(() => "?").join(",")}) ORDER BY person_name ASC`
                )
                  .bind(...voteKeys)
                  .all()
              ).results || [];
        const relatedMeasures =
          (
            await env.CIVIC_DB.prepare(
              "SELECT * FROM civic_measures WHERE jurisdiction_id = ? ORDER BY election_date IS NULL, election_date ASC"
            )
              .bind(String(event.jurisdiction_id))
              .all()
          ).results || [];

        const cleanStr = (v: unknown) => (typeof v === "string" ? v.replace(/[\r\n]+/g, " ").trim() : "");
        const body = cleanStr(event.body_name) || cleanStr(event.title) || "Body not loaded";
        const title = cleanStr(event.title);
        const heading = title && title !== body ? `${body}: ${title}` : body;
        const lines = [
          heading,
          `Starts: ${cleanStr(event.starts_at) || "Start time is not loaded."}`,
          `Comment deadline: ${cleanStr(event.comment_deadline) || "No comment deadline is loaded."}`,
          `Agenda: ${cleanStr(event.agenda_url) || "No agenda URL is loaded."}`,
          `Packet: ${cleanStr(event.packet_url) || "No packet URL is loaded."}`,
        ];
        if (items.length === 0) {
          lines.push("Agenda items are not loaded for this meeting.");
        } else {
          lines.push(
            "Agenda items:",
            ...items.flatMap((it) => {
              const t = cleanStr(it.title);
              if (!t) return [];
              const s = cleanStr(it.summary_md);
              return [s ? `- ${t}\n  ${s}` : `- ${t}`];
            })
          );
        }
        const sources = [];
        if (cleanStr(event.agenda_url)) {
          sources.push({ id: "agenda", title: "Agenda", url: cleanStr(event.agenda_url), publisher: body, section: "Agenda" });
        }
        if (cleanStr(event.packet_url)) {
          sources.push({ id: "packet", title: "Packet", url: cleanStr(event.packet_url), publisher: body, section: "Packet" });
        }
        const commentHints =
          items.length > 0
            ? items.slice(0, 5).map((it) => `What are the community and fiscal implications of "${cleanStr(it.title)}"?`)
            : [
                "How does this agenda impact neighborhood services and municipal funding?",
                "What community equity protections and public oversight are being considered?",
                "What are the key fiscal and environmental trade-offs before council action?",
              ];
        const reqLang = (url.searchParams.get("language") || "en").trim().toLowerCase();
        const dl = event.comment_deadline ? String(event.comment_deadline) : null;

        return json(
          {
            eventId: event.id,
            event,
            items,
            agendaItems: items,
            commentHints,
            brief: lines.join("\n"),
            briefSource: "record",
            translated: false,
            briefLanguage: reqLang,
            language: reqLang,
            sources,
            commentDeadline: dl,
            deadlineLabel: formatDeadlineLabel(dl),
            deadlineUrgency: deadlineUrgency(dl),
            hoursUntil: hoursUntil(dl),
            votes,
            relatedMeasures,
          },
          request
        );
      }

      const commentDraftMatch = path.match(/^\/v1\/events\/by-id\/([^/]+)\/comment-draft$/i);
      if (commentDraftMatch && request.method === "POST") {
        const eventId = decodeURIComponent(commentDraftMatch[1]);
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const stance = String(body.stance || "neutral public comment").trim().slice(0, 400);
        const focusItemId = typeof body.focusItemId === "string" ? body.focusItemId : undefined;

        const event = await env.CIVIC_DB.prepare("SELECT * FROM civic_events WHERE id = ?")
          .bind(eventId)
          .first<Record<string, unknown>>();
        if (!event) {
          return json({ error: "Event not found." }, request, 404);
        }
        const itemsRes = await env.CIVIC_DB.prepare(
          "SELECT * FROM civic_agenda_items WHERE event_id = ? ORDER BY id ASC"
        )
          .bind(eventId)
          .all<{ id: string; matter_id?: string | null; title?: string | null; summary_md?: string | null }>();
        const items = itemsRes.results || [];
        const targetItem = focusItemId
          ? items.find((it) => it.id === focusItemId || it.matter_id === focusItemId)
          : items[0];

        const drafted = await draftCommentWithOptionalGemini(
          {
            eventTitle: String(event.title || "Meeting"),
            bodyName: String(event.body_name || "City Council"),
            startsAt: String(event.starts_at || ""),
            itemTitle: targetItem?.title ? String(targetItem.title) : undefined,
            stance,
            agendaItems: items,
          },
          env.GEMINI_API_KEY
        );

        const sources = [];
        if (event.agenda_url) {
          sources.push({ id: "agenda", title: "Official Agenda", url: String(event.agenda_url) });
        }
        if (event.packet_url) {
          sources.push({ id: "packet", title: "Official Packet", url: String(event.packet_url) });
        }

        return json(
          {
            draft: drafted.draft,
            source: drafted.source,
            modelUsed: drafted.modelUsed,
            eventId: event.id,
            sources,
          },
          request
        );
      }

      const promoteMatch = path.match(/^\/v1\/events\/by-id\/([^/]+)\/promote-proposal$/i);
      if (promoteMatch && request.method === "POST") {
        const eventId = decodeURIComponent(promoteMatch[1]);
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const targetItemId =
          typeof body.itemId === "string"
            ? body.itemId
            : typeof body.focusItemId === "string"
              ? body.focusItemId
              : undefined;

        const event = await env.CIVIC_DB.prepare("SELECT * FROM civic_events WHERE id = ?")
          .bind(eventId)
          .first<Record<string, unknown>>();
        if (!event) {
          return json({ error: "Event not found." }, request, 404);
        }
        const itemsRes = await env.CIVIC_DB.prepare(
          "SELECT * FROM civic_agenda_items WHERE event_id = ? ORDER BY id ASC"
        )
          .bind(eventId)
          .all<Record<string, unknown>>();
        const items = itemsRes.results || [];
        const targetItem = targetItemId
          ? items.find((it) => it.id === targetItemId || it.matter_id === targetItemId)
          : items[0];

        const itemKey = targetItem ? String(targetItem.matter_id || targetItem.id) : "event";
        const proposalId = `prop_legistar_${String(event.source_event_id || event.id)}_${itemKey}`;
        const title = targetItem?.title
          ? `${String(targetItem.title).trim().replace(/[\r\n]+/g, " ").slice(0, 90)} (${String(event.body_name || "Hearing")})`
          : String(event.title || "Civic Council Policy Initiative");
        const description = targetItem?.summary_md
          ? String(targetItem.summary_md)
          : `Policy initiative promoted from ${String(event.title)} (${String(event.body_name || "Council")}), scheduled for ${String(event.starts_at)}. Grounded in official municipal agenda records.`;
        const costImpact =
          typeof targetItem?.fiscal_hint_usd === "number" && Number.isFinite(targetItem.fiscal_hint_usd)
            ? targetItem.fiscal_hint_usd
            : 0;
        const category = targetItem?.item_type ? String(targetItem.item_type) : "Infrastructure";

        await env.CIVIC_DB.prepare(
          `INSERT OR IGNORE INTO policy_proposals
           (id, jurisdiction_id, title, description, cost_impact, type, category, status, citizen_sentiment, equity_score, agent_analysis)
           VALUES (?, ?, ?, ?, ?, 'Expenditure', ?, 'Pending', 0.5, 0.5, 'Awaiting Multi-Agent Board evaluation.')`
        )
          .bind(proposalId, String(event.jurisdiction_id || "mountain-view"), title, description, costImpact, category)
          .run();

        const proposal = await env.CIVIC_DB.prepare("SELECT * FROM policy_proposals WHERE id = ?")
          .bind(proposalId)
          .first<Record<string, unknown>>();

        return json({ id: proposalId, status: proposal?.status ?? "Pending", proposal }, request);
      }

      /* Events for a jurisdiction */
      const eventsMatch = path.match(/^\/v1\/events\/([^/]+)$/i);
      if (eventsMatch && request.method === "GET") {
        const jid = resolveJurisdictionId(decodeURIComponent(eventsMatch[1]));
        const res = await env.CIVIC_DB.prepare(
          "SELECT * FROM civic_events WHERE jurisdiction_id = ? ORDER BY starts_at ASC"
        )
          .bind(jid)
          .all<Record<string, unknown>>();
        const events = (res.results || []).map((r) => {
          const dl = r.comment_deadline ? String(r.comment_deadline) : null;
          return {
            ...r,
            deadline_urgency: deadlineUrgency(dl),
            hours_until: hoursUntil(dl),
            deadline_label: formatDeadlineLabel(dl),
          };
        });
        return json({ jurisdictionId: jid, events }, request);
      }

      /* Ballot measures for a jurisdiction */
      const measuresMatch = path.match(/^\/v1\/measures\/([^/]+)$/i);
      if (measuresMatch && request.method === "GET") {
        const jid = resolveJurisdictionId(decodeURIComponent(measuresMatch[1]));
        const measures = await readMeasuresWithDetails(env.CIVIC_DB, jid);
        const sources = OFFICIAL_MEASURE_SOURCES.filter(
          (s) => s.jurisdiction_id === jid || s.jurisdiction_id === "ca_state"
        );
        return json(
          {
            jurisdictionId: jid,
            measures,
            sources,
            disclaimer: "CivicBrief does not tell you how to vote. Read the official pamphlet.",
          },
          request
        );
      }

      /* Official Legistar/CivicClerk Roll-Call Votes */
      if (path === "/v1/votes" && request.method === "GET") {
        const rawJur = url.searchParams.get("jurisdictionId");
        const matterId = url.searchParams.get("matterId");
        const eventId = url.searchParams.get("eventId");
        const person = url.searchParams.get("person");

        if (!rawJur && !matterId && !eventId && !person) {
          return json(
            { error: "At least one query parameter is required: jurisdictionId, matterId, eventId, or person." },
            request,
            400
          );
        }

        const conditions: string[] = [];
        const binds: unknown[] = [];
        let jid: string | null = null;
        if (rawJur) {
          jid = resolveJurisdictionId(rawJur);
          conditions.push("jurisdiction_id = ?");
          binds.push(jid);
        }
        if (eventId) {
          const keys = sourceEventIdLookupKeys(eventId, jid);
          if (keys.length > 0) {
            conditions.push(`source_event_id IN (${keys.map(() => "?").join(",")})`);
            binds.push(...keys);
          }
        }
        if (matterId) {
          conditions.push("matter_id = ?");
          binds.push(matterId);
        }
        if (person) {
          conditions.push("LOWER(person_name) LIKE ?");
          binds.push(`%${person.toLowerCase().trim()}%`);
        }

        const sql = `SELECT * FROM official_votes WHERE ${conditions.join(" AND ")} ORDER BY event_date DESC, person_name ASC LIMIT 80`;
        const votesRes = await env.CIVIC_DB.prepare(sql).bind(...binds).all();
        const votes = votesRes.results || [];
        return json(
          {
            jurisdictionId: jid,
            votes,
            sourceNote: "Public Legistar roll call. Elected officials only.",
            count: votes.length,
          },
          request
        );
      }

      /* Budget summary & verified ledger */
      const budgetMatch = path.match(/^\/v1\/budget\/([^/]+)$/i);
      if (budgetMatch && request.method === "GET") {
        const jur = await resolveJurisdictionFromDb(env.CIVIC_DB, decodeURIComponent(budgetMatch[1]));
        const jid = jur ? String(jur.id) : resolveJurisdictionId(decodeURIComponent(budgetMatch[1]));
        const [rows, proposalsRes] = await Promise.all([
          readLedgerRows(env.CIVIC_DB, jid, false),
          env.CIVIC_DB.prepare("SELECT * FROM policy_proposals WHERE jurisdiction_id = ?").bind(jid).all(),
        ]);
        const packed = rows.length > 0;
        const bases = [...new Set(rows.map((r) => (r as Record<string, unknown>).basis).filter(Boolean))];
        const scopes = [...new Set(rows.map((r) => (r as Record<string, unknown>).fund_scope).filter(Boolean))];
        const budgetNote = jur?.budget_note ? String(jur.budget_note) : null;
        const budgetUrl =
          (jur?.budget_url ? String(jur.budget_url) : null) ||
          rows.map((r) => (r as Record<string, unknown>).source_url as string | null).find(Boolean) ||
          null;
        const note = packed
          ? `${budgetNote ? `${budgetNote} ` : ""}Loaded ${rows.length} rows. Basis: ${bases.join(", ")}. Fund scope: ${scopes.join(", ")}. Amounts are whole US dollars.`
          : budgetNote || "CivicBrief has no machine-readable ledger for this city. Another city's figures are not shown.";

        return json(
          {
            jurisdictionId: jid,
            ledger: packed ? "packed" : "none",
            unit: "usd",
            fiscal_year_convention: "end_year",
            official_url: budgetUrl,
            label: jur ? String(jur.name) : null,
            note,
            rows,
            proposals: proposalsRes.results || [],
            budgetNote,
            budgetUrl,
          },
          request
        );
      }

      /* Ledger rows (supports ?rollup=true) */
      const ledgerMatch = path.match(/^\/v1\/ledger\/([^/]+)$/i);
      if (ledgerMatch && request.method === "GET") {
        const rollup = url.searchParams.get("rollup") === "true";
        const rows = await readLedgerRows(env.CIVIC_DB, decodeURIComponent(ledgerMatch[1]), rollup);
        return json(rows, request);
      }

      /* Policy Proposals */
      const proposalsMatch = path.match(/^\/v1\/proposals\/([^/]+)$/i);
      if (proposalsMatch && request.method === "GET") {
        const jid = resolveJurisdictionId(decodeURIComponent(proposalsMatch[1]));
        const res = await env.CIVIC_DB.prepare("SELECT * FROM policy_proposals WHERE jurisdiction_id = ?")
          .bind(jid)
          .all();
        return json(res.results || [], request);
      }

      if (path === "/v1/proposals" && request.method === "POST") {
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const rawJur = String(body.jurisdiction_id || body.jurisdictionId || "").trim();
        const jid = resolveJurisdictionId(rawJur);
        const title = String(body.title || "").trim().slice(0, 160);
        const description = String(body.description || "").trim().slice(0, 2000);
        const costImpact = Number(body.cost_impact ?? body.costImpact ?? 0);
        const type = body.type === "Revenue" ? "Revenue" : "Expenditure";
        const category = String(body.category || "General").trim().slice(0, 80);

        if (!jid || title.length < 3 || description.length < 5 || !Number.isFinite(costImpact)) {
          return json({ error: "Valid jurisdictionId, title (3+ chars), and description (5+ chars) are required." }, request, 400);
        }
        const exists = await env.CIVIC_DB.prepare("SELECT id FROM jurisdictions WHERE id = ?").bind(jid).first();
        if (!exists) return json({ error: "Unknown jurisdiction." }, request, 404);

        const id = `prop_${crypto.randomUUID()}`;
        await env.CIVIC_DB.prepare(
          `INSERT INTO policy_proposals (id, jurisdiction_id, title, description, cost_impact, type, category, status, citizen_sentiment, equity_score, agent_analysis)
           VALUES (?, ?, ?, ?, ?, ?, ?, 'Pending', 0.5, 0.5, 'Awaiting Multi-Agent Board evaluation.')`
        )
          .bind(id, jid, title, description, costImpact, type, category)
          .run();
        const created = await env.CIVIC_DB.prepare("SELECT * FROM policy_proposals WHERE id = ?").bind(id).first();
        return json(created, request, 201);
      }

      /* California State Controller Cash Snapshot */
      if (path === "/v1/state-cash" && request.method === "GET") {
        const row = await env.CIVIC_DB.prepare("SELECT * FROM state_cash_snapshots WHERE state_code = 'CA' LIMIT 1")
          .first<Record<string, unknown>>();
        if (!row) {
          return json({ snapshot: null }, request);
        }
        let parsedLines: unknown = {};
        try {
          parsedLines = JSON.parse(String(row.lines_json || "{}"));
        } catch {
          parsedLines = {};
        }
        return json({ snapshot: { ...row, lines: parsedLines } }, request);
      }

      /* Filings & Permits */
      const filingsMatch = path.match(/^\/v1\/filings\/([^/]+)$/i);
      if (filingsMatch && request.method === "GET") {
        const jid = resolveJurisdictionId(decodeURIComponent(filingsMatch[1]));
        const res = await env.CIVIC_DB.prepare(
          "SELECT * FROM civic_filings WHERE jurisdiction_id = ? ORDER BY id ASC"
        )
          .bind(jid)
          .all();
        return json(
          {
            jurisdictionId: jid,
            filings: res.results || [],
            disclaimer: "CivicBrief does not file this request. Use the official city page.",
          },
          request
        );
      }

      /* National rollout coverage request */
      if (path === "/v1/coverage-requests" && request.method === "POST") {
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const zip = String(body.zip || "").trim();
        const cityName = String(body.cityName || "").trim().slice(0, 80);
        const stateCode = String(body.stateCode || "").trim().toUpperCase().slice(0, 2);
        if (!/^\d{5}$/.test(zip) || cityName.length < 2 || !/^[A-Z]{2}$/.test(stateCode)) {
          return json(
            { error: "Provide a 5-digit ZIP, city/county name, and 2-letter US state code." },
            request,
            400
          );
        }
        const session = await resolveSession(request, env);
        const id = crypto.randomUUID();
        await env.CIVIC_DB.prepare(
          "INSERT INTO coverage_requests (id, zip, city_name, state_code, user_id) VALUES (?, ?, ?, ?, ?)"
        )
          .bind(id, zip, cityName, stateCode, session.user ? session.user.id : null)
          .run();
        return json({ ok: true, id, zip, cityName, stateCode }, request, 201);
      }

      /* Grounded Civic AI Advisor (Contract A / Contract B) */
      if (path === "/v1/ai/advisor" && request.method === "POST") {
        const body = await request.json().catch(() => null);
        const result = await runAdvisorQuery(body, env, resolveJurisdictionId);
        return json(result.body, request, result.status);
      }

      /* Authenticated User Workspace (/v1/me/*) */
      if (path.startsWith("/v1/me/")) {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json(
            { error: "Sign in with your LikuLabs Account to sync saved cities, bookmarks, chats, petitions, and civic notes." },
            request,
            401
          );
        }
        const uid = session.user.id;

        if (path === "/v1/me/workspace" && request.method === "GET") {
          const [saved, notes, bookmarks, chats, petitions] = await Promise.all([
            env.CIVIC_DB.prepare(
              `SELECT s.jurisdiction_id, j.name, j.tier, j.state_code, s.created_at
               FROM saved_jurisdictions s
               JOIN jurisdictions j ON j.id = s.jurisdiction_id
               WHERE s.user_id = ?
               ORDER BY s.created_at DESC`
            )
              .bind(uid)
              .all(),
            env.CIVIC_DB.prepare(
              `SELECT n.id, n.jurisdiction_id, j.name AS jurisdiction_name, n.category, n.crm_topic, n.sub_topic,
                      n.severity, n.title, n.description, n.street_hint, n.lat, n.lng, n.exif_scrubbed,
                      n.evidence_json, n.status, n.created_at
               FROM incident_notes n
               JOIN jurisdictions j ON j.id = n.jurisdiction_id
               WHERE n.user_id = ?
               ORDER BY n.created_at DESC
               LIMIT 50`
            )
              .bind(uid)
              .all(),
            env.CIVIC_DB.prepare(
              `SELECT item_type, item_id, jurisdiction_id, title, url, metadata_json, created_at
               FROM user_bookmarks WHERE user_id = ? ORDER BY created_at DESC LIMIT 100`
            )
              .bind(uid)
              .all(),
            env.CIVIC_DB.prepare(
              `SELECT id, jurisdiction_id, workspace_title, messages_json, updated_at, created_at
               FROM user_chat_history WHERE user_id = ? ORDER BY updated_at DESC LIMIT 50`
            )
              .bind(uid)
              .all(),
            env.CIVIC_DB.prepare(
              `SELECT id, jurisdiction_id, title, petition_type, draft_json, status, created_at, updated_at
               FROM user_petitions WHERE user_id = ? ORDER BY updated_at DESC LIMIT 50`
            )
              .bind(uid)
              .all(),
          ]);

          return json(
            {
              user: session.user,
              savedJurisdictions: saved.results,
              incidentNotes: notes.results,
              bookmarks: bookmarks.results,
              chatHistory: chats.results,
              petitions: petitions.results,
            },
            request
          );
        }

        const saveMatch = path.match(/^\/v1\/me\/saved-jurisdictions\/([^/]+)$/i);
        if (saveMatch) {
          const jid = resolveJurisdictionId(decodeURIComponent(saveMatch[1]));
          if (request.method === "PUT") {
            const exists = await env.CIVIC_DB.prepare("SELECT id FROM jurisdictions WHERE id = ?").bind(jid).first();
            if (!exists) return json({ error: "Unknown jurisdiction." }, request, 404);
            await env.CIVIC_DB.prepare(
              "INSERT OR IGNORE INTO saved_jurisdictions (user_id, jurisdiction_id) VALUES (?, ?)"
            )
              .bind(uid, jid)
              .run();
            return json({ ok: true, pinned: true, jurisdictionId: jid }, request);
          }
          if (request.method === "DELETE") {
            await env.CIVIC_DB.prepare(
              "DELETE FROM saved_jurisdictions WHERE user_id = ? AND jurisdiction_id = ?"
            )
              .bind(uid, jid)
              .run();
            return json({ ok: true, pinned: false, jurisdictionId: jid }, request);
          }
        }

        if (path === "/v1/me/incidents" && request.method === "POST") {
          const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
          const jid = resolveJurisdictionId(String(body.jurisdictionId || ""));
          const category = String(body.category || "Community Observation").trim().slice(0, 60);
          const crmTopic = String(body.crmTopic || "OTHER").trim().slice(0, 60);
          const subTopic = body.subTopic ? String(body.subTopic).trim().slice(0, 80) : null;
          const severity =
            typeof body.severity === "number" && Number.isFinite(body.severity)
              ? Math.min(5, Math.max(1, Math.round(body.severity)))
              : 2;
          const title = String(body.title || "").trim().slice(0, 120);
          const description = String(body.description || "").trim().slice(0, 1000);
          const streetHint = String(body.streetHint || "").trim().slice(0, 120) || null;
          const lat = typeof body.lat === "number" && Number.isFinite(body.lat) ? body.lat : null;
          const lng = typeof body.lng === "number" && Number.isFinite(body.lng) ? body.lng : null;
          const exifScrubbed = body.exifScrubbed === false ? 0 : 1;
          const evidenceJson = JSON.stringify(Array.isArray(body.evidence) ? body.evidence.slice(0, 10) : []);

          if (!jid || title.length < 3 || description.length < 5) {
            return json(
              { error: "Jurisdiction, title (3+ chars), and description (5+ chars) are required." },
              request,
              400
            );
          }
          const exists = await env.CIVIC_DB.prepare("SELECT id FROM jurisdictions WHERE id = ?").bind(jid).first();
          if (!exists) return json({ error: "Unknown jurisdiction." }, request, 404);
          const id = crypto.randomUUID();
          await env.CIVIC_DB.prepare(
            `INSERT INTO incident_notes
             (id, user_id, jurisdiction_id, category, crm_topic, sub_topic, severity, title, description, street_hint, lat, lng, exif_scrubbed, evidence_json)
             VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`
          )
            .bind(id, uid, jid, category, crmTopic, subTopic, severity, title, description, streetHint, lat, lng, exifScrubbed, evidenceJson)
            .run();
          return json(
            {
              ok: true,
              note: {
                id,
                jurisdiction_id: jid,
                category,
                crm_topic: crmTopic,
                sub_topic: subTopic,
                severity,
                title,
                description,
                street_hint: streetHint,
                lat,
                lng,
                exif_scrubbed: exifScrubbed,
                status: "personal_note",
              },
              disclaimer: "Saved as a personal CivicBrief note only — does not file an official 311 or city ticket.",
            },
            request,
            201
          );
        }

        const delNoteMatch = path.match(/^\/v1\/me\/incidents\/([a-z0-9-]+)$/i);
        if (delNoteMatch && request.method === "DELETE") {
          await env.CIVIC_DB.prepare("DELETE FROM incident_notes WHERE id = ? AND user_id = ?")
            .bind(delNoteMatch[1], uid)
            .run();
          return json({ ok: true, deleted: delNoteMatch[1] }, request);
        }

        /* User Bookmarks */
        const bookmarkMatch = path.match(/^\/v1\/me\/bookmarks\/([^/]+)\/([^/]+)$/i);
        if (bookmarkMatch) {
          const itemType = decodeURIComponent(bookmarkMatch[1]).trim().slice(0, 40);
          const itemId = decodeURIComponent(bookmarkMatch[2]).trim().slice(0, 120);
          if (request.method === "PUT") {
            const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
            const jid = body.jurisdictionId ? resolveJurisdictionId(String(body.jurisdictionId)) : null;
            const title = String(body.title || itemId).trim().slice(0, 160);
            const urlField = body.url ? String(body.url).trim().slice(0, 500) : null;
            const metaJson = JSON.stringify(body.metadata && typeof body.metadata === "object" ? body.metadata : {});
            await env.CIVIC_DB.prepare(
              `INSERT OR REPLACE INTO user_bookmarks (user_id, item_type, item_id, jurisdiction_id, title, url, metadata_json)
               VALUES (?, ?, ?, ?, ?, ?, ?)`
            )
              .bind(uid, itemType, itemId, jid, title, urlField, metaJson)
              .run();
            return json({ ok: true, itemType, itemId, jurisdictionId: jid, title }, request);
          }
          if (request.method === "DELETE") {
            await env.CIVIC_DB.prepare(
              "DELETE FROM user_bookmarks WHERE user_id = ? AND item_type = ? AND item_id = ?"
            )
              .bind(uid, itemType, itemId)
              .run();
            return json({ ok: true, deleted: itemId }, request);
          }
        }

        /* User Chat History */
        const chatMatch = path.match(/^\/v1\/me\/chats\/([^/]+)$/i);
        if (chatMatch) {
          const chatId = decodeURIComponent(chatMatch[1]).trim().slice(0, 100);
          if (request.method === "PUT") {
            const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
            const jid = resolveJurisdictionId(String(body.jurisdictionId || "mountain-view"));
            const workspaceTitle = String(body.workspaceTitle || "CivicBrief Advisor").trim().slice(0, 160);
            const messagesJson = JSON.stringify(Array.isArray(body.messages) ? body.messages : []);
            await env.CIVIC_DB.prepare(
              `INSERT INTO user_chat_history (id, user_id, jurisdiction_id, workspace_title, messages_json, updated_at)
               VALUES (?, ?, ?, ?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now'))
               ON CONFLICT(id) DO UPDATE SET
                 jurisdiction_id = excluded.jurisdiction_id,
                 workspace_title = excluded.workspace_title,
                 messages_json = excluded.messages_json,
                 updated_at = strftime('%Y-%m-%dT%H:%M:%SZ','now')
               WHERE user_chat_history.user_id = excluded.user_id`
            )
              .bind(chatId, uid, jid, workspaceTitle, messagesJson)
              .run();
            return json({ ok: true, id: chatId, jurisdictionId: jid, workspaceTitle }, request);
          }
          if (request.method === "DELETE") {
            await env.CIVIC_DB.prepare("DELETE FROM user_chat_history WHERE id = ? AND user_id = ?")
              .bind(chatId, uid)
              .run();
            return json({ ok: true, deleted: chatId }, request);
          }
        }

        /* User Petitions (CSFRA / AB 1482 Review Drafts) */
        if (path === "/v1/me/petitions" && request.method === "POST") {
          const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
          const id = body.id ? String(body.id).trim().slice(0, 100) : `pet_${crypto.randomUUID()}`;
          const jid = resolveJurisdictionId(String(body.jurisdictionId || "mountain-view"));
          const title = String(body.title || "").trim().slice(0, 160);
          const petitionType = String(body.petitionType || "CSFRA_RENT_REVIEW").trim().slice(0, 60);
          const draftJson = JSON.stringify(body.draft && typeof body.draft === "object" ? body.draft : {});
          const status = String(body.status || "draft").trim().slice(0, 30);

          if (!title) {
            return json({ error: "Petition title is required." }, request, 400);
          }
          await env.CIVIC_DB.prepare(
            `INSERT INTO user_petitions (id, user_id, jurisdiction_id, title, petition_type, draft_json, status, updated_at)
             VALUES (?, ?, ?, ?, ?, ?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now'))
             ON CONFLICT(id) DO UPDATE SET
               jurisdiction_id = excluded.jurisdiction_id,
               title = excluded.title,
               petition_type = excluded.petition_type,
               draft_json = excluded.draft_json,
               status = excluded.status,
               updated_at = strftime('%Y-%m-%dT%H:%M:%SZ','now')
             WHERE user_petitions.user_id = excluded.user_id`
          )
            .bind(id, uid, jid, title, petitionType, draftJson, status)
            .run();
          return json({ ok: true, id, jurisdictionId: jid, title, petitionType, status }, request, 201);
        }

        const petitionMatch = path.match(/^\/v1\/me\/petitions\/([^/]+)$/i);
        if (petitionMatch) {
          const pid = decodeURIComponent(petitionMatch[1]).trim().slice(0, 100);
          if (request.method === "PUT") {
            const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
            const jid = resolveJurisdictionId(String(body.jurisdictionId || "mountain-view"));
            const title = String(body.title || "Draft Petition").trim().slice(0, 160);
            const petitionType = String(body.petitionType || "CSFRA_RENT_REVIEW").trim().slice(0, 60);
            const draftJson = JSON.stringify(body.draft && typeof body.draft === "object" ? body.draft : {});
            const status = String(body.status || "draft").trim().slice(0, 30);
            await env.CIVIC_DB.prepare(
              `INSERT INTO user_petitions (id, user_id, jurisdiction_id, title, petition_type, draft_json, status, updated_at)
               VALUES (?, ?, ?, ?, ?, ?, ?, strftime('%Y-%m-%dT%H:%M:%SZ','now'))
               ON CONFLICT(id) DO UPDATE SET
                 jurisdiction_id = excluded.jurisdiction_id,
                 title = excluded.title,
                 petition_type = excluded.petition_type,
                 draft_json = excluded.draft_json,
                 status = excluded.status,
                 updated_at = strftime('%Y-%m-%dT%H:%M:%SZ','now')
               WHERE user_petitions.user_id = excluded.user_id`
            )
              .bind(pid, uid, jid, title, petitionType, draftJson, status)
              .run();
            return json({ ok: true, id: pid, jurisdictionId: jid, title, petitionType, status }, request);
          }
          if (request.method === "DELETE") {
            await env.CIVIC_DB.prepare("DELETE FROM user_petitions WHERE id = ? AND user_id = ?")
              .bind(pid, uid)
              .run();
            return json({ ok: true, deleted: pid }, request);
          }
        }
      }

      return json({ error: "Not found." }, request, 404);
    } catch (err) {
      console.error(
        JSON.stringify({
          event: "civic_api_error",
          path,
          message: err instanceof Error ? err.message : String(err),
        })
      );
      return json({ error: "Internal server error." }, request, 500);
    }
  },
};

export async function handleScheduledSync(
  controller: { cron: string; scheduledTime: number },
  env: Env
): Promise<{ ok: boolean; instanceId?: string; scope: CivicSyncParams["scope"] }> {
  const isWeeklyFull = controller.cron === "0 13 * * SUN";
  const scope: CivicSyncParams["scope"] = isWeeklyFull ? "all" : "meetings";
  if (!env.CIVIC_SYNC_WORKFLOW) {
    console.warn(
      JSON.stringify({
        event: "civic_cron_no_workflow_binding",
        cron: controller.cron,
        scope,
      })
    );
    return { ok: false, scope };
  }
  const stamp = new Date(controller.scheduledTime || Date.now())
    .toISOString()
    .replace(/[^0-9]/g, "")
    .slice(0, 12);
  const instanceId = `cron-${scope}-${stamp}`;
  const instance = await env.CIVIC_SYNC_WORKFLOW.create({
    id: instanceId,
    params: {
      triggerSource: "cron",
      scope,
      cron: controller.cron,
    },
  });
  console.log(
    JSON.stringify({
      event: "civic_cron_workflow_started",
      cron: controller.cron,
      scope,
      instanceId: instance.id,
    })
  );
  return { ok: true, instanceId: instance.id, scope };
}
