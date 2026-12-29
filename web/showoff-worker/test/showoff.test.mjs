import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { DatabaseSync } from "node:sqlite";
import { fileURLToPath } from "node:url";
import worker, { ShowoffRoomDO } from "../src/index.ts";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WORKER_DIR = path.resolve(__dirname, "..");

function createMockD1({ applyMigration = false } = {}) {
  const sqlite = new DatabaseSync(":memory:");
  if (applyMigration) {
    // Build pre-migration tables without new columns, then execute 0002_studio_columns.sql
    sqlite.exec(`
      PRAGMA foreign_keys = ON;
      CREATE TABLE decks (
        id TEXT PRIMARY KEY,
        owner_user_id TEXT NOT NULL,
        owner_name TEXT NOT NULL,
        title TEXT NOT NULL,
        mode TEXT NOT NULL DEFAULT 'presentation' CHECK (mode IN ('presentation', 'livestream', 'lesson')),
        subject_tag TEXT NOT NULL DEFAULT 'General',
        stream_url TEXT,
        slides_json TEXT NOT NULL,
        is_public INTEGER NOT NULL DEFAULT 1,
        created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
        updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
      );
      CREATE TABLE live_rooms (
        room_code TEXT PRIMARY KEY,
        deck_id TEXT NOT NULL REFERENCES decks(id) ON DELETE CASCADE,
        host_user_id TEXT NOT NULL,
        host_name TEXT NOT NULL,
        title TEXT NOT NULL,
        mode TEXT NOT NULL DEFAULT 'presentation' CHECK (mode IN ('presentation', 'livestream', 'lesson')),
        status TEXT NOT NULL DEFAULT 'live' CHECK (status IN ('live', 'ended')),
        active_slide_index INTEGER NOT NULL DEFAULT 0,
        stream_url TEXT,
        created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
        updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
      );
      CREATE TABLE room_polls (
        id TEXT PRIMARY KEY,
        room_code TEXT NOT NULL REFERENCES live_rooms(room_code) ON DELETE CASCADE,
        question TEXT NOT NULL,
        options_json TEXT NOT NULL,
        votes_json TEXT NOT NULL,
        status TEXT NOT NULL DEFAULT 'open' CHECK (status IN ('open', 'closed')),
        created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
      );
      CREATE TABLE room_questions (
        id TEXT PRIMARY KEY,
        room_code TEXT NOT NULL REFERENCES live_rooms(room_code) ON DELETE CASCADE,
        author_name TEXT NOT NULL,
        body TEXT NOT NULL,
        upvotes INTEGER NOT NULL DEFAULT 1,
        status TEXT NOT NULL DEFAULT 'open' CHECK (status IN ('open', 'pinned', 'answered')),
        created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
      );
      CREATE TABLE room_captions (
        id TEXT PRIMARY KEY,
        room_code TEXT NOT NULL REFERENCES live_rooms(room_code) ON DELETE CASCADE,
        speaker_name TEXT NOT NULL,
        text TEXT NOT NULL,
        created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
      );
    `);
    sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "migrations", "0002_studio_columns.sql"), "utf8"));
  } else {
    sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "schema.sql"), "utf8"));
  }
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

function createMockDoInstance() {
  const sqlite = new DatabaseSync(":memory:");
  const sockets = [];
  const state = {
    blockConcurrencyWhile(fn) {
      return fn();
    },
    acceptWebSocket(ws) {
      sockets.push(ws);
    },
    getWebSockets() {
      return sockets.filter((s) => !s.closed);
    },
    storage: {
      sql: {
        exec(sql, ...params) {
          const trimmed = sql.trim();
          if (/^SELECT\b/i.test(trimmed)) {
            const rows = sqlite.prepare(trimmed).all(...params);
            return { toArray: () => rows };
          }
          if (params.length > 0) {
            sqlite.prepare(trimmed).run(...params);
          } else {
            sqlite.exec(trimmed);
          }
          return { toArray: () => [] };
        },
      },
    },
  };
  const doInstance = new ShowoffRoomDO(state);
  return { doInstance, state, sockets };
}

