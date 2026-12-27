import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { DatabaseSync } from "node:sqlite";
import { fileURLToPath } from "node:url";
import worker from "../src/index.ts";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WORKER_DIR = path.resolve(__dirname, "..");

function createMockEnv(authUser = null) {
  const sqlite = new DatabaseSync(":memory:");
  sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "schema.sql"), "utf8"));
  sqlite.exec(fs.readFileSync(path.join(WORKER_DIR, "seed.sql"), "utf8"));

  const r2Store = new Map();
  // Fake MP3 header for seeded track stream test
  const sampleMp3 = new Uint8Array(2048);
  sampleMp3.set([0x49, 0x44, 0x33, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00], 0);
  r2Store.set("seed/apollo-ch1-neosoul.mp3", { bytes: sampleMp3, contentType: "audio/mpeg" });

  return {
    RADIO_DB: {
      prepare(sql) {
        let bound = [];
        const stmt = {
          bind(...params) {
            bound = params;
            return stmt;
          },
          async first() {
            const row = sqlite.prepare(sql).get(...bound);
            return row === undefined ? null : row;
          },
          async all() {
            return { results: sqlite.prepare(sql).all(...bound), success: true };
          },
          async run() {
            return { success: true, meta: sqlite.prepare(sql).run(...bound) };
          },
        };
        return stmt;
      },
    },
    COMMUNITY_AUDIO: {
      async put(key, data, opts) {
        r2Store.set(key, { bytes: new Uint8Array(data), contentType: opts?.httpMetadata?.contentType || "audio/mpeg" });
      },
      async get(key, opts) {
        const obj = r2Store.get(key);
        if (!obj) return null;
        const size = obj.bytes.length;
        if (opts && opts.range) {
          const offset = opts.range.offset || 0;
          const length = opts.range.length ? Math.min(opts.range.length, size - offset) : size - offset;
          return {
            size,
            range: { offset, length },
            httpMetadata: { contentType: obj.contentType },
            body: obj.bytes.subarray(offset, offset + length),
          };
        }
        return {
          size,
          httpMetadata: { contentType: obj.contentType },
          body: obj.bytes,
        };
      },
      async delete(key) {
        r2Store.delete(key);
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

test("RADIO-API-01: health, 5 SiriusXM channels, and ranked community charts return seeded Apollo tracks", async () => {
  const env = createMockEnv();
  const h = await (await worker.fetch(new Request("https://radio-api.likulabs.com/health"), env)).json();
  assert.equal(h.ok, true);
  assert.equal(h.channels, 5);
  assert.equal(h.tracks, 5);

  const chs = await (await worker.fetch(new Request("https://radio-api.likulabs.com/v1/channels"), env)).json();
  assert.equal(chs.channels.length, 5);
  assert.equal(chs.channels[0].channel_number, 1);

  const chart = await (await worker.fetch(new Request("https://radio-api.likulabs.com/v1/charts?tab=alltime"), env)).json();
  assert.equal(chart.tracks.length, 5);
  assert.equal(chart.tracks[0].rank, 1);
  assert.equal(chart.tracks[0].id, "trk_neosoul_fdorian");
});

test("RADIO-API-02: R2 stream endpoint supports full 200 and RFC 9110 Range 206 partial audio streaming", async () => {
  const env = createMockEnv();
  const full = await worker.fetch(new Request("https://radio-api.likulabs.com/v1/stream/trk_neosoul_fdorian"), env);
  assert.equal(full.status, 200);
  assert.equal(full.headers.get("Content-Type"), "audio/mpeg");

  const partial = await worker.fetch(
    new Request("https://radio-api.likulabs.com/v1/stream/trk_neosoul_fdorian", {
      headers: { Range: "bytes=0-511" },
    }),
    env
  );
  assert.equal(partial.status, 206);
  assert.equal(partial.headers.get("Content-Range"), "bytes 0-511/2048");
});

test("RADIO-API-03: authenticated listener votes toggle cleanly (1 vote per user per track) and creator uploads persist", async () => {
  const env = createMockEnv({ id: "creator-1", email: "beatmaker@example.com", displayName: "Kai Beats" });
  const cookie = { Cookie: "likulabs_session=tok" };

  const v1 = await (await worker.fetch(new Request("https://radio-api.likulabs.com/v1/tracks/trk_lofi_fminor/vote", { method: "POST", headers: cookie }), env)).json();
  assert.equal(v1.userVoted, true);
  assert.equal(v1.voteCount, 38);

  const v2 = await (await worker.fetch(new Request("https://radio-api.likulabs.com/v1/tracks/trk_lofi_fminor/vote", { method: "POST", headers: cookie }), env)).json();
  assert.equal(v2.userVoted, false);
  assert.equal(v2.voteCount, 37);

  // Upload a valid MP3 submission with optional PNG cover art & DAW notes
  const mp3Bytes = new Uint8Array(2048);
  mp3Bytes.set([0x49, 0x44, 0x33, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00], 0);
  const pngBytes = new Uint8Array(64);
  pngBytes.set([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a], 0);
  const fd = new FormData();
  fd.append("title", "Sunset Rhodes Sketch");
  fd.append("channelSlug", "neo-soul");
  fd.append("bpm", "86");
  fd.append("musicalKey", "Eb Major");
  fd.append("notes", "Rhodes Mk1 + 16-pad vinyl kit in Apollo Live Mix");
  fd.append("audio", new File([mp3Bytes], "sunset.mp3", { type: "audio/mpeg" }));
  fd.append("cover", new File([pngBytes], "cover.png", { type: "image/png" }));

  const upRes = await worker.fetch(
    new Request("https://radio-api.likulabs.com/v1/tracks", { method: "POST", headers: cookie, body: fd }),
    env
  );
  assert.equal(upRes.status, 201);
  const up = await upRes.json();
  assert.equal(up.title, "Sunset Rhodes Sketch");
  assert.equal(up.hasCover, true);

  const covRes = await worker.fetch(new Request(`https://radio-api.likulabs.com/v1/cover/${up.id}`), env);
  assert.equal(covRes.status, 200);
  assert.equal(covRes.headers.get("Content-Type"), "image/png");

  const delRes = await worker.fetch(
    new Request(`https://radio-api.likulabs.com/v1/tracks/${up.id}`, { method: "DELETE", headers: cookie }),
    env
  );
  assert.equal(delRes.status, 200);
});
