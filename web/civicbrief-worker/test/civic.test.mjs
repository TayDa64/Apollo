import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { DatabaseSync } from "node:sqlite";
import { fileURLToPath } from "node:url";
import worker, { handleScheduledSync } from "../src/api.ts";
import { CIVIC_SYNC_FEEDS } from "../src/sync/catalog.ts";
import {
  isFullCityCouncil,
  isStaffName,
  officialRecordUrl,
  syncFeedBatch,
} from "../src/sync/adapters.ts";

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
    async batch(stmts) {
      const results = [];
      for (const s of stmts) {
        results.push(await s.run());
      }
      return results;
    },
  };
}

const sharedDb = createMockD1();

function createEnv(authUser = null, overrides = {}) {
  return {
    CIVIC_DB: overrides.CIVIC_DB || sharedDb,
    AUTH_SERVICE: {
      async fetch() {
        return new Response(
          JSON.stringify(authUser ? { authenticated: true, user: authUser } : { authenticated: false, user: null }),
          { status: 200, headers: { "Content-Type": "application/json" } }
        );
      },
    },
    ...(overrides.GEMINI_API_KEY ? { GEMINI_API_KEY: overrides.GEMINI_API_KEY } : {}),
  };
}

test("CIVIC-API-01: health and canonical jurisdictions list return 176 CA cities, 35 live counties, and CORS headers", async () => {
  const env = createEnv();
  const hRes = await worker.fetch(new Request("https://civic-api.likulabs.com/health"), env);
  assert.equal(hRes.status, 200);
  const health = await hRes.json();
  assert.equal(health.ok, true);
  assert.equal(health.cities, 176);
  assert.equal(health.counties, 35);
  assert.ok(health.jurisdictions >= 215);

  const jRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/jurisdictions?state=CA", {
      headers: { Origin: "https://civicbrief.likulabs.com" },
    }),
    env
  );
  assert.equal(jRes.status, 200);
  assert.equal(jRes.headers.get("Access-Control-Allow-Origin"), "https://civicbrief.likulabs.com");
  const data = await jRes.json();

  const ids = data.jurisdictions.map((j) => j.id);
  assert.equal(new Set(ids).size, ids.length, "jurisdictions list must have zero duplicate ids");
  assert.ok(ids.includes("mountain-view"));
  assert.ok(ids.includes("sunnyvale"));
  assert.ok(ids.includes("ca-county-06075"));
  assert.ok(ids.includes("ca-county-06085"));
  assert.ok(ids.includes("oakland"));
  assert.ok(ids.includes("sacramento"));
  assert.ok(!ids.includes("mv"), "legacy alias mv must not appear as a duplicate row");
  assert.ok(!ids.includes("sf_county"), "legacy alias sf_county must not appear as a duplicate row");

  const mvRow = data.jurisdictions.find((j) => j.id === "mountain-view");
  assert.ok(JSON.parse(mvRow.aliases_json).includes("mv"));

  const preflight = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/jurisdictions", {
      method: "OPTIONS",
      headers: { Origin: "https://abc123.likulabs-civicbrief.pages.dev" },
    }),
    env
  );
  assert.equal(preflight.status, 204);
  assert.equal(preflight.headers.get("Access-Control-Allow-Origin"), "https://abc123.likulabs-civicbrief.pages.dev");
});

test("CIVIC-API-02: jurisdiction brief resolves canonical IDs and legacy aliases transparently", async () => {
  const env = createEnv();

  for (const reqId of ["mountain-view", "mv"]) {
    const res = await worker.fetch(new Request(`https://civic-api.likulabs.com/v1/jurisdictions/${reqId}/brief`), env);
    assert.equal(res.status, 200);
    const brief = await res.json();
    assert.equal(brief.jurisdiction.id, "mountain-view");
    assert.ok(brief.breadcrumb.length >= 4);
    assert.equal(brief.breadcrumb[0].id, "us_nation");
    assert.ok(brief.metrics.length > 0);
    assert.ok(brief.filings.length > 0);
    assert.ok(brief.events.length > 0);
    assert.ok(brief.zips.some((z) => z.zip === "94040"));
    assert.ok(brief.stateCash);
  }

  const sfAlias = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/jurisdictions/sf_county/brief"), env);
  assert.equal(sfAlias.status, 200);
  const sfBrief = await sfAlias.json();
  assert.equal(sfBrief.jurisdiction.id, "ca-county-06075");
});