function createEnv(authUser = null, options = {}) {
  const doMap = new Map();
  const getDo = (name) => {
    if (!doMap.has(name)) {
      doMap.set(name, createMockDoInstance());
    }
    return doMap.get(name);
  };

  return {
    SHOWOFF_DB: createMockD1({ applyMigration: Boolean(options.applyMigration) }),
    SHOWOFF_ROOM: {
      idFromName(name) {
        return name;
      },
      get(name) {
        const entry = getDo(name);
        return {
          fetch(url, init) {
            const req = url instanceof Request ? url : new Request(url, init);
            return entry.doInstance.fetch(req);
          },
        };
      },
    },
    AUTH_SERVICE: {
      async fetch() {
        return new Response(
          JSON.stringify(authUser ? { authenticated: true, user: authUser } : { authenticated: false, user: null }),
          { status: 200, headers: { "Content-Type": "application/json" } }
        );
      },
    },
    GEMINI_API_KEY: options.geminiKey,
    _doMap: doMap,
  };
}

test("SHOWOFF-API-01: health, starter decks, and live DEMO01/CLASS1 rooms with studio fields work out of the box", async () => {
  const env = createEnv(null, { applyMigration: true });
  const hRes = await worker.fetch(new Request("https://showoff-api.likulabs.com/health"), env);
  assert.equal(hRes.status, 200);
  const h = await hRes.json();
  assert.equal(h.ok, true);
  assert.ok(h.decks >= 3);

  const roomRes = await worker.fetch(new Request("https://showoff-api.likulabs.com/v1/rooms/CLASS1"), env);
  assert.equal(roomRes.status, 200);
  const roomData = await roomRes.json();
  assert.equal(roomData.room.mode, "lesson");
  assert.equal(roomData.room.captionsEnabled, true);
  assert.equal(roomData.room.activeInteraction, "none");
  assert.equal(roomData.room.pinnedQuestionId, null);
  assert.equal(roomData.room.pollResultsVisible, true);
  assert.equal(roomData.room.activeHint, null);
  assert.equal(roomData.room.activeDrilldown, null);
  assert.equal(roomData.room.announcement, null);
  assert.ok(roomData.polls.length >= 1);
  assert.equal(roomData.polls[0].resultsVisible, true);
  assert.ok(roomData.questions.length >= 1);
  assert.equal(roomData.questions[0].escalated_from_ai, false);
  assert.equal(roomData.questions[0].dismissed_at, null);
});

test("SHOWOFF-API-02: audience poll vote, Q&A submission, upvote, hand raise & reactions (including heart) persist cleanly", async () => {
  const env = createEnv();
  const voteRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms/DEMO01/polls/poll_demo_01/vote", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ optionIndex: 1 }),
    }),
    env
  );
  assert.equal(voteRes.status, 200);
  const v = await voteRes.json();
  assert.equal(v.votes[1], 10);

  const qRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms/DEMO01/questions", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ authorName: "Sam", body: "Can we embed a YouTube livestream here?", escalatedFromAi: true }),
    }),
    env
  );
  assert.equal(qRes.status, 201);
  const qJson = await qRes.json();
  assert.equal(qJson.escalated_from_ai, true);

  const handRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms/DEMO01/hands", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ participantId: "stu-1", displayName: "Sam", raised: true }),
    }),
    env
  );
  assert.equal(handRes.status, 200);
  const hData = await handRes.json();
  assert.equal(hData.hands.length, 1);

  const heartRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms/DEMO01/reactions", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ emoji: "❤️" }),
    }),
    env
  );
  assert.equal(heartRes.status, 200);
  const heartJson = await heartRes.json();
  assert.equal(heartJson.reactions["❤️"], 1);
});

