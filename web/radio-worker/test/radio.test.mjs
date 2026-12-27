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

test("RADIO-API-04: Remix Kit endpoint, stem/MIDI streaming & downloads, and linked community remix attribution", async () => {
  const env = createMockEnv({ id: "remixer-7", email: "remixer@example.com", displayName: "Nova Remix" });
  const cookie = { Cookie: "likulabs_session=tok" };

  const mp3Bytes = new Uint8Array(2048);
  mp3Bytes.set([0x49, 0x44, 0x33, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00], 0);
  const midiBytes = new Uint8Array([
    0x4d, 0x54, 0x68, 0x64, 0x00, 0x00, 0x00, 0x06, 0x00, 0x01, 0x00, 0x01, 0x01, 0xe0,
    0x4d, 0x54, 0x72, 0x6b, 0x00, 0x00, 0x00, 0x04, 0x00, 0xff, 0x2f, 0x00,
  ]);

  const fd = new FormData();
  fd.append("title", "Velvet Dorian (Midnight Flip)");
  fd.append("channelSlug", "neo-soul");
  fd.append("bpm", "92");
  fd.append("musicalKey", "G Dorian");
  fd.append("notes", "Transposed +2st, swung Rhodes + muted strings");
  fd.append("parentTrackId", "trk_neosoul_fdorian");
  fd.append("remixRecipe", JSON.stringify({ targetBpm: 92, transposeSemitones: 2 }));
  fd.append("audio", new File([mp3Bytes], "flip.mp3", { type: "audio/mpeg" }));
  fd.append("midi", new File([midiBytes], "flip.mid", { type: "audio/midi" }));
  fd.append("stem_drums", new File([mp3Bytes], "drums.mp3", { type: "audio/mpeg" }));
  fd.append("stem_keys", new File([mp3Bytes], "keys.mp3", { type: "audio/mpeg" }));

  const createRes = await worker.fetch(
    new Request("https://radio-api.likulabs.com/v1/tracks", { method: "POST", headers: cookie, body: fd }),
    env
  );
  assert.equal(createRes.status, 201);
  const created = await createRes.json();
  assert.equal(created.parentTrackId, "trk_neosoul_fdorian");
  assert.equal(created.hasMidi, true);
  assert.equal(created.stemCount, 2);

  // Parent kit should list this remix and show remixCount = 1
  const parentKitRes = await worker.fetch(new Request("https://radio-api.likulabs.com/v1/tracks/trk_neosoul_fdorian/kit"), env);
  assert.equal(parentKitRes.status, 200);
  const parentKit = await parentKitRes.json();
  assert.equal(parentKit.track.remixCount, 1);
  assert.equal(parentKit.remixes.length, 1);
  assert.equal(parentKit.remixes[0].id, created.id);

  // Remix kit exposes stems, MIDI, parent link, and remixRecipe
  const kitRes = await worker.fetch(new Request(`https://radio-api.likulabs.com/v1/tracks/${created.id}/kit`), env);
  assert.equal(kitRes.status, 200);
  const kit = await kitRes.json();
  assert.equal(kit.stems.length, 2);
  assert.equal(kit.track.parentTrack.id, "trk_neosoul_fdorian");
  assert.equal(kit.remixRecipe.targetBpm, 92);

  // Stream & download stem + MIDI
  const stemRes = await worker.fetch(
    new Request(`https://radio-api.likulabs.com/v1/stems/${created.id}/drums?download=1`),
    env
  );
  assert.equal(stemRes.status, 200);
  assert.match(stemRes.headers.get("Content-Disposition") || "", /attachment; filename=".*\.mp3"/);

  const midiRes = await worker.fetch(
    new Request(`https://radio-api.likulabs.com/v1/midi/${created.id}?download=1`),
    env
  );
  assert.equal(midiRes.status, 200);
  assert.equal(midiRes.headers.get("Content-Type"), "audio/midi");
  assert.match(midiRes.headers.get("Content-Disposition") || "", /\.mid"/);

  // Delete remix cleans up parent remixCount back to 0
  const delRes = await worker.fetch(
    new Request(`https://radio-api.likulabs.com/v1/tracks/${created.id}`, { method: "DELETE", headers: cookie }),
    env
  );
  assert.equal(delRes.status, 200);
  const afterKit = await (await worker.fetch(new Request("https://radio-api.likulabs.com/v1/tracks/trk_neosoul_fdorian/kit"), env)).json();
  assert.equal(afterKit.track.remixCount, 0);
});