test("CIVIC-API-03: ZIP lookup resolves 94022 with CSA, keeps 94303 unresolved, rejects ZIP+4, and records coverage requests", async () => {
  const env = createEnv();
  const okRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/zip/94022"), env);
  assert.equal(okRes.status, 200);
  const okData = await okRes.json();
  assert.equal(okData.resolved, true);
  assert.equal(okData.jurisdictionId, "los-altos");
  assert.ok(okData.serviceTags.includes("csa"));

  const splitRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/zip/94303"), env);
  assert.equal(splitRes.status, 200);
  const splitData = await splitRes.json();
  assert.equal(splitData.resolved, false);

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

test("CIVIC-API-04: authenticated user workspace persists saved cities, incidents, bookmarks, chats, and petitions", async () => {
  const unauth = createEnv(null);
  const deny = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/me/workspace"), unauth);
  assert.equal(deny.status, 401);

  const env = createEnv({ id: "user-1", email: "resident@example.com", displayName: "Resident" });
  const cookieHeader = { Cookie: "likulabs_session=tok", "Content-Type": "application/json" };

  // Alias mv normalizes to mountain-view
  const pin = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/saved-jurisdictions/mv", {
      method: "PUT",
      headers: cookieHeader,
    }),
    env
  );
  assert.equal(pin.status, 200);
  assert.equal((await pin.json()).jurisdictionId, "mountain-view");

  const createNote = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/incidents", {
      method: "POST",
      headers: cookieHeader,
      body: JSON.stringify({
        jurisdictionId: "los-altos",
        category: "Street Lighting",
        crmTopic: "PUBLIC_WORKS",
        subTopic: "Streetlight Outage",
        severity: 3,
        title: "Dark crosswalk near Main St",
        description: "Pedestrian beacon did not illuminate at dusk.",
        streetHint: "Main St & 2nd St",
        lat: 37.379,
        lng: -122.116,
      }),
    }),
    env
  );
  assert.equal(createNote.status, 201);
  const created = await createNote.json();
  assert.ok(created.disclaimer.includes("311"));

  const bmRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/bookmarks/measure/prop_ca_test", {
      method: "PUT",
      headers: cookieHeader,
      body: JSON.stringify({ jurisdictionId: "ca_state", title: "State Ballot Measure", url: "https://voterguide.sos.ca.gov/" }),
    }),
    env
  );
  assert.equal(bmRes.status, 200);

  const chatRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/chats/chat-1", {
      method: "PUT",
      headers: cookieHeader,
      body: JSON.stringify({
        jurisdictionId: "mv",
        workspaceTitle: "Backyard Hens",
        messages: [{ role: "user", content: "Can I keep hens?" }],
      }),
    }),
    env
  );
  assert.equal(chatRes.status, 200);

  const petRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/petitions", {
      method: "POST",
      headers: cookieHeader,
      body: JSON.stringify({
        id: "pet-1",
        jurisdictionId: "mv",
        title: "CSFRA Rent Rollback Review",
        petitionType: "CSFRA_RENT_REVIEW",
        draft: { currentRent: 2800, proposedRent: 3100 },
      }),
    }),
    env
  );
  assert.equal(petRes.status, 201);

  const ws = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/workspace", { headers: cookieHeader }),
    env
  );
  assert.equal(ws.status, 200);
  const wsData = await ws.json();
  assert.equal(wsData.savedJurisdictions.length, 1);
  assert.equal(wsData.savedJurisdictions[0].jurisdiction_id, "mountain-view");
  assert.equal(wsData.incidentNotes.length, 1);
  assert.equal(wsData.bookmarks.length, 1);
  assert.equal(wsData.chatHistory.length, 1);
  assert.equal(wsData.petitions.length, 1);

  const delNote = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/me/incidents/${created.note.id}`, { method: "DELETE", headers: cookieHeader }),
    env
  );
  assert.equal(delNote.status, 200);
  const delBm = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/bookmarks/measure/prop_ca_test", { method: "DELETE", headers: cookieHeader }),
    env
  );
  assert.equal(delBm.status, 200);
  const delChat = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/chats/chat-1", { method: "DELETE", headers: cookieHeader }),
    env
  );
  assert.equal(delChat.status, 200);
  const delPet = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/me/petitions/pet-1", { method: "DELETE", headers: cookieHeader }),
    env
  );
  assert.equal(delPet.status, 200);
});

test("CIVIC-API-05: Legistar events, meeting briefs, comment drafts, proposal promotion, votes, and measures", async () => {
  const env = createEnv();

  const evRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/events/mv"), env);
  assert.equal(evRes.status, 200);
  const evData = await evRes.json();
  assert.equal(evData.jurisdictionId, "mountain-view");
  assert.ok(evData.events.length > 10);
  assert.ok("deadline_urgency" in evData.events[0]);

  const firstEventId = evData.events[0].id;
  const briefRes = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/events/by-id/${encodeURIComponent(firstEventId)}/brief`),
    env
  );
  assert.equal(briefRes.status, 200);
  const briefData = await briefRes.json();
  assert.equal(briefData.eventId, firstEventId);
  assert.ok(typeof briefData.brief === "string" && briefData.brief.length > 10);
  assert.ok(Array.isArray(briefData.commentHints));

  const draftRes = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/events/by-id/${encodeURIComponent(firstEventId)}/comment-draft`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ stance: "support transit funding" }),
    }),
    env
  );
  assert.equal(draftRes.status, 200);
  const draftData = await draftRes.json();
  assert.equal(draftData.source, "record_template");
  assert.ok(draftData.draft.includes("support transit funding"));

  const promo1 = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/events/by-id/${encodeURIComponent(firstEventId)}/promote-proposal`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({}),
    }),
    env
  );
  assert.equal(promo1.status, 200);
  const p1 = await promo1.json();
  assert.equal(p1.status, "Pending");

  const promo2 = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/events/by-id/${encodeURIComponent(firstEventId)}/promote-proposal`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({}),
    }),
    env
  );
  assert.equal(promo2.status, 200);
  assert.equal((await promo2.json()).id, p1.id);

  const emptyVotes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/votes"), env);
  assert.equal(emptyVotes.status, 400);

  const oakVotes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/votes?jurisdictionId=oakland"), env);
  assert.equal(oakVotes.status, 200);
  const oakData = await oakVotes.json();
  assert.ok(oakData.count > 0);
  assert.ok(oakData.sourceNote.includes("Legistar"));

  const measRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/measures/ca_state"), env);
  assert.equal(measRes.status, 200);
  const measData = await measRes.json();
  assert.equal(measData.measures.length, 14);
  assert.ok(measData.measures.some((m) => (m.sections || []).length > 0));
  assert.ok(measData.measures.some((m) => (m.results || []).length > 0));

  for (const townId of ["paradise", "truckee"]) {
    const townEvRes = await worker.fetch(new Request(`https://civic-api.likulabs.com/v1/events/${townId}`), env);
    assert.equal(townEvRes.status, 200);
    const townEvData = await townEvRes.json();
    assert.equal(townEvData.jurisdictionId, townId);
    assert.ok(townEvData.events.length > 0, `${townId} should have Town Council meetings`);
    assert.ok(
      townEvData.events.some((ev) => /town council/i.test(String(ev.body_name || ""))),
      `${townId} events should include Town Council body`
    );
    if (townId === "paradise") {
      const withItems = townEvData.events.find((ev) => ev.id === "civicclerk_paradise_1111") || townEvData.events[0];
      const briefRes = await worker.fetch(
        new Request(`https://civic-api.likulabs.com/v1/events/by-id/${encodeURIComponent(withItems.id)}/brief`),
        env
      );
      assert.equal(briefRes.status, 200);
      const briefData = await briefRes.json();
      assert.match(briefData.brief, /Town Council/);
      assert.ok((briefData.items || []).length > 0, "Paradise Town Council brief should include agenda items");
    }
  }
});