test("SHOWOFF-API-03: rich decks (PUT/GET), image slides without title, inline room launch, and <= 850 KB 413 guard", async () => {
  const env = createEnv({ id: "teacher-1", email: "teacher@school.edu", displayName: "Ms. Rivera" });
  const headers = { Cookie: "likulabs_session=abc", "Content-Type": "application/json" };

  // Rich slide creation including an imported-image slide with no title
  const createDeck = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/decks", {
      method: "POST",
      headers,
      body: JSON.stringify({
        title: "AP Biology: Cellular Respiration",
        mode: "lesson",
        subjectTag: "Biology",
        slides: [
          {
            id: "s-1",
            kind: "authored-slide",
            template: "code-focus",
            title: "Glycolysis Overview",
            subtitle: "Glucose to Pyruvate",
            body: "Ten enzymatic steps in the cytosol.",
            bullets: ["Net 2 ATP", "Net 2 NADH"],
            code: "glucose + 2 NAD+ -> 2 pyruvate + 2 NADH + 2 ATP",
            notes: "Highlight net ATP yield.",
            cue: "Ask class for ATP count",
          },
          {
            id: "s-img",
            kind: "imported-image",
            template: "image-caption",
            title: "",
            coverSrc: "https://showoff.likulabs.com/diagrams/mitochondria.png",
            notes: "Diagram of cristae.",
          },
        ],
      }),
    }),
    env
  );
  assert.equal(createDeck.status, 201);
  const deck = await createDeck.json();
  assert.equal(deck.slides.length, 2);
  assert.equal(deck.slides[0].template, "code-focus");
  assert.deepEqual(deck.slides[0].bullets, ["Net 2 ATP", "Net 2 NADH"]);
  assert.equal(deck.slides[1].kind, "imported-image");
  assert.equal(deck.slides[1].title, "Slide 2");
  assert.equal(deck.slides[1].coverSrc, "https://showoff.likulabs.com/diagrams/mitochondria.png");

  // GET /v1/decks/:id
  const getDeck = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/decks/${deck.id}`, { headers }),
    env
  );
  assert.equal(getDeck.status, 200);
  const getDeckJson = await getDeck.json();
  assert.equal(getDeckJson.deck.isOwner, true);
  assert.equal(getDeckJson.deck.slides[1].title, "Slide 2");

  // PUT /v1/decks/:id
  const putDeck = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/decks/${deck.id}`, {
      method: "PUT",
      headers,
      body: JSON.stringify({
        title: "AP Biology: Cellular Respiration v2",
        slides: [...deck.slides, { kind: "live-capture", posterSrc: "data:image/png;base64,iVBORw0KGgo=" }],
      }),
    }),
    env
  );
  assert.equal(putDeck.status, 200);
  const putJson = await putDeck.json();
  assert.equal(putJson.title, "AP Biology: Cellular Respiration v2");
  assert.equal(putJson.slides.length, 3);
  assert.equal(putJson.slides[2].title, "Slide 3");

  // 413 Payload Too Large (> 850 KB)
  const hugeData = "data:image/jpeg;base64," + "A".repeat(880_000);
  const tooBigRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/decks", {
      method: "POST",
      headers,
      body: JSON.stringify({
        title: "Too Heavy Deck",
        slides: [{ kind: "imported-image", coverSrc: hugeData }],
      }),
    }),
    env
  );
  assert.equal(tooBigRes.status, 413);

  // Launch room via inline deck payload
  const inlineLaunch = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms", {
      method: "POST",
      headers,
      body: JSON.stringify({
        title: "Inline Quick Live",
        mode: "presentation",
        slides: [{ title: "Welcome", body: "Live inline deck!" }],
      }),
    }),
    env
  );
  assert.equal(inlineLaunch.status, 201);
  const room = await inlineLaunch.json();
  assert.match(room.roomCode, /^[A-Z0-9]{6}$/);
  assert.ok(room.deckId.startsWith("deck_"));
});

