/**
 * LikuLabs Apollo Radio & Community Charts API
 * Domain: https://radio-api.likulabs.com
 * Dedicated D1 (`likulabs-apollo-charts-db`) + Dedicated R2 (`apollo-community-audio`)
 * + Unified LikuLabs SSO via AUTH_SERVICE binding.
 * Supports full tracks, optional 4-stem packs, Standard MIDI (.mid) kits, and linked community remixes.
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

export interface StemDescriptor {
  id: string;
  label: string;
  color: string;
  r2Key: string;
  contentType?: string;
  peaks?: number[];
}

export interface Env {
  RADIO_DB: D1Database;
  COMMUNITY_AUDIO: R2Bucket;
  AUTH_SERVICE: Fetcher;
}

const ALLOWED_ORIGINS = new Set([
  "https://apollo.likulabs.com",
  "https://apollo.likulabs.cloud",
  "https://www.likulabs.com",
  "https://likulabs.com",
  "https://showoff.likulabs.com",
  "https://civicbrief.likulabs.com",
]);

const MAX_UPLOAD_BYTES = 12 * 1024 * 1024; // 12 MB cap per master audio
const MAX_STEM_BYTES = 8 * 1024 * 1024; // 8 MB cap per individual stem
const MAX_COVER_BYTES = 2 * 1024 * 1024; // 2 MB cap per cover art
const MAX_MIDI_BYTES = 1 * 1024 * 1024; // 1 MB cap per .mid file

const STEM_SLOTS = [
  { field: "stem_drums", id: "drums", defaultLabel: "Drums & Percussion", color: "emerald" },
  { field: "stem_bass", id: "bass", defaultLabel: "Bass", color: "cyan" },
  { field: "stem_keys", id: "keys", defaultLabel: "Keys & Chords", color: "amber" },
  { field: "stem_melodic", id: "melodic", defaultLabel: "Lead, Strings & Pad", color: "violet" },
] as const;

function parseStemsJson(raw: unknown): StemDescriptor[] {
  if (typeof raw !== "string" || !raw.trim()) return [];
  try {
    const parsed = JSON.parse(raw);
    return Array.isArray(parsed) ? parsed.filter((s) => s && typeof s.id === "string" && typeof s.r2Key === "string") : [];
  } catch {
    return [];
  }
}

function safeFilenameSlug(raw: string): string {
  return String(raw || "apollo-track")
    .toLowerCase()
    .replace(/[^a-z0-9]+/g, "-")
    .replace(/^-+|-+$/g, "")
    .slice(0, 48) || "apollo-track";
}

function detectImageMime(bytes: Uint8Array): { mime: string; ext: string } | null {
  if (bytes.length < 12) return null;
  if (bytes[0] === 0x89 && bytes[1] === 0x50 && bytes[2] === 0x4e && bytes[3] === 0x47) {
    return { mime: "image/png", ext: "png" };
  }
  if (bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[2] === 0xff) {
    return { mime: "image/jpeg", ext: "jpg" };
  }
  if (
    bytes[0] === 0x52 && bytes[1] === 0x49 && bytes[2] === 0x46 && bytes[3] === 0x46 &&
    bytes[8] === 0x57 && bytes[9] === 0x45 && bytes[10] === 0x42 && bytes[11] === 0x50
  ) {
    return { mime: "image/webp", ext: "webp" };
  }
  return null;
}

function isValidMidiBytes(bytes: Uint8Array): boolean {
  // Standard MIDI File header magic: "MThd" (0x4D 0x54 0x68 0x64)
  return (
    bytes.length >= 14 &&
    bytes[0] === 0x4d &&
    bytes[1] === 0x54 &&
    bytes[2] === 0x68 &&
    bytes[3] === 0x64
  );
}

function corsHeaders(request: Request): Record<string, string> {
  const origin = request.headers.get("Origin") || "";
  const allowed =
    ALLOWED_ORIGINS.has(origin) || origin.endsWith(".likulabs-apollo.pages.dev");
  const headers: Record<string, string> = {
    "Access-Control-Allow-Methods": "GET, HEAD, POST, DELETE, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type, Range",
    "Access-Control-Expose-Headers": "Content-Length, Content-Range, Accept-Ranges, Content-Disposition",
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
        Origin: "https://apollo.likulabs.com",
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

function detectAudioMime(bytes: Uint8Array, filename: string): string | null {
  if (bytes.length < 12) return null;
  if (
    (bytes[0] === 0x49 && bytes[1] === 0x44 && bytes[2] === 0x33) ||
    (bytes[0] === 0xff && (bytes[1] & 0xe0) === 0xe0)
  ) {
    return "audio/mpeg";
  }
  if (
    bytes[0] === 0x52 && bytes[1] === 0x49 && bytes[2] === 0x46 && bytes[3] === 0x46 &&
    bytes[8] === 0x57 && bytes[9] === 0x41 && bytes[10] === 0x56 && bytes[11] === 0x45
  ) {
    return "audio/wav";
  }
  if (bytes[0] === 0x4f && bytes[1] === 0x67 && bytes[2] === 0x67 && bytes[3] === 0x53) {
    return "audio/ogg";
  }
  if (bytes[4] === 0x66 && bytes[5] === 0x74 && bytes[6] === 0x79 && bytes[7] === 0x70) {
    return "audio/mp4";
  }
  if (filename.toLowerCase().endsWith(".mp3") && bytes.length > 256) {
    return "audio/mpeg";
  }
  return null;
}

async function streamR2Audio(
  request: Request,
  env: Env,
  r2Key: string,
  contentType: string,
  downloadFilename?: string
): Promise<Response> {
  const rangeHeader = request.headers.get("Range");
  let rangeOpts: R2Range | undefined;
  let start = 0;
  let end: number | undefined;
  if (rangeHeader) {
    const m = rangeHeader.match(/^bytes=(\d+)-(\d*)$/);
    if (m) {
      start = Number(m[1]);
      end = m[2] ? Number(m[2]) : undefined;
      rangeOpts = end !== undefined ? { offset: start, length: end - start + 1 } : { offset: start };
    }
  }

  const obj = await env.COMMUNITY_AUDIO.get(r2Key, rangeOpts ? { range: rangeOpts } : undefined);
  if (!obj) return json({ error: "Audio object missing in storage." }, request, 404);

  const headers = new Headers({
    "Content-Type": contentType || obj.httpMetadata?.contentType || "audio/mpeg",
    "Accept-Ranges": "bytes",
    "Cache-Control": "public, max-age=86400",
    ...corsHeaders(request),
  });
  if (downloadFilename) {
    headers.set("Content-Disposition", `attachment; filename="${downloadFilename}"`);
  }

  if (rangeOpts && obj.range && "offset" in obj.range && "length" in obj.range) {
    const rStart = obj.range.offset ?? 0;
    const rLen = obj.range.length ?? obj.size;
    const rEnd = rStart + rLen - 1;
    headers.set("Content-Range", `bytes ${rStart}-${rEnd}/${obj.size}`);
    headers.set("Content-Length", String(rLen));
    return new Response(request.method === "HEAD" ? null : obj.body, { status: 206, headers });
  }

  headers.set("Content-Length", String(obj.size));
  return new Response(request.method === "HEAD" ? null : obj.body, { status: 200, headers });
}

export default {
  async fetch(request: Request, env: Env, ctx?: ExecutionContext): Promise<Response> {
    if (request.method === "OPTIONS") {
      return new Response(null, { status: 204, headers: corsHeaders(request) });
    }

    const url = new URL(request.url);
    const path = url.pathname;

    try {
      if (path === "/health" && (request.method === "GET" || request.method === "HEAD")) {
        const [chs, trks] = await Promise.all([
          env.RADIO_DB.prepare("SELECT COUNT(*) AS n FROM channels").first<{ n: number }>(),
          env.RADIO_DB.prepare("SELECT COUNT(*) AS n FROM tracks WHERE status = 'published'").first<{ n: number }>(),
        ]);
        return json(
          {
            ok: true,
            service: "likulabs-apollo-radio-api",
            database: "likulabs-apollo-charts-db",
            bucket: "apollo-community-audio",
            channels: chs?.n ?? 0,
            tracks: trks?.n ?? 0,
          },
          request
        );
      }

      /* SiriusXM-style Genre Channels Dial */
      if (path === "/v1/channels" && request.method === "GET") {
        const rows = await env.RADIO_DB.prepare(
          `SELECT c.id, c.channel_number, c.slug, c.name, c.tagline, c.palette,
                  COUNT(t.id) AS track_count,
                  COALESCE(SUM(t.play_count), 0) AS total_plays
           FROM channels c
           LEFT JOIN tracks t ON t.channel_id = c.id AND t.status = 'published'
           GROUP BY c.id
           ORDER BY c.sort_order ASC, c.channel_number ASC`
        ).all();
        return json({ channels: rows.results }, request);
      }

      /* Apple Music-style Community Charts (?tab=trending|rising|alltime&channel=<slug>) */
      if (path === "/v1/charts" && request.method === "GET") {
        const tab = (url.searchParams.get("tab") || "trending").toLowerCase();
        const channelSlug = (url.searchParams.get("channel") || "").trim().toLowerCase();
        const session = await resolveSession(request, env);

        let orderClause = "(t.vote_count * 4 + t.play_count * 0.25) DESC, t.created_at DESC";
        if (tab === "rising") {
          orderClause = "t.created_at DESC, t.vote_count DESC";
        } else if (tab === "alltime") {
          orderClause = "t.vote_count DESC, t.play_count DESC";
        }

        const baseSelect = `
          SELECT t.id, t.creator_user_id, t.creator_name, t.title, t.bpm, t.musical_key,
                 t.duration_sec, t.cover_r2_key, t.cover_palette, t.notes,
                 t.parent_track_id, t.remix_count, t.midi_r2_key, t.stems_json, t.allow_remix,
                 t.vote_count, t.play_count, t.created_at,
                 p.title AS parent_title, p.creator_name AS parent_creator_name,
                 c.id AS channel_id, c.channel_number, c.slug AS channel_slug, c.name AS channel_name
          FROM tracks t
          JOIN channels c ON c.id = t.channel_id
          LEFT JOIN tracks p ON p.id = t.parent_track_id
          WHERE t.status = 'published'
        `;
        const rows = channelSlug
          ? await env.RADIO_DB.prepare(`${baseSelect} AND c.slug = ? ORDER BY ${orderClause} LIMIT 50`)
              .bind(channelSlug)
              .all()
          : await env.RADIO_DB.prepare(`${baseSelect} ORDER BY ${orderClause} LIMIT 50`).all();

        const votedIds = new Set<string>();
        if (session.user) {
          const votes = await env.RADIO_DB.prepare("SELECT track_id FROM track_votes WHERE user_id = ?")
            .bind(session.user.id)
            .all<{ track_id: string }>();
          for (const v of votes.results || []) votedIds.add(v.track_id);
        }

        const tracks = (rows.results || []).map((r: Record<string, unknown>, idx: number) => {
          const tid = String(r.id);
          const stems = parseStemsJson(r.stems_json);
          const hasMidi = Boolean(r.midi_r2_key);
          return {
            rank: idx + 1,
            id: tid,
            title: r.title,
            creatorName: r.creator_name,
            isOwner: Boolean(session.user && r.creator_user_id === session.user.id),
            channelId: r.channel_id,
            channelNumber: r.channel_number,
            channelSlug: r.channel_slug,
            channelName: r.channel_name,
            bpm: Number(r.bpm || 90),
            musicalKey: String(r.musical_key || "C Minor"),
            durationSec: Number(r.duration_sec || 45),
            coverPalette: String(r.cover_palette || "sage"),
            coverUrl: r.cover_r2_key
              ? `https://radio-api.likulabs.com/v1/cover/${encodeURIComponent(tid)}`
              : null,
            notes: String(r.notes || ""),
            allowRemix: Number(r.allow_remix ?? 1) !== 0,
            hasStems: stems.length > 0,
            stemCount: stems.length,
            hasMidi,
            parentTrackId: r.parent_track_id ? String(r.parent_track_id) : null,
            parentTrackTitle: r.parent_title ? String(r.parent_title) : null,
            parentCreatorName: r.parent_creator_name ? String(r.parent_creator_name) : null,
            remixCount: Number(r.remix_count || 0),
            voteCount: Number(r.vote_count || 0),
            playCount: Number(r.play_count || 0),
            userVoted: votedIds.has(tid),
            streamUrl: `https://radio-api.likulabs.com/v1/stream/${encodeURIComponent(tid)}`,
            kitUrl: `https://radio-api.likulabs.com/v1/tracks/${encodeURIComponent(tid)}/kit`,
            midiUrl: hasMidi ? `https://radio-api.likulabs.com/v1/midi/${encodeURIComponent(tid)}` : null,
            createdAt: r.created_at,
          };
        });

        return json({ tab, channel: channelSlug || "all", tracks }, request);
      }

      /* Full Remix Kit Metadata (Stems, MIDI, Recipe, Parent & Linked Community Remixes) */
      const kitMatch = path.match(/^\/v1\/tracks\/([a-z0-9_-]+)\/kit$/i);
      if (kitMatch && request.method === "GET") {
        const trackId = kitMatch[1];
        const row = await env.RADIO_DB.prepare(
          `SELECT t.id, t.creator_name, t.title, t.bpm, t.musical_key, t.duration_sec,
                  t.cover_r2_key, t.cover_palette, t.notes, t.parent_track_id, t.remix_count,
                  t.midi_r2_key, t.stems_json, t.remix_recipe_json, t.allow_remix,
                  t.vote_count, t.play_count, t.created_at,
                  p.title AS parent_title, p.creator_name AS parent_creator_name,
                  c.channel_number, c.slug AS channel_slug, c.name AS channel_name
           FROM tracks t
           JOIN channels c ON c.id = t.channel_id
           LEFT JOIN tracks p ON p.id = t.parent_track_id
           WHERE t.id = ? AND t.status = 'published'`
        )
          .bind(trackId)
          .first<Record<string, unknown>>();
        if (!row) return json({ error: "Track not found." }, request, 404);

        const stems = parseStemsJson(row.stems_json).map((st) => ({
          id: st.id,
          label: st.label,
          color: st.color || "emerald",
          peaks: Array.isArray(st.peaks) ? st.peaks : undefined,
          streamUrl: `https://radio-api.likulabs.com/v1/stems/${encodeURIComponent(trackId)}/${encodeURIComponent(st.id)}`,
          downloadUrl: `https://radio-api.likulabs.com/v1/stems/${encodeURIComponent(trackId)}/${encodeURIComponent(st.id)}?download=1`,
        }));

        const remixesRes = await env.RADIO_DB.prepare(
          `SELECT id, title, creator_name, bpm, musical_key, vote_count, play_count, created_at
           FROM tracks
           WHERE parent_track_id = ? AND status = 'published'
           ORDER BY vote_count DESC, created_at DESC
           LIMIT 20`
        )
          .bind(trackId)
          .all<Record<string, unknown>>();

        let remixRecipe: unknown = null;
        if (typeof row.remix_recipe_json === "string" && row.remix_recipe_json.trim()) {
          try {
            remixRecipe = JSON.parse(row.remix_recipe_json);
          } catch {
            remixRecipe = null;
          }
        }

        return json(
          {
            track: {
              id: String(row.id),
              title: String(row.title),
              creatorName: String(row.creator_name),
              channelNumber: Number(row.channel_number),
              channelSlug: String(row.channel_slug),
              channelName: String(row.channel_name),
              bpm: Number(row.bpm || 90),
              musicalKey: String(row.musical_key || "C Minor"),
              durationSec: Number(row.duration_sec || 45),
              coverPalette: String(row.cover_palette || "sage"),
              coverUrl: row.cover_r2_key ? `https://radio-api.likulabs.com/v1/cover/${encodeURIComponent(trackId)}` : null,
              notes: String(row.notes || ""),
              allowRemix: Number(row.allow_remix ?? 1) !== 0,
              voteCount: Number(row.vote_count || 0),
              playCount: Number(row.play_count || 0),
              remixCount: Number(row.remix_count || 0),
              streamUrl: `https://radio-api.likulabs.com/v1/stream/${encodeURIComponent(trackId)}`,
              downloadUrl: `https://radio-api.likulabs.com/v1/stream/${encodeURIComponent(trackId)}?download=1`,
              parentTrack: row.parent_track_id
                ? {
                    id: String(row.parent_track_id),
                    title: String(row.parent_title || ""),
                    creatorName: String(row.parent_creator_name || ""),
                  }
                : null,
            },
            stems,
            midiUrl: row.midi_r2_key ? `https://radio-api.likulabs.com/v1/midi/${encodeURIComponent(trackId)}` : null,
            midiDownloadUrl: row.midi_r2_key
              ? `https://radio-api.likulabs.com/v1/midi/${encodeURIComponent(trackId)}?download=1`
              : null,
            remixRecipe,
            remixes: (remixesRes.results || []).map((rm) => ({
              id: String(rm.id),
              title: String(rm.title),
              creatorName: String(rm.creator_name),
              bpm: Number(rm.bpm || 90),
              musicalKey: String(rm.musical_key || "C Minor"),
              voteCount: Number(rm.vote_count || 0),
              playCount: Number(rm.play_count || 0),
              streamUrl: `https://radio-api.likulabs.com/v1/stream/${encodeURIComponent(String(rm.id))}`,
              createdAt: rm.created_at,
            })),
          },
          request
        );
      }

      /* Stream or Download an Individual Stem from R2 */
      const stemMatch = path.match(/^\/v1\/stems\/([a-z0-9_-]+)\/([a-z0-9_-]+)$/i);
      if (stemMatch && (request.method === "GET" || request.method === "HEAD")) {
        const [, trackId, stemId] = stemMatch;
        const row = await env.RADIO_DB.prepare(
          "SELECT title, stems_json FROM tracks WHERE id = ? AND status = 'published'"
        )
          .bind(trackId)
          .first<{ title: string; stems_json: string }>();
        if (!row) return json({ error: "Track not found." }, request, 404);
        const stem = parseStemsJson(row.stems_json).find((s) => s.id === stemId);
        if (!stem) return json({ error: "Stem not found." }, request, 404);

        const ext = stem.r2Key.toLowerCase().endsWith(".wav") ? "wav" : "mp3";
        const dl = url.searchParams.get("download") === "1"
          ? `${safeFilenameSlug(row.title)}-${safeFilenameSlug(stem.id)}.${ext}`
          : undefined;
        return streamR2Audio(request, env, stem.r2Key, stem.contentType || (ext === "wav" ? "audio/wav" : "audio/mpeg"), dl);
      }

      /* Stream or Download Track Standard MIDI File (.mid) from R2 */
      const midiMatch = path.match(/^\/v1\/midi\/([a-z0-9_-]+)$/i);
      if (midiMatch && (request.method === "GET" || request.method === "HEAD")) {
        const trackId = midiMatch[1];
        const row = await env.RADIO_DB.prepare(
          "SELECT title, midi_r2_key FROM tracks WHERE id = ? AND status = 'published'"
        )
          .bind(trackId)
          .first<{ title: string; midi_r2_key: string | null }>();
        if (!row || !row.midi_r2_key) return json({ error: "MIDI file not found." }, request, 404);

        const obj = await env.COMMUNITY_AUDIO.get(row.midi_r2_key);
        if (!obj) return json({ error: "MIDI object missing." }, request, 404);
        const headers = new Headers({
          "Content-Type": "audio/midi",
          "Cache-Control": "public, max-age=86400",
          "Content-Length": String(obj.size),
          ...corsHeaders(request),
        });
        if (url.searchParams.get("download") === "1") {
          headers.set("Content-Disposition", `attachment; filename="${safeFilenameSlug(row.title)}.mid"`);
        }
        return new Response(request.method === "HEAD" ? null : obj.body, { status: 200, headers });
      }

      /* Serve optional uploaded cover artwork from dedicated R2 bucket */
      const coverMatch = path.match(/^\/v1\/cover\/([a-z0-9_-]+)$/i);
      if (coverMatch && (request.method === "GET" || request.method === "HEAD")) {
        const trackId = coverMatch[1];
        const track = await env.RADIO_DB.prepare(
          "SELECT cover_r2_key FROM tracks WHERE id = ? AND status = 'published'"
        )
          .bind(trackId)
          .first<{ cover_r2_key: string | null }>();
        if (!track || !track.cover_r2_key) return json({ error: "Cover not found." }, request, 404);
        const obj = await env.COMMUNITY_AUDIO.get(track.cover_r2_key);
        if (!obj) return json({ error: "Cover object missing." }, request, 404);
        const headers = new Headers({
          "Content-Type": obj.httpMetadata?.contentType || "image/png",
          "Cache-Control": "public, max-age=86400",
          ...corsHeaders(request),
        });
        headers.set("Content-Length", String(obj.size));
        return new Response(request.method === "HEAD" ? null : obj.body, { status: 200, headers });
      }

      /* Stream or download master audio cleanly from R2 with RFC 9110 Range 206 support */
      const streamMatch = path.match(/^\/v1\/stream\/([a-z0-9_-]+)$/i);
      if (streamMatch && (request.method === "GET" || request.method === "HEAD")) {
        const trackId = streamMatch[1];
        const track = await env.RADIO_DB.prepare(
          "SELECT title, audio_r2_key, content_type FROM tracks WHERE id = ? AND status = 'published'"
        )
          .bind(trackId)
          .first<{ title: string; audio_r2_key: string; content_type: string }>();
        if (!track) return json({ error: "Track not found." }, request, 404);

        const rangeHeader = request.headers.get("Range");
        const isStart = !rangeHeader || /^bytes=0-/.test(rangeHeader);
        if (request.method === "GET" && isStart && url.searchParams.get("download") !== "1") {
          const inc = env.RADIO_DB.prepare("UPDATE tracks SET play_count = play_count + 1 WHERE id = ?")
            .bind(trackId)
            .run()
            .catch(() => {});
          if (ctx && typeof ctx.waitUntil === "function") ctx.waitUntil(inc);
        }

        const ext = track.content_type === "audio/wav" ? "wav" : track.content_type === "audio/ogg" ? "ogg" : track.content_type === "audio/mp4" ? "m4a" : "mp3";
        const dl = url.searchParams.get("download") === "1" ? `${safeFilenameSlug(track.title)}.${ext}` : undefined;
        return streamR2Audio(request, env, track.audio_r2_key, track.content_type, dl);
      }

      /* Toggle community chart upvote (1 vote per signed-in LikuLabs user per track) */
      const voteMatch = path.match(/^\/v1\/tracks\/([a-z0-9_-]+)\/vote$/i);
      if (voteMatch && request.method === "POST") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Sign in with your LikuLabs Account to vote on Apollo Radio charts." }, request, 401);
        }
        const trackId = voteMatch[1];
        const track = await env.RADIO_DB.prepare(
          "SELECT id, vote_count FROM tracks WHERE id = ? AND status = 'published'"
        )
          .bind(trackId)
          .first<{ id: string; vote_count: number }>();
        if (!track) return json({ error: "Track not found." }, request, 404);

        const existing = await env.RADIO_DB.prepare(
          "SELECT 1 AS voted FROM track_votes WHERE track_id = ? AND user_id = ?"
        )
          .bind(trackId, session.user.id)
          .first();

        let userVoted: boolean;
        if (existing) {
          await env.RADIO_DB.prepare("DELETE FROM track_votes WHERE track_id = ? AND user_id = ?")
            .bind(trackId, session.user.id)
            .run();
          await env.RADIO_DB.prepare(
            "UPDATE tracks SET vote_count = MAX(0, vote_count - 1) WHERE id = ?"
          )
            .bind(trackId)
            .run();
          userVoted = false;
        } else {
          await env.RADIO_DB.prepare("INSERT OR IGNORE INTO track_votes (track_id, user_id) VALUES (?, ?)")
            .bind(trackId, session.user.id)
            .run();
          await env.RADIO_DB.prepare("UPDATE tracks SET vote_count = vote_count + 1 WHERE id = ?")
            .bind(trackId)
            .run();
          userVoted = true;
        }

        const updated = await env.RADIO_DB.prepare("SELECT vote_count FROM tracks WHERE id = ?")
          .bind(trackId)
          .first<{ vote_count: number }>();

        return json(
          {
            ok: true,
            trackId,
            userVoted,
            voteCount: Number(updated?.vote_count ?? 0),
          },
          request
        );
      }

      /* Creator Track or Linked Community Remix Submission (multipart/form-data -> R2 + D1) */
      if (path === "/v1/tracks" && request.method === "POST") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Sign in with your LikuLabs Account to submit tracks or remixes to Apollo Radio." }, request, 401);
        }
        const form = await request.formData();
        const title = String(form.get("title") || "").trim().slice(0, 100);
        const channelSlug = String(form.get("channelSlug") || "neo-soul").trim().toLowerCase();
        const bpm = Math.max(40, Math.min(240, Math.round(Number(form.get("bpm") || 90))));
        const musicalKey = String(form.get("musicalKey") || "C Minor").trim().slice(0, 24) || "C Minor";
        const notes = String(form.get("notes") || "").trim().slice(0, 240);
        const rawParentId = String(form.get("parentTrackId") || "").trim();
        const rawRecipe = String(form.get("remixRecipe") || "").trim().slice(0, 8192);
        const allowRemix = String(form.get("allowRemix") || "1") === "0" ? 0 : 1;
        const durationSec = Math.max(0, Math.min(600, Math.round(Number(form.get("durationSec") || 0))));
        const file = form.get("audio");
        const coverFile = form.get("cover");
        const midiFile = form.get("midi");

        if (title.length < 2) {
          return json({ error: "Track title must be at least 2 characters." }, request, 400);
        }
        if (!(file instanceof File) || file.size < 1024) {
          return json({ error: "Please attach a valid audio file (MP3, WAV, OGG, or M4A)." }, request, 400);
        }
        if (file.size > MAX_UPLOAD_BYTES) {
          return json({ error: "Audio file exceeds the 12 MB creator upload limit." }, request, 413);
        }

        const channel = await env.RADIO_DB.prepare("SELECT id, palette FROM channels WHERE slug = ?")
          .bind(channelSlug)
          .first<{ id: string; palette: string }>();
        if (!channel) return json({ error: "Unknown radio channel." }, request, 400);

        // Optional parent track verification for linked community remixes
        let parentTrackId: string | null = null;
        if (rawParentId) {
          const parent = await env.RADIO_DB.prepare(
            "SELECT id, allow_remix FROM tracks WHERE id = ? AND status = 'published'"
          )
            .bind(rawParentId)
            .first<{ id: string; allow_remix: number }>();
          if (!parent) return json({ error: "Parent track not found for remix." }, request, 404);
          if (parent.allow_remix === 0) return json({ error: "Remixing is disabled on the source track." }, request, 403);
          parentTrackId = parent.id;
        }

        let validatedRecipeJson: string | null = null;
        if (rawRecipe) {
          try {
            JSON.parse(rawRecipe);
            validatedRecipeJson = rawRecipe;
          } catch {
            return json({ error: "Invalid remixRecipe JSON payload." }, request, 400);
          }
        }

        const buf = new Uint8Array(await file.arrayBuffer());
        const mime = detectAudioMime(buf, file.name);
        if (!mime) {
          return json({ error: "Unsupported audio format. Upload MP3, WAV, OGG, or M4A." }, request, 415);
        }

        const ext = mime === "audio/wav" ? "wav" : mime === "audio/ogg" ? "ogg" : mime === "audio/mp4" ? "m4a" : "mp3";
        const trackId = "trk_" + crypto.randomUUID().replace(/-/g, "").slice(0, 12);
        const r2Key = `uploads/${session.user.id}/${trackId}.${ext}`;

        let coverR2Key: string | null = null;
        if (coverFile instanceof File && coverFile.size > 0) {
          if (coverFile.size > MAX_COVER_BYTES) {
            return json({ error: "Cover artwork exceeds 2 MB limit." }, request, 413);
          }
          const coverBytes = new Uint8Array(await coverFile.arrayBuffer());
          const imgMeta = detectImageMime(coverBytes);
          if (!imgMeta) {
            return json({ error: "Cover art must be PNG, JPEG, or WebP." }, request, 415);
          }
          coverR2Key = `covers/${session.user.id}/${trackId}.${imgMeta.ext}`;
          await env.COMMUNITY_AUDIO.put(coverR2Key, coverBytes, {
            httpMetadata: { contentType: imgMeta.mime },
            customMetadata: { trackId, creatorId: session.user.id },
          });
        }

        let midiR2Key: string | null = null;
        if (midiFile instanceof File && midiFile.size > 0) {
          if (midiFile.size > MAX_MIDI_BYTES) {
            return json({ error: "MIDI file exceeds 1 MB limit." }, request, 413);
          }
          const midiBytes = new Uint8Array(await midiFile.arrayBuffer());
          if (!isValidMidiBytes(midiBytes)) {
            return json({ error: "Invalid Standard MIDI File (.mid)." }, request, 415);
          }
          midiR2Key = `midi/${session.user.id}/${trackId}.mid`;
          await env.COMMUNITY_AUDIO.put(midiR2Key, midiBytes, {
            httpMetadata: { contentType: "audio/midi" },
            customMetadata: { trackId, creatorId: session.user.id },
          });
        }

        const stemsList: StemDescriptor[] = [];
        for (const slot of STEM_SLOTS) {
          const sf = form.get(slot.field);
          if (sf instanceof File && sf.size > 0) {
            if (sf.size > MAX_STEM_BYTES) {
              return json({ error: `Stem ${slot.id} exceeds 8 MB limit.` }, request, 413);
            }
            const sBytes = new Uint8Array(await sf.arrayBuffer());
            const sMime = detectAudioMime(sBytes, sf.name);
            if (!sMime) {
              return json({ error: `Unsupported audio format on stem ${slot.id}.` }, request, 415);
            }
            const sExt = sMime === "audio/wav" ? "wav" : sMime === "audio/ogg" ? "ogg" : sMime === "audio/mp4" ? "m4a" : "mp3";
            const sKey = `stems/${session.user.id}/${trackId}/${slot.id}.${sExt}`;
            await env.COMMUNITY_AUDIO.put(sKey, sBytes, {
              httpMetadata: { contentType: sMime },
              customMetadata: { trackId, stemId: slot.id },
            });
            stemsList.push({
              id: slot.id,
              label: slot.defaultLabel,
              color: slot.color,
              r2Key: sKey,
              contentType: sMime,
            });
          }
        }

        await env.COMMUNITY_AUDIO.put(r2Key, buf, {
          httpMetadata: { contentType: mime },
          customMetadata: { trackId, creatorId: session.user.id, title },
        });

        await env.RADIO_DB.prepare(
          `INSERT INTO tracks (
             id, creator_user_id, creator_name, title, channel_id, bpm, musical_key,
             duration_sec, audio_r2_key, content_type, cover_r2_key, cover_palette, notes,
             parent_track_id, remix_count, midi_r2_key, stems_json, remix_recipe_json, allow_remix,
             vote_count, play_count
           )
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, ?, ?, ?, ?, 1, 0)`
        )
          .bind(
            trackId,
            session.user.id,
            session.user.displayName || session.user.email,
            title,
            channel.id,
            bpm,
            musicalKey,
            durationSec,
            r2Key,
            mime,
            coverR2Key,
            channel.palette,
            notes,
            parentTrackId,
            midiR2Key,
            JSON.stringify(stemsList),
            validatedRecipeJson,
            allowRemix
          )
          .run();

        if (parentTrackId) {
          await env.RADIO_DB.prepare("UPDATE tracks SET remix_count = remix_count + 1 WHERE id = ?")
            .bind(parentTrackId)
            .run();
        }

        await env.RADIO_DB.prepare("INSERT OR IGNORE INTO track_votes (track_id, user_id) VALUES (?, ?)")
          .bind(trackId, session.user.id)
          .run();

        return json(
          {
            ok: true,
            id: trackId,
            title,
            channelSlug,
            notes,
            parentTrackId,
            hasCover: Boolean(coverR2Key),
            hasMidi: Boolean(midiR2Key),
            stemCount: stemsList.length,
            voteCount: 1,
          },
          request,
          201
        );
      }

      /* Owner track deletion (cleans master, cover, MIDI, stems, and decrements parent remix count) */
      const delMatch = path.match(/^\/v1\/tracks\/([a-z0-9_-]+)$/i);
      if (delMatch && request.method === "DELETE") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Authentication required." }, request, 401);
        }
        const track = await env.RADIO_DB.prepare(
          "SELECT audio_r2_key, cover_r2_key, midi_r2_key, stems_json, parent_track_id FROM tracks WHERE id = ? AND creator_user_id = ?"
        )
          .bind(delMatch[1], session.user.id)
          .first<{
            audio_r2_key: string;
            cover_r2_key: string | null;
            midi_r2_key: string | null;
            stems_json: string;
            parent_track_id: string | null;
          }>();
        if (!track) return json({ error: "Track not found or not owned by you." }, request, 404);

        await env.RADIO_DB.prepare("DELETE FROM tracks WHERE id = ? AND creator_user_id = ?")
          .bind(delMatch[1], session.user.id)
          .run();
        if (track.parent_track_id) {
          await env.RADIO_DB.prepare("UPDATE tracks SET remix_count = MAX(0, remix_count - 1) WHERE id = ?")
            .bind(track.parent_track_id)
            .run();
        }

        await env.COMMUNITY_AUDIO.delete(track.audio_r2_key);
        if (track.cover_r2_key) await env.COMMUNITY_AUDIO.delete(track.cover_r2_key);
        if (track.midi_r2_key) await env.COMMUNITY_AUDIO.delete(track.midi_r2_key);
        for (const st of parseStemsJson(track.stems_json)) {
          await env.COMMUNITY_AUDIO.delete(st.r2Key);
        }
        return json({ ok: true, deleted: delMatch[1] }, request);
      }

      return json({ error: "Not found." }, request, 404);
    } catch (err) {
      console.error(JSON.stringify({ event: "radio_api_error", path, message: err instanceof Error ? err.message : String(err) }));
      return json({ error: "Internal server error." }, request, 500);
    }
  },
};