test("CIVIC-API-06: budget, ledger rollup, proposals, state cash, and filings return canonical records", async () => {
  const env = createEnv();

  const bRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/budget/mv"), env);
  assert.equal(bRes.status, 200);
  const bData = await bRes.json();
  assert.equal(bData.jurisdictionId, "mountain-view");
  assert.equal(bData.ledger, "packed");
  assert.equal(bData.unit, "usd");
  assert.ok(bData.rows.length > 0);
  assert.match(bData.note, /fiscal years ending 2022, 2023, and 2024/);
  assert.doesNotMatch(bData.note, /fiscal years ending .*2025/);

  for (const scoCity of ["paradise", "truckee"]) {
    const scoRes = await worker.fetch(new Request(`https://civic-api.likulabs.com/v1/budget/${scoCity}`), env);
    assert.equal(scoRes.status, 200);
    const scoData = await scoRes.json();
    assert.equal(scoData.jurisdictionId, scoCity);
    assert.equal(scoData.ledger, "packed");
    assert.ok(scoData.rows.some((r) => r.fiscal_year === 2025 && r.basis === "actual_reported"));
    assert.match(scoData.note, /fiscal years ending 2022, 2023, 2024, and 2025/);
  }

  const novatoRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/budget/novato"), env);
  assert.equal(novatoRes.status, 200);
  const novatoData = await novatoRes.json();
  assert.match(novatoData.note, /fiscal years ending 2023, 2024, and 2025/);
  assert.doesNotMatch(novatoData.note, /fiscal years ending .*2022/);

  const woodlandRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/budget/woodland"), env);
  assert.equal(woodlandRes.status, 200);
  const woodlandData = await woodlandRes.json();
  assert.match(woodlandData.note, /fiscal years ending 2022, 2024, and 2025/);
  assert.doesNotMatch(woodlandData.note, /fiscal years ending .*2023/);

  const lRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/ledger/sc_county?rollup=true"), env);
  assert.equal(lRes.status, 200);
  const lRows = await lRes.json();
  assert.ok(lRows.length > 25);

  const cashRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/state-cash"), env);
  assert.equal(cashRes.status, 200);
  const cashData = await cashRes.json();
  assert.equal(cashData.snapshot.state_code, "CA");
  assert.equal(cashData.snapshot.beginning_cash_label, "$49.8 billion");

  const filRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/filings/mountain-view"), env);
  assert.equal(filRes.status, 200);
  const filData = await filRes.json();
  assert.ok(filData.filings.length >= 3);

  const postProp = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/proposals", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        jurisdictionId: "mv",
        title: "Protected Bike Lane Pilot",
        description: "Install physical curbs on Castro St bike lanes.",
        cost_impact: 1.5,
        type: "Expenditure",
        category: "Infrastructure",
      }),
    }),
    env
  );
  assert.equal(postProp.status, 201);
});