test("SHOWOFF-API-04: room sync, system_likulabs protection, end/delete room, poll & question moderation, and hands clear/lower", async () => {
  const owner = { id: "host-1", email: "host@likulabs.com", displayName: "Host One" };
  const intruder = { id: "other-2", email: "other@likulabs.com", displayName: "Other" };
  const env = createEnv(owner);
  const hostHeaders = { Cookie: "likulabs_session=host", "Content-Type": "application/json" };

  // Create owned room
  const launch = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms", {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        title: "Owner Studio Room",
        slides: [{ title: "Intro", body: "Initial slide" }],
      }),
    }),
    env
  );
  const { roomCode } = await launch.json();

  // Sync runtime + slides on owned room
  const syncRes = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/sync`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        activeSlideIndex: 0,
        activeInteraction: "hint",
        captionsEnabled: false,
        pollResultsVisible: false,
        activeHint: { title: "Tip", body: "Watch this diagram" },
        announcement: "Q&A closes in 5 minutes",
        slides: [{ title: "Intro Updated", body: "Updated body" }],
      }),
    }),
    env
  );
  assert.equal(syncRes.status, 200);
  const synced = await syncRes.json();
  assert.equal(synced.room.captionsEnabled, false);
  assert.equal(synced.room.activeInteraction, "hint");
  assert.equal(synced.room.announcement, "Q&A closes in 5 minutes");
  assert.equal(synced.room.slides[0].title, "Intro Updated");

  // Guard: system_likulabs demo room cannot mutate decks.slides_json or be ended
  const demoSlideMutate = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms/DEMO01/sync", {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ slides: [{ title: "Hacked" }] }),
    }),
    env
  );
  assert.equal(demoSlideMutate.status, 403);

  const demoEnd = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms/DEMO01/end", {
      method: "POST",
      headers: hostHeaders,
    }),
    env
  );
  assert.equal(demoEnd.status, 403);

  // Poll status & visibility
  const createPoll = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/polls`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ question: "Ready to proceed?", options: ["Yes", "More examples"] }),
    }),
    env
  );
  const poll = await createPoll.json();
  const pollStatus = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/polls/${poll.id}/status`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ status: "closed", resultsVisible: false }),
    }),
    env
  );
  assert.equal(pollStatus.status, 200);
  const psJson = await pollStatus.json();
  assert.equal(psJson.status, "closed");
  assert.equal(psJson.resultsVisible, false);

  // Question moderation: pin -> answer -> dismiss
  const q1 = await (
    await worker.fetch(
      new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/questions`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ authorName: "Ada", body: "What is the time complexity?" }),
      }),
      env
    )
  ).json();

  const pinRes = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/questions/${q1.id}/status`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ status: "pinned" }),
    }),
    env
  );
  assert.equal(pinRes.status, 200);

  const ansRes = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/questions/${q1.id}/status`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ status: "answered", answerText: "It runs in O(n log n)." }),
    }),
    env
  );
  assert.equal(ansRes.status, 200);
  const ansJson = await ansRes.json();
  assert.equal(ansJson.answerText, "It runs in O(n log n).");

  const dismissRes = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/questions/${q1.id}/status`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ status: "dismissed" }),
    }),
    env
  );
  assert.equal(dismissRes.status, 200);
  const roomAfterDismiss = await (
    await worker.fetch(new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}`), env)
  ).json();
  assert.equal(roomAfterDismiss.questions.length, 0);

  // Hands lower & clear + non-host auth block BEFORE DO
  await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/hands`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ participantId: "p1", displayName: "P1", raised: true }),
    }),
    env
  );
  await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/hands`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ participantId: "p2", displayName: "P2", raised: true }),
    }),
    env
  );

  // Swap AUTH_SERVICE to intruder & verify 403 before DO mutation
  env.AUTH_SERVICE = {
    async fetch() {
      return new Response(JSON.stringify({ authenticated: true, user: intruder }), {
        status: 200,
        headers: { "Content-Type": "application/json" },
      });
    },
  };
  const intruderLower = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/hands/p1/lower`, {
      method: "POST",
      headers: hostHeaders,
    }),
    env
  );
  assert.equal(intruderLower.status, 403);
  const intruderClear = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/hands/clear`, {
      method: "POST",
      headers: hostHeaders,
    }),
    env
  );
  assert.equal(intruderClear.status, 403);

  // Restore owner & lower p1 then clear all
  env.AUTH_SERVICE = {
    async fetch() {
      return new Response(JSON.stringify({ authenticated: true, user: owner }), {
        status: 200,
        headers: { "Content-Type": "application/json" },
      });
    },
  };
  const lowerP1 = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/hands/p1/lower`, {
      method: "POST",
      headers: hostHeaders,
    }),
    env
  );
  assert.equal(lowerP1.status, 200);
  const lowerJson = await lowerP1.json();
  assert.equal(lowerJson.hands.length, 1);
  assert.equal(lowerJson.hands[0].participantId, "p2");

  const clearAll = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/hands/clear`, {
      method: "POST",
      headers: hostHeaders,
    }),
    env
  );
  assert.equal(clearAll.status, 200);
  assert.equal((await clearAll.json()).hands.length, 0);

  // End owned room
  const endRes = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/end`, {
      method: "POST",
      headers: hostHeaders,
    }),
    env
  );
  assert.equal(endRes.status, 200);
  assert.equal((await endRes.json()).status, "ended");
});

test("SHOWOFF-API-05: AI endpoints (/v1/ai/outline-to-deck, /v1/ai/ask-subject, /v1/ai/parse-slide) work cleanly with zero-key fallback", async () => {
  const env = createEnv();

  const outlineRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/ai/outline-to-deck", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        topic: "Intro to Fourier Series",
        outline: "1. Periodic signals\n2. Sine & cosine basis\n3. Harmonic spectrum",
        mode: "lesson",
        slideCount: 3,
      }),
    }),
    env
  );
  assert.equal(outlineRes.status, 200);
  const outlineJson = await outlineRes.json();
  assert.equal(outlineJson.ok, true);
  assert.equal(outlineJson.source, "fallback");
  assert.equal(outlineJson.slides.length, 3);
  assert.ok(outlineJson.slides[0].notes.length > 0);

  const askRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/ai/ask-subject", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        roomCode: "CLASS1",
        slideIndex: 0,
        question: "What is the difference between fundamental frequency and harmonic overtones?",
      }),
    }),
    env
  );
  assert.equal(askRes.status, 200);
  const askJson = await askRes.json();
  assert.equal(askJson.ok, true);
  assert.equal(askJson.source, "fallback");
  assert.equal(askJson.canEscalate, true);
  assert.equal(askJson.groundedOn.hasNotes, true);
  assert.match(askJson.answer, /Sound Musical|harmonic|overtones/i);

  const parseRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/ai/parse-slide", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        slideTitle: "Standing Waves",
        slideBody: "Nodes and antinodes on a vibrating string.",
        slideNotes: "Demonstrate second harmonic.",
      }),
    }),
    env
  );
  assert.equal(parseRes.status, 200);
  const parseJson = await parseRes.json();
  assert.ok(Array.isArray(parseJson.semanticLabels) && parseJson.semanticLabels.length >= 2);
  assert.ok(Array.isArray(parseJson.regions) && parseJson.regions.length >= 1);
});

test("SHOWOFF-API-06: CORS origin allowlist & ShowoffRoomDO WebSocket message/error handlers", async () => {
  const env = createEnv();

  const allowedOrigins = [
    "https://showoff.likulabs.com",
    "https://www.likulabs.com",
    "https://likulabs.com",
    "https://apollo.likulabs.com",
    "https://civicbrief.likulabs.com",
    "https://studio.likulabs.com",
    "https://preview-abc.likulabs-showoff.pages.dev",
  ];
  for (const origin of allowedOrigins) {
    const res = await worker.fetch(
      new Request("https://showoff-api.likulabs.com/health", { headers: { Origin: origin } }),
      env
    );
    assert.equal(res.headers.get("Access-Control-Allow-Origin"), origin);
  }

  for (const blocked of ["https://evil.example.com", "http://localhost:3000", "https://fake-likulabs.com"]) {
    const res = await worker.fetch(
      new Request("https://showoff-api.likulabs.com/health", { headers: { Origin: blocked } }),
      env
    );
    assert.equal(res.headers.get("Access-Control-Allow-Origin"), null);
  }

  // Test ShowoffRoomDO webSocketMessage and webSocketError directly
  const { doInstance, sockets } = createMockDoInstance();
  const sentMessages = [];
  const mockWs = {
    closed: false,
    send(msg) {
      sentMessages.push(JSON.parse(msg));
    },
    close() {
      this.closed = true;
    },
  };
  sockets.push(mockWs);

  doInstance.webSocketMessage(mockWs, JSON.stringify({ type: "ping" }));
  assert.equal(sentMessages.at(-1)?.type, "pong");

  // Malformed WS payload must not throw
  doInstance.webSocketMessage(mockWs, "{not-valid-json");

  // webSocketError closes socket and broadcasts presence
  doInstance.webSocketError(mockWs, new Error("socket reset"));
  assert.equal(mockWs.closed, true);
});

test("SHOWOFF-API-07: /slide safely defaults non-numeric slideIndex and /sync returns 413 on oversized activeHint or activeDrilldown", async () => {
  const owner = { id: "host-p2", email: "host-p2@likulabs.com", displayName: "Host P2" };
  const env = createEnv(owner);
  const hostHeaders = { Cookie: "likulabs_session=hostp2", "Content-Type": "application/json" };

  const launch = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms", {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        title: "Boundary Guard Room",
        slides: [{ title: "Slide 1" }, { title: "Slide 2" }, { title: "Slide 3" }],
      }),
    }),
    env
  );
  assert.equal(launch.status, 201);
  const { roomCode } = await launch.json();

  // Valid numeric slideIndex still advances cleanly
  const validSlide = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/slide`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({ slideIndex: 2 }),
    }),
    env
  );
  assert.equal(validSlide.status, 200);
  assert.equal((await validSlide.json()).activeSlideIndex, 2);

  // Non-numeric / non-finite slideIndex must not cause a D1 500 error and defaults to 0
  for (const badSlideIndex of ["not-a-number", "Infinity", null, -5]) {
    const res = await worker.fetch(
      new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/slide`, {
        method: "POST",
        headers: hostHeaders,
        body: JSON.stringify({ slideIndex: badSlideIndex }),
      }),
      env
    );
    assert.equal(res.status, 200);
    assert.equal((await res.json()).activeSlideIndex, 0);
  }

  // Baseline valid hint & drilldown persist cleanly
  const baselineSync = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/sync`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        activeHint: { title: "Keep me", body: "Valid hint" },
        activeDrilldown: { title: "Keep drilldown", steps: ["Step 1"] },
      }),
    }),
    env
  );
  assert.equal(baselineSync.status, 200);

  // Oversized activeHint (> 4000 UTF-8 bytes) returns 413 without truncating JSON
  const oversizedHint = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/sync`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        activeHint: { body: "A".repeat(4001) },
      }),
    }),
    env
  );
  assert.equal(oversizedHint.status, 413);

  // Multi-byte UTF-8 string whose JS char length < 4000 but UTF-8 byte length > 4000 also returns 413
  const multibyteHint = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/sync`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        activeHint: { body: "😀".repeat(1005) },
      }),
    }),
    env
  );
  assert.equal(multibyteHint.status, 413);

  // Oversized activeDrilldown (> 6000 UTF-8 bytes) returns 413 cleanly
  const oversizedDrilldown = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}/sync`, {
      method: "POST",
      headers: hostHeaders,
      body: JSON.stringify({
        activeDrilldown: { body: "B".repeat(6001) },
      }),
    }),
    env
  );
  assert.equal(oversizedDrilldown.status, 413);

  // Verify existing room state remained valid and untouched after 413 rejections
  const roomAfter = await (
    await worker.fetch(new Request(`https://showoff-api.likulabs.com/v1/rooms/${roomCode}`), env)
  ).json();
  assert.deepEqual(roomAfter.room.activeHint, { title: "Keep me", body: "Valid hint" });
  assert.deepEqual(roomAfter.room.activeDrilldown, { title: "Keep drilldown", steps: ["Step 1"] });
});

