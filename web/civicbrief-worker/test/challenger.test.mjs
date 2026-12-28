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
  sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "seed_events.sql"), "utf8"));
  sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "seed_votes.sql"), "utf8"));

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

const db = createMockD1();
function makeEnv(authUser = null) {
  return {
    CIVIC_DB: db,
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

test("CHALLENGER-01: all 176 CA cities and 35 live counties have unique IDs/names and valid spatial coordinates & bounds", async () => {
  const env = makeEnv();
  const res = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/jurisdictions?state=CA"), env);
  assert.equal(res.status, 200);
  const { jurisdictions } = await res.json();

  const seenIds = new Set();
  const seenNameCounty = new Set();
  const cities = jurisdictions.filter((j) => j.tier === "Municipal");
  const liveCounties = jurisdictions.filter((j) => j.tier === "County" && j.coverage_status === "live");

  assert.equal(cities.length, 176);
  assert.equal(liveCounties.length, 35);

  for (const row of jurisdictions) {
    assert.equal(seenIds.has(row.id), false, `Duplicate ID: ${row.id}`);
    seenIds.add(row.id);

    const key = `${row.tier}|${String(row.name).toLowerCase()}|${row.county_id || row.parent_id || ""}`;
    assert.equal(seenNameCounty.has(key), false, `Duplicate city/county name in same parent: ${key}`);
    seenNameCounty.add(key);
  }

  for (const row of [...cities, ...liveCounties]) {
    assert.equal(typeof row.center_lat, "number", `${row.id} missing numeric center_lat`);
    assert.equal(typeof row.center_lng, "number", `${row.id} missing numeric center_lng`);
    assert.ok(row.center_lat > 32 && row.center_lat < 42.5, `${row.id} center_lat out of CA range: ${row.center_lat}`);
    assert.ok(row.center_lng > -125 && row.center_lng < -113, `${row.id} center_lng out of CA range: ${row.center_lng}`);

    const bounds = JSON.parse(String(row.bounds_json || "null"));
    assert.ok(bounds && typeof bounds === "object", `${row.id} missing bounds_json`);
    assert.ok(bounds.minLat < bounds.maxLat, `${row.id} invalid lat bounds`);
    assert.ok(bounds.minLng < bounds.maxLng, `${row.id} invalid lng bounds`);
  }
});

test("CHALLENGER-02: alias equivalence across brief, events, measures, votes, budget, ledger, filings, and advisor", async () => {
  const env = makeEnv();
  const pairs = [
    ["mv", "mountain-view"],
    ["sc_county", "ca-county-06085"],
    ["sf_county", "ca-county-06075"],
  ];

  for (const [alias, canon] of pairs) {
    const endpoints = [
      [`/v1/jurisdictions/${alias}/brief`, `/v1/jurisdictions/${canon}/brief`],
      [`/v1/events/${alias}`, `/v1/events/${canon}`],
      [`/v1/measures/${alias}`, `/v1/measures/${canon}`],
      [`/v1/votes?jurisdictionId=${alias}`, `/v1/votes?jurisdictionId=${canon}`],
      [`/v1/budget/${alias}`, `/v1/budget/${canon}`],
      [`/v1/ledger/${alias}`, `/v1/ledger/${canon}`],
      [`/v1/filings/${alias}`, `/v1/filings/${canon}`],
    ];
    for (const [aPath, cPath] of endpoints) {
      const [aRes, cRes] = await Promise.all([
        worker.fetch(new Request(`https://civic-api.likulabs.com${aPath}`), env),
        worker.fetch(new Request(`https://civic-api.likulabs.com${cPath}`), env),
      ]);
      assert.equal(aRes.status, 200, `${aPath} status`);
      assert.equal(cRes.status, 200, `${cPath} status`);
      assert.equal(await aRes.text(), await cRes.text(), `Mismatch between ${aPath} and ${cPath}`);
    }

    const [advA, advC] = await Promise.all([
      worker.fetch(
        new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ question: "What are the budget or rent rules?", jurisdictionId: alias, language: "en" }),
        }),
        env
      ),
      worker.fetch(
        new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ question: "What are the budget or rent rules?", jurisdictionId: canon, language: "en" }),
        }),
        env
      ),
    ]);
    assert.equal(advA.status, 200);
    assert.equal(advC.status, 200);
    const jA = await advA.json();
    const jC = await advC.json();
    assert.equal(jA.status, jC.status);
    assert.deepEqual(jA.citations, jC.citations);
  }
});