test("CIVIC-API-07: /v1/ai/advisor enforces Contract A/B parity with zero-key D1 fallback, Spanish support, and guardrails", async () => {
  const env = createEnv();

  // Palo Alto verified citation
  const paRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        question: "What are the home occupation floor area rules?",
        jurisdictionId: "palo-alto",
        language: "en",
      }),
    }),
    env
  );
  assert.equal(paRes.status, 200);
  const paData = await paRes.json();
  assert.equal(paData.status, "answered");
  assert.equal(paData.sourceLanguage, "en");
  assert.equal(paData.requestedLanguage, "en");
  assert.ok(paData.citations.length >= 1);
  assert.equal(paData.citations[0].verified, true);
  assert.equal(paData.citations[0].sourceIsSectionSpecific, true);

  // Mountain View backyard hens via alias mv
  const mvRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        question: "How many chickens can I keep in my backyard?",
        jurisdictionId: "mv",
        language: "en",
      }),
    }),
    env
  );
  assert.equal(mvRes.status, 200);
  const mvData = await mvRes.json();
  assert.equal(mvData.status, "answered");
  assert.ok(mvData.citations.some((c) => c.sectionId.includes("5.47")));

  // Spanish retrieval -> sourceLanguage: "en", requestedLanguage: "es"
  const esRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        question: "¿Cuántas gallinas puedo tener en casa?",
        jurisdictionId: "mountain-view",
        language: "es",
      }),
    }),
    env
  );
  assert.equal(esRes.status, 200);
  const esData = await esRes.json();
  assert.equal(esData.status, "answered");
  assert.equal(esData.sourceLanguage, "en");
  assert.equal(esData.requestedLanguage, "es");

  // Unsupported language (zh) -> declined out_of_scope
  const zhRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        question: "我可以养几只鸡?",
        jurisdictionId: "mountain-view",
        language: "zh",
      }),
    }),
    env
  );
  assert.equal(zhRes.status, 200);
  const zhData = await zhRes.json();
  assert.equal(zhData.status, "declined");
  assert.equal(zhData.reason, "out_of_scope");
  assert.equal(zhData.attempts[0].failReason, "unsupported_language");

  // Voting advice -> declined voting_advice
  const voteRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        question: "Which ballot measure should I vote for?",
        jurisdictionId: "mountain-view",
      }),
    }),
    env
  );
  assert.equal(voteRes.status, 200);
  const voteData = await voteRes.json();
  assert.equal(voteData.status, "declined");
  assert.equal(voteData.reason, "voting_advice");

  // Not found -> Tier 1 + Tier 2 attempts
  const nfRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/ai/advisor", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        question: "quantum orbital propulsion telemetry regulations",
        jurisdictionId: "mountain-view",
      }),
    }),
    env
  );
  assert.equal(nfRes.status, 200);
  const nfData = await nfRes.json();
  assert.equal(nfData.status, "not_found");
  assert.equal(nfData.message, "I couldn't find this in the official code.");
  assert.ok(nfData.attempts.some((a) => a.tier === 1));
  assert.ok(nfData.attempts.some((a) => a.tier === 2));
});

