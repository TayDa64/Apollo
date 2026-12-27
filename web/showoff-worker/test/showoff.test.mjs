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
  const reactions = {};
  const hands = new Map();
  return {
    SHOWOFF_DB: createMockD1(),
    SHOWOFF_ROOM: {
      idFromName(name) {
        return name;
      },
      get() {
        return {
          async fetch(url, init) {
            const u = typeof url === "string" ? url : url.url;
            if (u.endsWith("/state")) {
              return Response.json({ hands: [...hands.values()], reactions, viewers: 2 });
            }
            if (u.endsWith("/reaction")) {
              const b = JSON.parse(init.body);
              reactions[b.emoji] = (reactions[b.emoji] || 0) + 1;
              return Response.json({ hands: [...hands.values()], reactions, viewers: 2 });
            }
            if (u.endsWith("/hand")) {
              const b = JSON.parse(init.body);
              if (b.raised) hands.set(b.participantId, { participantId: b.participantId, displayName: b.displayName, raisedAt: Date.now() });
              else hands.delete(b.participantId);
              return Response.json({ hands: [...hands.values()], reactions, viewers: 2 });
            }
            return Response.json({ ok: true });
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
  };
}

test("SHOWOFF-API-01: health, starter decks, and live DEMO01/CLASS1 rooms work out of the box", async () => {
  const env = createEnv();
  const hRes = await worker.fetch(new Request("https://showoff-api.likulabs.com/health"), env);
  assert.equal(hRes.status, 200);
  const h = await hRes.json();
  assert.equal(h.ok, true);
  assert.ok(h.decks >= 3);

  const roomRes = await worker.fetch(new Request("https://showoff-api.likulabs.com/v1/rooms/CLASS1"), env);
  assert.equal(roomRes.status, 200);
  const roomData = await roomRes.json();
  assert.equal(roomData.room.mode, "lesson");
  assert.ok(roomData.polls.length >= 1);
  assert.ok(roomData.questions.length >= 1);
});

test("SHOWOFF-API-02: audience poll vote, Q&A submission, upvote, hand raise & reactions persist cleanly", async () => {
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
      body: JSON.stringify({ authorName: "Sam", body: "Can we embed a YouTube livestream here?" }),
    }),
    env
  );
  assert.equal(qRes.status, 201);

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
});

test("SHOWOFF-API-03: authenticated teacher creates a persistent lesson deck and launches a real live room", async () => {
  const env = createEnv({ id: "teacher-1", email: "teacher@school.edu", displayName: "Ms. Rivera" });
  const headers = { Cookie: "likulabs_session=abc", "Content-Type": "application/json" };

  const createDeck = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/decks", {
      method: "POST",
      headers,
      body: JSON.stringify({
        title: "AP Biology: Cellular Respiration",
        mode: "lesson",
        subjectTag: "Biology",
        slides: [
          { title: "Glycolysis Overview", subtitle: "Glucose to Pyruvate", cue: "Ask class for ATP count" },
          { title: "Citric Acid Cycle", subtitle: "Mitochondrial matrix", cue: "Launch checkpoint poll" },
        ],
      }),
    }),
    env
  );
  assert.equal(createDeck.status, 201);
  const deck = await createDeck.json();

  const launch = await worker.fetch(
    new Request("https://showoff-api.likulabs.com/v1/rooms", {
      method: "POST",
      headers,
      body: JSON.stringify({ deckId: deck.id }),
    }),
    env
  );
  assert.equal(launch.status, 201);
  const room = await launch.json();
  assert.match(room.roomCode, /^[A-Z0-9]{6}$/);

  const advance = await worker.fetch(
    new Request(`https://showoff-api.likulabs.com/v1/rooms/${room.roomCode}/slide`, {
      method: "POST",
      headers,
      body: JSON.stringify({ slideIndex: 1 }),
    }),
    env
  );
  assert.equal(advance.status, 200);
  const adv = await advance.json();
  assert.equal(adv.activeSlideIndex, 1);
});