test("CHALLENGER-03: boundary, XSS/SQLi, unauth /v1/me/* 401, disallowed CORS, and concurrency burst", async () => {
  const env = makeEnv(null);

  // Ambiguous ZCTAs remain unresolved
  for (const zip of ["94303", "95030"]) {
    const r = await worker.fetch(new Request(`https://civic-api.likulabs.com/v1/zip/${zip}`), env);
    assert.equal(r.status, 200);
    assert.equal((await r.json()).resolved, false, `Ambiguous ZCTA ${zip} must not guess a city`);
  }

  // XSS/SQLi payloads handled cleanly
  const badCov = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/coverage-requests", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ zip: "94040' OR 1=1", cityName: "<script>alert(1)</script>", stateCode: "CA" }),
    }),
    env
  );
  assert.equal(badCov.status, 400);

  const sqliAdv = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ question: "<script>alert(1)</script>' OR 1=1; DROP TABLE jurisdictions;", jurisdictionId: "mountain-view" }),
    }),
    env
  );
  assert.equal(sqliAdv.status, 200);
  const sqliData = await sqliAdv.json();
  assert.equal(sqliData.status, "not_found");

  // Unauthenticated /v1/me/* returns 401 across GET/PUT/POST/DELETE
  for (const [method, p] of [
    ["GET", "/v1/me/workspace"],
    ["PUT", "/v1/me/saved-jurisdictions/mountain-view"],
    ["DELETE", "/v1/me/saved-jurisdictions/mountain-view"],
    ["POST", "/v1/me/incidents"],
    ["DELETE", "/v1/me/incidents/abc"],
    ["PUT", "/v1/me/bookmarks/measure/m1"],
    ["DELETE", "/v1/me/bookmarks/measure/m1"],
    ["PUT", "/v1/me/chats/c1"],
    ["DELETE", "/v1/me/chats/c1"],
    ["POST", "/v1/me/petitions"],
    ["PUT", "/v1/me/petitions/p1"],
    ["DELETE", "/v1/me/petitions/p1"],
  ]) {
    const r = await worker.fetch(
      new Request(`https://civic-api.likulabs.com${p}`, {
        method,
        headers: { "Content-Type": "application/json" },
        ...(method === "POST" || method === "PUT" ? { body: "{}" } : {}),
      }),
      env
    );
    assert.equal(r.status, 401, `${method} ${p} must return 401 when unauthenticated`);
  }

  // Disallowed CORS origins must NOT echo Access-Control-Allow-Origin
  for (const origin of ["https://evil.example", "https://likulabs.com.evil.com", "https://civicbrief.likulabs.com.evil.example"]) {
    const opt = await worker.fetch(
      new Request("https://civic-api.likulabs.com/v1/jurisdictions", {
        method: "OPTIONS",
        headers: { Origin: origin },
      }),
      env
    );
    assert.equal(opt.headers.get("Access-Control-Allow-Origin"), null, `Must not echo ACAO for ${origin}`);
  }

  // Concurrency burst
  const burst = await Promise.all(
    Array.from({ length: 20 }, (_, i) =>
      worker.fetch(
        new Request(
          i % 2 === 0
            ? "https://civic-api.likulabs.com/v1/jurisdictions/mv/brief"
            : "https://civic-api.likulabs.com/v1/votes?jurisdictionId=oakland"
        ),
        env
      )
    )
  );
  assert.ok(burst.every((r) => r.status === 200));
});