test("CIVIC-API-08: /v1/geocode validates address length and proxies Census geocoder", async () => {
  const env = createEnv();

  const emptyRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/geocode"), env);
  assert.equal(emptyRes.status, 400);

  const longRes = await worker.fetch(
    new Request(`https://civic-api.likulabs.com/v1/geocode?address=${"a".repeat(185)}`),
    env
  );
  assert.equal(longRes.status, 400);

  const origFetch = globalThis.fetch;
  try {
    globalThis.fetch = async () =>
      new Response(
        JSON.stringify({
          result: {
            addressMatches: [
              {
                matchedAddress: "500 CASTRO ST, MOUNTAIN VIEW, CA, 94041",
                coordinates: { x: -122.0839, y: 37.3861 },
              },
            ],
          },
        }),
        { status: 200, headers: { "Content-Type": "application/json" } }
      );
    const okRes = await worker.fetch(
      new Request("https://civic-api.likulabs.com/v1/geocode?address=500%20Castro%20St,%20Mountain%20View,%20CA"),
      env
    );
    assert.equal(okRes.status, 200);
    const okData = await okRes.json();
    assert.equal(okData.lat, 37.3861);
    assert.equal(okData.lng, -122.0839);
    assert.equal(okData.matchedAddress, "500 CASTRO ST, MOUNTAIN VIEW, CA, 94041");

    globalThis.fetch = async () =>
      new Response(JSON.stringify({ result: { addressMatches: [] } }), {
        status: 200,
        headers: { "Content-Type": "application/json" },
      });
    const nfRes = await worker.fetch(
      new Request("https://civic-api.likulabs.com/v1/geocode?address=99999%20Nowhere"),
      env
    );
    assert.equal(nfRes.status, 404);
  } finally {
    globalThis.fetch = origFetch;
  }
});