test("SHOWOFF-API-08: rich Studio slide fields (themes, metrics, quotes, SVG charts, typography) persist cleanly and strip invalid enums", async () => {
  const owner = { id: "user-rich", email: "presenter@likulabs.com", displayName: "Presenter" };
  const env = createEnv(owner);
  const headers = { "Content-Type": "application/json", Cookie: "likulabs_session=rich-ok" };

  const createRes = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/decks", {
      method: "POST",
      headers,
      body: JSON.stringify({
        title: "Rich Visual Deck",
        mode: "presentation",
        subjectTag: "Design",
        slides: [
          {
            kind: "authored-slide",
            template: "metrics",
            title: "Q4 Growth Snapshot",
            eyebrow: "EXECUTIVE METRICS",
            theme: "chalkboard-lesson",
            align: "left",
            titleScale: "display",
            backdrop: "dots",
            transition: "slide",
            showSlideNumber: true,
            callout: "Retention rose 18% after hands-free live studio launched.",
            metrics: [
              { value: "98.4%", label: "Attendance Sync", delta: "+12%" },
              { value: "2.4ms", label: "Gesture Latency", delta: "-40%" },
            ],
            chart: {
              title: "Audience Engagement by Format",
              type: "bar",
              items: [
                { label: "Live Polls", value: 84, unit: "%" },
                { label: "Subject AI", value: 92, unit: "%" },
              ],
            },
          },
          {
            kind: "authored-slide",
            template: "quote",
            title: "Great software gets out of the way of the speaker.",
            quoteAuthor: "LikuLabs Studio",
            quoteRole: "Design Principle",
            theme: "invalid-theme-ignored",
            backdrop: "bad-backdrop",
          },
        ],
      }),
    }),
    env
  );
  assert.equal(createRes.status, 201);
  const created = await createRes.json();

  const fetchRes = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/decks/${created.id}`, { headers }),
    env
  );
  assert.equal(fetchRes.status, 200);
  const { deck } = await fetchRes.json();
  assert.equal(deck.slides.length, 2);

  const s0 = deck.slides[0];
  assert.equal(s0.template, "metrics");
  assert.equal(s0.theme, "chalkboard-lesson");
  assert.equal(s0.eyebrow, "EXECUTIVE METRICS");
  assert.equal(s0.titleScale, "display");
  assert.equal(s0.backdrop, "dots");
  assert.equal(s0.transition, "slide");
  assert.equal(s0.showSlideNumber, true);
  assert.equal(s0.metrics.length, 2);
  assert.equal(s0.metrics[0].value, "98.4%");
  assert.equal(s0.chart.type, "bar");
  assert.equal(s0.chart.items[1].value, 92);

  const s1 = deck.slides[1];
  assert.equal(s1.template, "quote");
  assert.equal(s1.quoteAuthor, "LikuLabs Studio");
  assert.equal(s1.theme, undefined);
  assert.equal(s1.backdrop, undefined);
});
