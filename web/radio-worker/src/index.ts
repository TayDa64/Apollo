/**
 * LikuLabs Apollo Radio & Community Charts API
 * Domain: https://radio-api.likulabs.com
 * Dedicated D1 (`likulabs-apollo-charts-db`) + Dedicated R2 (`apollo-community-audio`)
 * + Unified LikuLabs SSO via AUTH_SERVICE binding.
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

const MAX_UPLOAD_BYTES = 12 * 1024 * 1024; // 12 MB cap per audio submission
const MAX_COVER_BYTES = 2 * 1024 * 1024; // 2 MB cap per optional cover artwork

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

function corsHeaders(request: Request): Record<string, string> {
  const origin = request.headers.get("Origin") || "";
  const allowed =
    ALLOWED_ORIGINS.has(origin) || origin.endsWith(".likulabs-apollo.pages.dev");
  const headers: Record<string, string> = {
    "Access-Control-Allow-Methods": "GET, HEAD, POST, DELETE, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type, Range",
    "Access-Control-Expose-Headers": "Content-Length, Content-Range, Accept-Ranges",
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
  // MP3 (ID3 or MPEG frame sync 0xFF 0xE0+)
  if (
    (bytes[0] === 0x49 && bytes[1] === 0x44 && bytes[2] === 0x33) ||
    (bytes[0] === 0xff && (bytes[1] & 0xe0) === 0xe0)
  ) {
    return "audio/mpeg";
  }
  // WAV (RIFF....WAVE)
  if (
    bytes[0] === 0x52 && bytes[1] === 0x49 && bytes[2] === 0x46 && bytes[3] === 0x46 &&
    bytes[8] === 0x57 && bytes[9] === 0x41 && bytes[10] === 0x56 && bytes[11] === 0x45
  ) {
    return "audio/wav";
  }
  // OGG (OggS)
  if (bytes[0] === 0x4f && bytes[1] === 0x67 && bytes[2] === 0x67 && bytes[3] === 0x53) {
    return "audio/ogg";
  }
  // M4A/MP4 (....ftyp)
  if (bytes[4] === 0x66 && bytes[5] === 0x74 && bytes[6] === 0x79 && bytes[7] === 0x70) {
    return "audio/mp4";
  }
  // Fallback for valid .mp3 with leading padding bytes
  if (filename.toLowerCase().endsWith(".mp3") && bytes.length > 256) {
    return "audio/mpeg";
  }
  return null;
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
                 t.duration_sec, t.cover_r2_key, t.cover_palette, t.notes, t.vote_count, t.play_count, t.created_at,
                 c.id AS channel_id, c.channel_number, c.slug AS channel_slug, c.name AS channel_name
          FROM tracks t
          JOIN channels c ON c.id = t.channel_id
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

        const tracks = (rows.results || []).map((r: Record<string, unknown>, idx: number) => ({
          rank: idx + 1,
          id: r.id,
          title: r.title,
          creatorName: r.creator_name,
          isOwner: Boolean(session.user && r.creator_user_id === session.user.id),
          channelId: r.channel_id,
          channelNumber: r.channel_number,
          channelSlug: r.channel_slug,
          channelName: r.channel_name,
          bpm: r.bpm,
          musicalKey: r.musical_key,
          durationSec: r.duration_sec,
          coverPalette: r.cover_palette,
          coverUrl: r.cover_r2_key
            ? `https://radio-api.likulabs.com/v1/cover/${encodeURIComponent(String(r.id))}`
            : null,
          notes: String(r.notes || ""),
          voteCount: Number(r.vote_count || 0),
          playCount: Number(r.play_count || 0),
          userVoted: votedIds.has(String(r.id)),
          streamUrl: `https://radio-api.likulabs.com/v1/stream/${encodeURIComponent(String(r.id))}`,
          createdAt: r.created_at,
        }));

        return json({ tab, channel: channelSlug || "all", tracks }, request);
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

      /* Stream audio cleanly from dedicated R2 bucket with RFC 9110 Range 206 support */
      const streamMatch = path.match(/^\/v1\/stream\/([a-z0-9_-]+)$/i);
      if (streamMatch && (request.method === "GET" || request.method === "HEAD")) {
        const trackId = streamMatch[1];
        const track = await env.RADIO_DB.prepare(
          "SELECT audio_r2_key, content_type FROM tracks WHERE id = ? AND status = 'published'"
        )
          .bind(trackId)
          .first<{ audio_r2_key: string; content_type: string }>();
        if (!track) return json({ error: "Track not found." }, request, 404);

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

        const obj = await env.COMMUNITY_AUDIO.get(track.audio_r2_key, rangeOpts ? { range: rangeOpts } : undefined);
        if (!obj) return json({ error: "Audio object missing in storage." }, request, 404);

        // Count play on initial byte start (not every range seek)
        if (request.method === "GET" && (!rangeHeader || start === 0)) {
          const inc = env.RADIO_DB.prepare("UPDATE tracks SET play_count = play_count + 1 WHERE id = ?")
            .bind(trackId)
            .run()
            .catch(() => {});
          if (ctx && typeof ctx.waitUntil === "function") ctx.waitUntil(inc);
        }

        const headers = new Headers({
          "Content-Type": track.content_type || obj.httpMetadata?.contentType || "audio/mpeg",
          "Accept-Ranges": "bytes",
          "Cache-Control": "public, max-age=86400",
          ...corsHeaders(request),
        });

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

      /* Creator Track Submission (multipart/form-data -> R2 apollo-community-audio + D1 tracks) */
      if (path === "/v1/tracks" && request.method === "POST") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Sign in with your LikuLabs Account to submit tracks to Apollo Radio." }, request, 401);
        }
        const form = await request.formData();
        const title = String(form.get("title") || "").trim().slice(0, 100);
        const channelSlug = String(form.get("channelSlug") || "neo-soul").trim().toLowerCase();
        const bpm = Math.max(40, Math.min(240, Math.round(Number(form.get("bpm") || 90))));
        const musicalKey = String(form.get("musicalKey") || "C Minor").trim().slice(0, 24) || "C Minor";
        const notes = String(form.get("notes") || "").trim().slice(0, 240);
        const file = form.get("audio");
        const coverFile = form.get("cover");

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

        await env.COMMUNITY_AUDIO.put(r2Key, buf, {
          httpMetadata: { contentType: mime },
          customMetadata: { trackId, creatorId: session.user.id, title },
        });

        await env.RADIO_DB.prepare(
          `INSERT INTO tracks (id, creator_user_id, creator_name, title, channel_id, bpm, musical_key, duration_sec, audio_r2_key, content_type, cover_r2_key, cover_palette, notes, vote_count, play_count)
           VALUES (?, ?, ?, ?, ?, ?, ?, 0, ?, ?, ?, ?, ?, 1, 0)`
        )
          .bind(
            trackId,
            session.user.id,
            session.user.displayName || session.user.email,
            title,
            channel.id,
            bpm,
            musicalKey,
            r2Key,
            mime,
            coverR2Key,
            channel.palette,
            notes
          )
          .run();

        await env.RADIO_DB.prepare("INSERT OR IGNORE INTO track_votes (track_id, user_id) VALUES (?, ?)")
          .bind(trackId, session.user.id)
          .run();

        return json({ ok: true, id: trackId, title, channelSlug, notes, hasCover: Boolean(coverR2Key), voteCount: 1 }, request, 201);
      }

      /* Owner track deletion */
      const delMatch = path.match(/^\/v1\/tracks\/([a-z0-9_-]+)$/i);
      if (delMatch && request.method === "DELETE") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Authentication required." }, request, 401);
        }
        const track = await env.RADIO_DB.prepare(
          "SELECT audio_r2_key, cover_r2_key FROM tracks WHERE id = ? AND creator_user_id = ?"
        )
          .bind(delMatch[1], session.user.id)
          .first<{ audio_r2_key: string; cover_r2_key: string | null }>();
        if (!track) return json({ error: "Track not found or not owned by you." }, request, 404);

        await env.RADIO_DB.prepare("DELETE FROM tracks WHERE id = ? AND creator_user_id = ?")
          .bind(delMatch[1], session.user.id)
          .run();
        await env.COMMUNITY_AUDIO.delete(track.audio_r2_key);
        if (track.cover_r2_key) await env.COMMUNITY_AUDIO.delete(track.cover_r2_key);
        return json({ ok: true, deleted: delMatch[1] }, request);
      }

      return json({ error: "Not found." }, request, 404);
    } catch (err) {
      console.error(JSON.stringify({ event: "radio_api_error", path, message: err instanceof Error ? err.message : String(err) }));
      return json({ error: "Internal server error." }, request, 500);
    }
  },
};