test("CIVIC-API-09: /v1/config enforces strict AIza allowlist and rejects AQ. Express or non-Maps credentials", async () => {
  const unconfigured = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/config"), createEnv());
  assert.equal(unconfigured.status, 200);
  const uncfgData = await unconfigured.json();
  assert.equal(uncfgData.googleMapsApiKey, "");
  assert.equal(uncfgData.googleMapsEnabled, false);
  assert.equal(uncfgData.googleMapsKeyStatus, "unconfigured");

  // Whitespace-only key is treated as unconfigured
  const wsRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/config"),
    { ...createEnv(), GOOGLE_MAPS_API_KEY: "   \n\t  " }
  );
  assert.equal(wsRes.status, 200);
  const wsData = await wsRes.json();
  assert.equal(wsData.googleMapsApiKey, "");
  assert.equal(wsData.googleMapsEnabled, false);
  assert.equal(wsData.googleMapsKeyStatus, "unconfigured");

  // HEAD /v1/config returns 200 with empty body
  const headRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/config", { method: "HEAD" }),
    createEnv()
  );
  assert.equal(headRes.status, 200);
  assert.equal(await headRes.text(), "");

  for (const expressKey of [
    "AQ.ExampleExpressKeyNotValidForMapsJsApi1234567890abcd",
    "aq.lowercaseExpressKey1234567890abcd",
  ]) {
    const expressEnv = { ...createEnv(), GOOGLE_MAPS_API_KEY: expressKey };
    const expressRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/config"), expressEnv);
    assert.equal(expressRes.status, 200);
    const expressData = await expressRes.json();
    assert.equal(expressData.googleMapsApiKey, "");
    assert.equal(expressData.googleMapsEnabled, false);
    assert.equal(expressData.googleMapsKeyStatus, "incompatible_express_key");
  }

  const placeholderEnv = { ...createEnv(), GOOGLE_MAPS_API_KEY: "YOUR_GOOGLE_MAPS_API_KEY" };
  const placeholderRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/config"), placeholderEnv);
  assert.equal(placeholderRes.status, 200);
  const placeholderData = await placeholderRes.json();
  assert.equal(placeholderData.googleMapsApiKey, "");
  assert.equal(placeholderData.googleMapsEnabled, false);
  assert.equal(placeholderData.googleMapsKeyStatus, "unconfigured");

  // Strict allowlist: never echo non-AIza secrets or malformed keys publicly
  const disallowedKeys = [
    "ya29.a0ARrdaM_example_oauth_access_token_1234567890",
    ["sk", "live", "not_a_maps_key_placeholder_1234567890"].join("_"),
    "AIzaTooShort1234567890",
    `AIza${"a".repeat(29)}`,
    `AIza${"a".repeat(61)}`,
    `AIza${"a".repeat(30)} extra`,
    `AIza${"a".repeat(30)}.bad`,
    `AIza${"a".repeat(30)}+slash/`,
    `aiza${"a".repeat(35)}`,
  ];
  for (const badKey of disallowedKeys) {
    const badEnv = { ...createEnv(), GOOGLE_MAPS_API_KEY: badKey };
    const badRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/config"), badEnv);
    assert.equal(badRes.status, 200);
    const badData = await badRes.json();
    assert.equal(badData.googleMapsApiKey, "", `Must not echo invalid key format: ${badKey}`);
    assert.equal(badData.googleMapsEnabled, false);
    assert.equal(badData.googleMapsKeyStatus, "invalid_key_format");
  }

  const validEnv = {
    ...createEnv(),
    GOOGLE_MAPS_API_KEY: "  AIzaTestMapsJsKeyPlaceholder000000000000\n",
    GOOGLE_MAPS_MAP_ID: "civicbrief_prod_map_id",
  };
  const validRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/config"), validEnv);
  assert.equal(validRes.status, 200);
  const validData = await validRes.json();
  assert.equal(validData.googleMapsApiKey, "AIzaTestMapsJsKeyPlaceholder000000000000");
  assert.equal(validData.googleMapsMapId, "civicbrief_prod_map_id");
  assert.equal(validData.googleMapsEnabled, true);
  assert.equal(validData.googleMapsKeyStatus, "configured");

  // Boundary lengths: 30 and 60 chars after AIza with hyphens and underscores
  for (const boundaryKey of [`AIza${"a_".repeat(15)}`, `AIza${"B-".repeat(30)}`]) {
    const bRes = await worker.fetch(
      new Request("https://civic-api.likulabs.com/v1/config"),
      { ...createEnv(), GOOGLE_MAPS_API_KEY: boundaryKey }
    );
    assert.equal(bRes.status, 200);
    const bData = await bRes.json();
    assert.equal(bData.googleMapsApiKey, boundaryKey);
    assert.equal(bData.googleMapsEnabled, true);
    assert.equal(bData.googleMapsKeyStatus, "configured");
  }
});

