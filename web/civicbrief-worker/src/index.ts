/**
 * LikuLabs CivicBrief API — Dedicated D1 Civic Data & User Workspace Worker
 * Domain: https://civic-api.likulabs.com
 * Auth: Verifies shared `.likulabs.com` HttpOnly session cookie via AUTH_SERVICE binding.
 */

export interface AuthUser {
  id: string;
  email: string;
  displayName: string;
}

export interface AuthSessionResponse {
  authenticated: boolean;
  user: AuthUser | null;
}

export interface Env {
  CIVIC_DB: D1Database;
  AUTH_SERVICE: Fetcher;
}

const ALLOWED_ORIGINS = new Set([
  "https://civicbrief.likulabs.com",
  "https://www.likulabs.com",
  "https://likulabs.com",
  "https://apollo.likulabs.com",
  "https://showoff.likulabs.com",
]);

function corsHeaders(request: Request): Record<string, string> {
  const origin = request.headers.get("Origin") || "";
  const allowed =
    ALLOWED_ORIGINS.has(origin) || origin.endsWith(".likulabs-civicbrief.pages.dev");
  const headers: Record<string, string> = {
    "Access-Control-Allow-Methods": "GET, POST, PUT, DELETE, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type",
    "Access-Control-Allow-Credentials": "true",
    Vary: "Origin",
  };
  if (allowed) {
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

export default {
  async fetch(request: Request, env: Env): Promise<Response> {
    if (request.method === "OPTIONS") {
      return new Response(null, { status: 204, headers: corsHeaders(request) });
    }

    const url = new URL(request.url);
    const path = url.pathname;

    try {
      if (path === "/health" && (request.method === "GET" || request.method === "HEAD")) {
        const count = await env.CIVIC_DB.prepare(
          "SELECT COUNT(*) AS jurisdictions FROM jurisdictions"
        ).first<{ jurisdictions: number }>();
        return json(
          {
            ok: true,
            service: "likulabs-civicbrief-api",
            database: "likulabs-civicbrief-db",
            jurisdictions: count?.jurisdictions ?? 0,
          },
          request
        );
      }

      /* List hierarchical jurisdictions (optional ?state=CA) */
      if (path === "/v1/jurisdictions" && request.method === "GET") {
        const stateFilter = (url.searchParams.get("state") || "").trim().toUpperCase();
        const stmt = stateFilter
          ? env.CIVIC_DB.prepare(
              "SELECT id, name, tier, state_code, parent_id, coverage_status, clerk_url, budget_url, comment_deadline, rent_program FROM jurisdictions WHERE state_code = ? OR tier = 'National' ORDER BY CASE tier WHEN 'National' THEN 0 WHEN 'State' THEN 1 WHEN 'Regional' THEN 2 WHEN 'County' THEN 3 ELSE 4 END, name ASC"
            ).bind(stateFilter)
          : env.CIVIC_DB.prepare(
              "SELECT id, name, tier, state_code, parent_id, coverage_status, clerk_url, budget_url, comment_deadline, rent_program FROM jurisdictions ORDER BY CASE tier WHEN 'National' THEN 0 WHEN 'State' THEN 1 WHEN 'Regional' THEN 2 WHEN 'County' THEN 3 ELSE 4 END, name ASC"
            );
        const rows = await stmt.all();
        const reqStats = await env.CIVIC_DB.prepare(
          "SELECT state_code, city_name, zip, COUNT(*) AS requests FROM coverage_requests GROUP BY state_code, city_name, zip ORDER BY requests DESC, created_at DESC LIMIT 20"
        ).all();
        return json(
          {
            jurisdictions: rows.results,
            coverageQueue: reqStats.results,
          },
          request
        );
      }

      /* Detailed civic brief for a specific jurisdiction */
      const briefMatch = path.match(/^\/v1\/jurisdictions\/([a-z0-9_-]+)\/brief$/i);
      if (briefMatch && request.method === "GET") {
        const jid = briefMatch[1];
        const jur = await env.CIVIC_DB.prepare(
          "SELECT id, name, tier, state_code, parent_id, coverage_status, clerk_url, budget_url, comment_deadline, rent_program FROM jurisdictions WHERE id = ?"
        )
          .bind(jid)
          .first<Record<string, unknown>>();
        if (!jur) {
          return json({ error: "Jurisdiction not found." }, request, 404);
        }

        // Walk parent chain for clean spatial breadcrumbs (National -> State -> County -> City)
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
          cursor = await env.CIVIC_DB.prepare(
            "SELECT id, name, tier, parent_id FROM jurisdictions WHERE id = ?"
          )
            .bind(String(cursor.parent_id))
            .first<Record<string, unknown>>();
          guard += 1;
        }

        const [metrics, proposals, events, filings, zips] = await Promise.all([
          env.CIVIC_DB.prepare(
            `SELECT m.id, e.name AS entity_name, m.fiscal_year, m.type, m.category, m.fund_type, m.amount, m.description
             FROM metrics_ledger m
             JOIN entities e ON e.id = m.entity_id
             WHERE e.jurisdiction_id = ?
             ORDER BY m.fiscal_year DESC, m.type ASC, m.amount DESC
             LIMIT 30`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            `SELECT id, title, description, cost_impact, type, category, status, citizen_sentiment, equity_score
             FROM policy_proposals
             WHERE jurisdiction_id = ?
             ORDER BY status ASC, title ASC
             LIMIT 20`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            `SELECT id, body_name, title, starts_at, location, agenda_url, comment_deadline
             FROM civic_events
             WHERE jurisdiction_id = ?
             ORDER BY starts_at DESC
             LIMIT 15`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            `SELECT id, filing_type, title, agency, official_url, how_to_submit, fee_hint
             FROM civic_filings
             WHERE jurisdiction_id = ?
             ORDER BY filing_type ASC`
          )
            .bind(jid)
            .all(),
          env.CIVIC_DB.prepare(
            "SELECT zip, city_label, service_tags_json FROM zip_jurisdictions WHERE jurisdiction_id = ? ORDER BY zip ASC"
          )
            .bind(jid)
            .all(),
        ]);

        return json(
          {
            jurisdiction: jur,
            breadcrumb,
            metrics: metrics.results,
            proposals: proposals.results,
            events: events.results,
            filings: filings.results,
            zips: zips.results,
          },
          request
        );
      }

      /* Real SQL ZIP resolution (strictly 5-digit US ZIP, zero silent guessing) */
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
                "ZIP " +
                rawZip +
                " is not yet in CivicBrief's live database. CivicBrief never guesses nearby cities — you can request national rollout coverage below.",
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

      /* Request a US city/county/ZIP for national expansion */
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

      /* Authenticated User Workspace: Saved Jurisdictions + Personal Incident Notes */
      if (path.startsWith("/v1/me/")) {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json(
            { error: "Sign in with your LikuLabs Account to sync saved cities and personal civic notes." },
            request,
            401
          );
        }
        const uid = session.user.id;

        if (path === "/v1/me/workspace" && request.method === "GET") {
          const [saved, notes] = await Promise.all([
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
              `SELECT n.id, n.jurisdiction_id, j.name AS jurisdiction_name, n.category, n.title, n.description, n.street_hint, n.status, n.created_at
               FROM incident_notes n
               JOIN jurisdictions j ON j.id = n.jurisdiction_id
               WHERE n.user_id = ?
               ORDER BY n.created_at DESC
               LIMIT 50`
            )
              .bind(uid)
              .all(),
          ]);
          return json({ user: session.user, savedJurisdictions: saved.results, incidentNotes: notes.results }, request);
        }

        const saveMatch = path.match(/^\/v1\/me\/saved-jurisdictions\/([a-z0-9_-]+)$/i);
        if (saveMatch) {
          const jid = saveMatch[1];
          if (request.method === "PUT") {
            const exists = await env.CIVIC_DB.prepare("SELECT id FROM jurisdictions WHERE id = ?")
              .bind(jid)
              .first();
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
          const jid = String(body.jurisdictionId || "").trim();
          const category = String(body.category || "Community Observation").trim().slice(0, 60);
          const title = String(body.title || "").trim().slice(0, 120);
          const description = String(body.description || "").trim().slice(0, 1000);
          const streetHint = String(body.streetHint || "").trim().slice(0, 120) || null;
          if (!jid || title.length < 3 || description.length < 5) {
            return json(
              { error: "Jurisdiction, title (3+ chars), and description (5+ chars) are required." },
              request,
              400
            );
          }
          const exists = await env.CIVIC_DB.prepare("SELECT id FROM jurisdictions WHERE id = ?")
            .bind(jid)
            .first();
          if (!exists) return json({ error: "Unknown jurisdiction." }, request, 404);
          const id = crypto.randomUUID();
          await env.CIVIC_DB.prepare(
            "INSERT INTO incident_notes (id, user_id, jurisdiction_id, category, title, description, street_hint) VALUES (?, ?, ?, ?, ?, ?, ?)"
          )
            .bind(id, uid, jid, category, title, description, streetHint)
            .run();
          return json(
            {
              ok: true,
              note: {
                id,
                jurisdiction_id: jid,
                category,
                title,
                description,
                street_hint: streetHint,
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
      }

      return json({ error: "Not found." }, request, 404);
    } catch (err) {
      console.error(JSON.stringify({ event: "civic_api_error", path, message: err instanceof Error ? err.message : String(err) }));
      return json({ error: "Internal server error." }, request, 500);
    }
  },
};
