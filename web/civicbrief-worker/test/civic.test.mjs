import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { DatabaseSync } from "node:sqlite";
import { fileURLToPath } from "node:url";
import worker from "../src/index.ts";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WORKER_DIR = path.resolve(__dirname, "..");

function createMockD1() {
  const sqlite = new DatabaseSync(":memory:");
  sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "schema.sql"), "utf8"));
  sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "seed.sql"), "utf8"));

  return {
    prepare(sql) {
      let bound = [];
      const stmtApi = {
        bind(...params) {
          bound = params;
          return stmtApi;
        },
        async first() {
          const row = sqlite.prepare(sql).get(...bound);
          return row === undefined ? null : row;
        },
        async all() {
          const results = sqlite.prepare(sql).all(...bound);
          return { results, success: true };
        },
        async run() {
          const info = sqlite.prepare(sql).run(...bound);
          return { success: true, meta: info };
        },
      };
      return stmtApi;
    },
  };
}

function createEnv(authUser = null) {
  return {
    CIVIC_DB: createMockD1(),
    AUTH_SERVICE: {
      async fetch() {
        return new Response(
          JSON.stringify(authUser ? { authenticated: true, user: authUser } : { authenticated: false, user: null }),
          { status: 200, headers: { "Content-Type": "application/json" } }
        );
      },
    },
  };
}

test("CIVIC-API-01: health and hierarchical jurisdictions list return seeded California + National data", async () => {
  const env = createEnv();
  const hRes = await worker.fetch(new Request("https://civic-api.likulabs.com/health"), env);
  assert.equal(hRes.status, 200);
  const health = await hRes.json();
  assert.equal(health.ok, true);
  assert.ok(health.jurisdictions >= 10);

  const jRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/jurisdictions?state=CA", {
      headers: { Origin: "https://civicbrief.likulabs.com" },
    }),
    env
  );
  assert.equal(jRes.status, 200);
  assert.equal(jRes.headers.get("Access-Control-Allow-Origin"), "https://civicbrief.likulabs.com");
  const data = await jRes.json();
  assert.ok(data.jurisdictions.some((j) => j.id === "mv"));
  assert.ok(data.jurisdictions.some((j) => j.id === "sunnyvale"));
  assert.ok(data.jurisdictions.some((j) => j.id === "sf_county"));
});

test("CIVIC-API-02: jurisdiction brief returns breadcrumb, real metrics ledger, proposals, and ZIPs", async () => {
  const env = createEnv();
  const res = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/jurisdictions/mv/brief"), env);
  assert.equal(res.status, 200);
  const brief = await res.json();
  assert.equal(brief.jurisdiction.id, "mv");
  assert.ok(brief.breadcrumb.length >= 4);
  assert.equal(brief.breadcrumb[0].id, "us_nation");
  assert.ok(brief.metrics.length > 0);
  assert.ok(brief.filings.length > 0);
  assert.ok(brief.zips.some((z) => z.zip === "94040"));
});

test("CIVIC-API-03: ZIP lookup resolves 94022 with CSA, rejects ZIP+4, and records national coverage requests", async () => {
  const env = createEnv();
  const okRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/zip/94022"), env);
  assert.equal(okRes.status, 200);
  const okData = await okRes.json();
  assert.equal(okData.resolved, true);
  assert.equal(okData.jurisdictionId, "los-altos");
  assert.ok(okData.serviceTags.includes("csa"));

  const plus4 = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/zip/94022-1234"), env);
  assert.equal(plus4.status, 400);

  const missing = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/zip/10001"), env);
  assert.equal(missing.status, 200);
  const missData = await missing.json();
  assert.equal(missData.resolved, false);

  const reqRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/coverage-requests", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ zip: "10001", cityName: "New York", stateCode: "NY" }),
    }),
    env
  );
  assert.equal(reqRes.status, 201);
});

test("CIVIC-API-04: authenticated user workspace pins cities and persists/deletes personal incident notes", async () => {
  const unauth = createEnv(null);
  const deny = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/me/workspace"), unauth);
  assert.equal(deny.status, 401);

  const env = createEnv({ id: "user-1", email: "resident@example.com", displayName: "Resident" });
  const cookieHeader = { Cookie: "likulabs_session=tok", "Content-Type": "application/json" };

  const pin = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/saved-jurisdictions/los-altos", {
      method: "PUT",
      headers: cookieHeader,
    }),
    env
  );
  assert.equal(pin.status, 200);

  const createNote = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/incidents", {
      method: "POST",
      headers: cookieHeader,
      body: JSON.stringify({
        jurisdictionId: "los-altos",
        category: "Street Lighting",
        title: "Dark crosswalk near Main St",
        description: "Pedestrian beacon did not illuminate at dusk.",
        streetHint: "Main St & 2nd St",
      }),
    }),
    env
  );
  assert.equal(createNote.status, 201);
  const created = await createNote.json();
  assert.ok(created.disclaimer.includes("311"));

  const ws = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/workspace", { headers: cookieHeader }),
    env
  );
  assert.equal(ws.status, 200);
  const wsData = await ws.json();
  assert.equal(wsData.savedJurisdictions.length, 1);
  assert.equal(wsData.incidentNotes.length, 1);

  const del = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/me/incidents/${created.note.id}`, {
      method: "DELETE",
      headers: cookieHeader,
    }),
    env
  );
  assert.equal(del.status, 200);
});