test("CIVIC-API-10: /v1/sync/status, protected /v1/admin/sync/trigger, and Cron Workflow routing", async () => {
  const statusRes = await worker.fetch(new Request("https://civic-api.likulabs.com/v1/sync/status"), createEnv());
  assert.equal(statusRes.status, 200);
  const statusJson = await statusRes.json();
  assert.equal(statusJson.ok, true);
  assert.equal(statusJson.engine, "cloudflare-workflows");
  assert.equal(statusJson.configuredFeeds, CIVIC_SYNC_FEEDS.length);
  assert.ok(statusJson.configuredFeeds >= 62, "Expected at least 62 official CA feeds configured");
  assert.ok(statusJson.coverage.cities_with_local_rso >= 13, "Expected >= 13 CA cities with verified local RSO");

  // Unconfigured token returns 503
  const uncfgRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/admin/sync/trigger", { method: "POST" }),
    createEnv()
  );
  assert.equal(uncfgRes.status, 503);

  // Wrong token returns 401
  const createdInstances = [];
  const workflowEnv = {
    ...createEnv(),
    SYNC_ADMIN_TOKEN: "test-admin-sync-secret-12345",
    CIVIC_SYNC_WORKFLOW: {
      async create(opts) {
        createdInstances.push(opts);
        return { id: opts.id, async status() { return { status: "queued" }; } };
      },
      async get(id) {
        return { id, async status() { return { status: "complete" }; } };
      },
    },
  };

  const badAuthRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/admin/sync/trigger", {
      method: "POST",
      headers: { Authorization: "Bearer wrong-secret" },
    }),
    workflowEnv
  );
  assert.equal(badAuthRes.status, 401);

  // Valid token returns 202 and starts Workflow instance
  const okTriggerRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/admin/sync/trigger", {
      method: "POST",
      headers: {
        Authorization: "Bearer test-admin-sync-secret-12345",
        "Content-Type": "application/json",
      },
      body: JSON.stringify({ scope: "meetings", cities: ["paradise", "truckee"] }),
    }),
    workflowEnv
  );
  assert.equal(okTriggerRes.status, 202);
  const triggerData = await okTriggerRes.json();
  assert.equal(triggerData.ok, true);
  assert.equal(triggerData.scope, "meetings");
  assert.equal(createdInstances.length, 1);
  assert.deepEqual(createdInstances[0].params.cities, ["paradise", "truckee"]);

  // Cron trigger routing: weekday -> meetings, Sunday -> all (meetings + SCO)
  const weekdayRun = await handleScheduledSync({ cron: "0 17 * * MON-FRI", scheduledTime: Date.now() }, workflowEnv);
  assert.equal(weekdayRun.ok, true);
  assert.equal(weekdayRun.scope, "meetings");

  const sundayRun = await handleScheduledSync({ cron: "0 13 * * SUN", scheduledTime: Date.now() }, workflowEnv);
  assert.equal(sundayRun.ok, true);
  assert.equal(sundayRun.scope, "all");

  // Protected direct-to-D1 push ingest for Legistar/CivicClerk runners
  const badPushRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/admin/sync/ingest", {
      method: "POST",
      headers: { Authorization: "Bearer wrong", "Content-Type": "application/json" },
      body: JSON.stringify({ events: [] }),
    }),
    workflowEnv
  );
  assert.equal(badPushRes.status, 401);

  const okPushRes = await worker.fetch(
    new Request("https://civic-api.likulabs.com/v1/admin/sync/ingest", {
      method: "POST",
      headers: {
        Authorization: "Bearer test-admin-sync-secret-12345",
        "Content-Type": "application/json",
      },
      body: JSON.stringify({
        triggerSource: "github-actions-push",
        feedsAttempted: 1,
        feedsSucceeded: 1,
        events: [
          {
            id: "legistar_sacramento_999999",
            jurisdictionId: "sacramento",
            bodyName: "City Council",
            title: "Regular City Council Meeting",
            startsAt: "2026-12-31 17:00",
            location: "915 I Street, Sacramento, CA",
            agendaUrl: "https://sacramento.legistar.com/Calendar.aspx",
            packetUrl: null,
            commentDeadline: null,
            source: "legistar",
            sourceEventId: "sacramento_999999",
            rawJson: "{}",
          },
        ],
        items: [],
        votes: [],
      }),
    }),
    workflowEnv
  );
  assert.equal(okPushRes.status, 200);
  const pushData = await okPushRes.json();
  assert.equal(pushData.ok, true);
  assert.equal(pushData.events, 1);
});

test("CIVIC-API-11: Cloudflare sync adapters enforce Town/City Council gates, staff exclusion & non-destructive D1 upsert", async () => {
  assert.equal(isFullCityCouncil("Town Council"), true);
  assert.equal(isFullCityCouncil("City Council"), true);
  assert.equal(isFullCityCouncil("Town Council Finance Committee"), false);
  assert.equal(isFullCityCouncil("City Council Audit Committee"), false);

  assert.equal(isStaffName("Town Clerk"), true);
  assert.equal(isStaffName("Town Manager"), true);
  assert.equal(isStaffName("City Staff"), true);
  assert.equal(isStaffName("Stafford Smith"), false);

  assert.equal(officialRecordUrl("https://paradiseca.portal.civicclerk.com/event/12/files"), "https://paradiseca.portal.civicclerk.com/event/12/files");
  assert.equal(officialRecordUrl("https://evil.example.com/fake"), null);

  const isolatedDb = createMockD1();
  const mockFetch = async (url) => {
    const u = String(url);
    if (u.includes("paradiseca.api.civicclerk.com/v1/EventCategories")) {
      return new Response(
        JSON.stringify({ value: [{ id: 10, categoryDesc: "Town Council", isPublic: 1 }] }),
        { status: 200 }
      );
    }
    if (u.includes("paradiseca.api.civicclerk.com/v1/Events/GetEventsList")) {
      return new Response(
        JSON.stringify({
          items: [
            {
              id: 999001,
              agendaId: 5001,
              categoryName: "Town Council",
              eventName: "Town Council Regular Meeting",
              startDateTime: "2026-12-31T18:00:00Z",
              publishedFiles: [],
            },
          ],
        }),
        { status: 200 }
      );
    }
    if (u.includes("paradiseca.api.civicclerk.com/v1/Meetings/5001")) {
      return new Response(
        JSON.stringify({
          items: [
            {
              id: 7701,
              agendaObjectItemName: "Adopt Annual Wildfire Mitigation Update",
              agendaObjItemStatusName: "Action",
              minutesItemVotes: [
                { yesVotes: ["Steve Crowder", "Town Clerk"], noVotes: [], abstainVotes: [] },
              ],
            },
          ],
        }),
        { status: 200 }
      );
    }
    return new Response("Not Found", { status: 500 });
  };

  const batchSummary = await syncFeedBatch(
    isolatedDb,
    [
      { vendor: "civicclerk", jurisdictionId: "paradise", tenant: "paradiseca" },
      { vendor: "primegov", jurisdictionId: "fremont", origin: "https://fremont.primegov.com" },
    ],
    "2026-12-30",
    mockFetch
  );

  assert.equal(batchSummary.attempted, 2);
  assert.equal(batchSummary.succeeded, 1);
  assert.deepEqual(batchSummary.failedIds, ["fremont"]);
  assert.equal(batchSummary.eventsUpserted, 1);
  assert.equal(batchSummary.agendaItemsUpserted, 1);
  assert.equal(batchSummary.votesUpserted, 1, "Town Clerk must be excluded while Councilmember vote is stored");

  // Verify San Francisco & Oakland now have local RSO ordinances in D1
  for (const citySlug of ["san-francisco", "oakland", "berkeley", "alameda", "sacramento", "concord", "antioch"]) {
    const briefRes = await worker.fetch(
      new Request(`https://civic-api.likulabs.com/v1/jurisdictions/${citySlug}/brief`),
      createEnv()
    );
    assert.equal(briefRes.status, 200);
    const briefData = await briefRes.json();
    assert.ok(briefData.jurisdiction.rent_json, `Expected local rent_json for ${citySlug}`);
  }
});
