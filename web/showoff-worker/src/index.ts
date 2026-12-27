/**
 * LikuLabs Showoff API — Dedicated D1 + SQLite Durable Object Live Rooms Worker
 * Domain: https://showoff-api.likulabs.com
 * Supports Presentations, Interactive Classroom Lessons, and Livestream Stages
 * with real-time WebSocket broadcasts via ShowoffRoomDO and unified LikuLabs SSO.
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
  SHOWOFF_DB: D1Database;
  SHOWOFF_ROOM: DurableObjectNamespace;
  AUTH_SERVICE: Fetcher;
}

const ALLOWED_ORIGINS = new Set([
  "https://showoff.likulabs.com",
  "https://www.likulabs.com",
  "https://likulabs.com",
  "https://apollo.likulabs.com",
  "https://civicbrief.likulabs.com",
]);

const ALLOWED_REACTIONS = new Set(["\uD83D\uDC4F", "\uD83D\uDC4D", "\uD83C\uDF89", "\uD83D\uDCA1", "\uD83E\uDD14"]);

function corsHeaders(request: Request): Record<string, string> {
  const origin = request.headers.get("Origin") || "";
  const allowed =
    ALLOWED_ORIGINS.has(origin) || origin.endsWith(".likulabs-showoff.pages.dev");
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

function generateRoomCode(): string {
  const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  const bytes = new Uint8Array(6);
  crypto.getRandomValues(bytes);
  let out = "";
  for (const b of bytes) out += alphabet[b % alphabet.length];
  return out;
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
        Origin: "https://showoff.likulabs.com",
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

/**
 * SQLite-backed Durable Object managing ephemeral real-time room state
 * (WebSocket clients, raised hands, live reactions, instant broadcast notifications).
 */
export class ShowoffRoomDO {
  private ctx: DurableObjectState;

  constructor(ctx: DurableObjectState) {
    this.ctx = ctx;
    this.ctx.blockConcurrencyWhile(async () => {
      this.ctx.storage.sql.exec(`
        CREATE TABLE IF NOT EXISTS hands (
          participant_id TEXT PRIMARY KEY,
          display_name TEXT NOT NULL,
          raised_at INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS reaction_counts (
          emoji TEXT PRIMARY KEY,
          total INTEGER NOT NULL DEFAULT 0
        );
      `);
    });
  }

  private broadcast(payload: Record<string, unknown>): void {
    const msg = JSON.stringify(payload);
    for (const ws of this.ctx.getWebSockets()) {
      try {
        ws.send(msg);
      } catch {
        /* ignore stale socket */
      }
    }
  }

  private getSnapshot(): { hands: Array<{ participantId: string; displayName: string; raisedAt: number }>; reactions: Record<string, number>; viewers: number } {
    const handsRows = this.ctx.storage.sql
      .exec<{ participant_id: string; display_name: string; raised_at: number }>(
        "SELECT participant_id, display_name, raised_at FROM hands ORDER BY raised_at ASC"
      )
      .toArray();
    const rxRows = this.ctx.storage.sql
      .exec<{ emoji: string; total: number }>("SELECT emoji, total FROM reaction_counts")
      .toArray();
    const reactions: Record<string, number> = {};
    for (const r of rxRows) reactions[r.emoji] = r.total;
    return {
      hands: handsRows.map((h) => ({
        participantId: h.participant_id,
        displayName: h.display_name,
        raisedAt: h.raised_at,
      })),
      reactions,
      viewers: Math.max(1, this.ctx.getWebSockets().length),
    };
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    if (request.headers.get("Upgrade") === "websocket") {
      const pair = new WebSocketPair();
      const [client, server] = Object.values(pair);
      this.ctx.acceptWebSocket(server);
      server.send(JSON.stringify({ type: "room_snapshot", ...this.getSnapshot() }));
      this.broadcast({ type: "presence", viewers: Math.max(1, this.ctx.getWebSockets().length) });
      return new Response(null, { status: 101, webSocket: client });
    }

    if (url.pathname === "/state" && request.method === "GET") {
      return Response.json(this.getSnapshot());
    }

    if (url.pathname === "/hand" && request.method === "POST") {
      const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
      const participantId = String(body.participantId || "").trim().slice(0, 64);
      const displayName = String(body.displayName || "Participant").trim().slice(0, 60);
      const raised = Boolean(body.raised);
      if (!participantId) return Response.json({ error: "participantId required" }, { status: 400 });
      if (raised) {
        this.ctx.storage.sql.exec(
          "INSERT OR REPLACE INTO hands (participant_id, display_name, raised_at) VALUES (?, ?, ?)",
          participantId,
          displayName,
          Date.now()
        );
      } else {
        this.ctx.storage.sql.exec("DELETE FROM hands WHERE participant_id = ?", participantId);
      }
      const snap = this.getSnapshot();
      this.broadcast({ type: "hands_updated", ...snap });
      return Response.json(snap);
    }

    if (url.pathname === "/hands/clear" && request.method === "POST") {
      this.ctx.storage.sql.exec("DELETE FROM hands");
      const snap = this.getSnapshot();
      this.broadcast({ type: "hands_updated", ...snap });
      return Response.json(snap);
    }

    if (url.pathname === "/reaction" && request.method === "POST") {
      const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
      const emoji = String(body.emoji || "");
      if (!ALLOWED_REACTIONS.has(emoji)) {
        return Response.json({ error: "Unsupported reaction" }, { status: 400 });
      }
      this.ctx.storage.sql.exec(
        "INSERT INTO reaction_counts (emoji, total) VALUES (?, 1) ON CONFLICT(emoji) DO UPDATE SET total = total + 1",
        emoji
      );
      const snap = this.getSnapshot();
      this.broadcast({ type: "reaction", emoji, ...snap });
      return Response.json(snap);
    }

    if (url.pathname === "/notify" && request.method === "POST") {
      const payload = (await request.json().catch(() => ({}))) as Record<string, unknown>;
      this.broadcast(payload);
      return Response.json({ ok: true });
    }

    return Response.json({ error: "Not found" }, { status: 404 });
  }

  webSocketClose(): void {
    this.broadcast({ type: "presence", viewers: Math.max(1, this.ctx.getWebSockets().length) });
  }
}

async function notifyRoom(env: Env, roomCode: string, payload: Record<string, unknown>): Promise<void> {
  if (!env.SHOWOFF_ROOM) return;
  try {
    const id = env.SHOWOFF_ROOM.idFromName(roomCode.toUpperCase());
    const stub = env.SHOWOFF_ROOM.get(id);
    await stub.fetch("https://do/notify", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
    });
  } catch {
    /* non-fatal */
  }
}

async function getRoomRealtimeState(env: Env, roomCode: string): Promise<Record<string, unknown>> {
  if (!env.SHOWOFF_ROOM) return { hands: [], reactions: {}, viewers: 1 };
  try {
    const id = env.SHOWOFF_ROOM.idFromName(roomCode.toUpperCase());
    const stub = env.SHOWOFF_ROOM.get(id);
    const res = await stub.fetch("https://do/state");
    return (await res.json()) as Record<string, unknown>;
  } catch {
    return { hands: [], reactions: {}, viewers: 1 };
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
        const [decks, rooms] = await Promise.all([
          env.SHOWOFF_DB.prepare("SELECT COUNT(*) AS n FROM decks").first<{ n: number }>(),
          env.SHOWOFF_DB.prepare("SELECT COUNT(*) AS n FROM live_rooms WHERE status = 'live'").first<{ n: number }>(),
        ]);
        return json(
          {
            ok: true,
            service: "likulabs-showoff-api",
            database: "likulabs-showoff-db",
            decks: decks?.n ?? 0,
            liveRooms: rooms?.n ?? 0,
          },
          request
        );
      }

      /* WebSocket upgrade for live room */
      const wsMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/ws$/i);
      if (wsMatch && request.headers.get("Upgrade") === "websocket") {
        const code = wsMatch[1].toUpperCase();
        const stub = env.SHOWOFF_ROOM.get(env.SHOWOFF_ROOM.idFromName(code));
        return stub.fetch(request);
      }

      /* List public starter decks + signed-in user's personal decks/lessons */
      if (path === "/v1/decks" && request.method === "GET") {
        const session = await resolveSession(request, env);
        const rows = session.user
          ? await env.SHOWOFF_DB.prepare(
              "SELECT id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public, created_at FROM decks WHERE is_public = 1 OR owner_user_id = ? ORDER BY CASE WHEN owner_user_id = ? THEN 0 ELSE 1 END, updated_at DESC LIMIT 40"
            )
              .bind(session.user.id, session.user.id)
              .all()
          : await env.SHOWOFF_DB.prepare(
              "SELECT id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public, created_at FROM decks WHERE is_public = 1 ORDER BY updated_at DESC LIMIT 20"
            ).all();
        const decks = (rows.results || []).map((r: Record<string, unknown>) => ({
          ...r,
          slides: JSON.parse(String(r.slides_json || "[]")),
          isOwner: Boolean(session.user && r.owner_user_id === session.user.id),
        }));
        return json({ decks }, request);
      }

      /* Create a persistent Presentation, Teacher Lesson, or Livestream Deck (requires LikuLabs SSO) */
      if (path === "/v1/decks" && request.method === "POST") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Sign in with your LikuLabs Account to create decks and lessons." }, request, 401);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const title = String(body.title || "").trim().slice(0, 120);
        const modeRaw = String(body.mode || "presentation").trim();
        const mode = modeRaw === "lesson" || modeRaw === "livestream" ? modeRaw : "presentation";
        const subjectTag = String(body.subjectTag || "General").trim().slice(0, 50) || "General";
        const streamUrl = String(body.streamUrl || "").trim().slice(0, 240) || null;
        if (streamUrl && !streamUrl.startsWith("https://")) {
          return json({ error: "Stream URL must start with https://" }, request, 400);
        }
        const rawSlides = Array.isArray(body.slides) ? body.slides : [];
        const slides = rawSlides
          .slice(0, 30)
          .map((s: unknown, idx: number) => {
            const obj = (s || {}) as Record<string, unknown>;
            return {
              title: String(obj.title || `Slide ${idx + 1}`).trim().slice(0, 120),
              subtitle: String(obj.subtitle || "").trim().slice(0, 200),
              notes: String(obj.notes || "").trim().slice(0, 500),
              cue: String(obj.cue || "").trim().slice(0, 240),
            };
          })
          .filter((s) => s.title.length > 0);
        if (title.length < 3 || slides.length === 0) {
          return json({ error: "Provide a title (3+ chars) and at least 1 slide." }, request, 400);
        }
        const id = "deck_" + crypto.randomUUID().replace(/-/g, "").slice(0, 12);
        await env.SHOWOFF_DB.prepare(
          "INSERT INTO decks (id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 0)"
        )
          .bind(
            id,
            session.user.id,
            session.user.displayName || session.user.email,
            title,
            mode,
            subjectTag,
            streamUrl,
            JSON.stringify(slides)
          )
          .run();
        return json({ ok: true, id, title, mode, slides }, request, 201);
      }

      /* Delete owned deck */
      const delDeckMatch = path.match(/^\/v1\/decks\/([a-z0-9_-]+)$/i);
      if (delDeckMatch && request.method === "DELETE") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Authentication required." }, request, 401);
        }
        await env.SHOWOFF_DB.prepare("DELETE FROM decks WHERE id = ? AND owner_user_id = ?")
          .bind(delDeckMatch[1], session.user.id)
          .run();
        return json({ ok: true, deleted: delDeckMatch[1] }, request);
      }

      /* List active live rooms */
      if (path === "/v1/rooms" && request.method === "GET") {
        const rows = await env.SHOWOFF_DB.prepare(
          "SELECT room_code, deck_id, host_name, title, mode, status, active_slide_index, created_at FROM live_rooms WHERE status = 'live' ORDER BY updated_at DESC LIMIT 20"
        ).all();
        return json({ rooms: rows.results }, request);
      }

      /* Launch a real live room from any deck/lesson (requires LikuLabs SSO) */
      if (path === "/v1/rooms" && request.method === "POST") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Sign in with your LikuLabs Account to launch a live room." }, request, 401);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const deckId = String(body.deckId || "").trim();
        const deck = await env.SHOWOFF_DB.prepare(
          "SELECT id, title, mode, stream_url FROM decks WHERE id = ? AND (is_public = 1 OR owner_user_id = ?)"
        )
          .bind(deckId, session.user.id)
          .first<{ id: string; title: string; mode: string; stream_url: string | null }>();
        if (!deck) {
          return json({ error: "Deck not found." }, request, 404);
        }
        const roomCode = generateRoomCode();
        await env.SHOWOFF_DB.prepare(
          "INSERT INTO live_rooms (room_code, deck_id, host_user_id, host_name, title, mode, status, active_slide_index, stream_url) VALUES (?, ?, ?, ?, ?, ?, 'live', 0, ?)"
        )
          .bind(
            roomCode,
            deck.id,
            session.user.id,
            session.user.displayName || session.user.email,
            deck.title,
            deck.mode,
            deck.stream_url
          )
          .run();
        return json({ ok: true, roomCode, title: deck.title, mode: deck.mode }, request, 201);
      }

      /* Get complete room state (D1 durable state + Durable Object realtime state) */
      const roomMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})$/i);
      if (roomMatch && request.method === "GET") {
        const code = roomMatch[1].toUpperCase();
        const room = await env.SHOWOFF_DB.prepare(
          `SELECT r.room_code, r.deck_id, r.host_user_id, r.host_name, r.title, r.mode, r.status, r.active_slide_index, r.stream_url, r.created_at,
                  d.slides_json, d.subject_tag
           FROM live_rooms r
           JOIN decks d ON d.id = r.deck_id
           WHERE r.room_code = ?`
        )
          .bind(code)
          .first<Record<string, unknown>>();
        if (!room) {
          return json({ error: "Room code not found." }, request, 404);
        }
        const session = await resolveSession(request, env);
        const [pollsRes, qRes, capRes, realtime] = await Promise.all([
          env.SHOWOFF_DB.prepare(
            "SELECT id, question, options_json, votes_json, status, created_at FROM room_polls WHERE room_code = ? ORDER BY created_at DESC LIMIT 10"
          )
            .bind(code)
            .all(),
          env.SHOWOFF_DB.prepare(
            "SELECT id, author_name, body, upvotes, status, created_at FROM room_questions WHERE room_code = ? ORDER BY CASE status WHEN 'pinned' THEN 0 WHEN 'open' THEN 1 ELSE 2 END, upvotes DESC, created_at DESC LIMIT 40"
          )
            .bind(code)
            .all(),
          env.SHOWOFF_DB.prepare(
            "SELECT id, speaker_name, text, created_at FROM room_captions WHERE room_code = ? ORDER BY created_at DESC LIMIT 15"
          )
            .bind(code)
            .all(),
          getRoomRealtimeState(env, code),
        ]);
        const isHost = Boolean(
          room.host_user_id === "system_likulabs" ||
            (session.user && session.user.id === room.host_user_id)
        );
        return json(
          {
            room: {
              roomCode: room.room_code,
              deckId: room.deck_id,
              hostName: room.host_name,
              title: room.title,
              mode: room.mode,
              subjectTag: room.subject_tag,
              status: room.status,
              activeSlideIndex: Number(room.active_slide_index || 0),
              streamUrl: room.stream_url,
              slides: JSON.parse(String(room.slides_json || "[]")),
              isHost,
            },
            polls: (pollsRes.results || []).map((p: Record<string, unknown>) => ({
              id: p.id,
              question: p.question,
              options: JSON.parse(String(p.options_json || "[]")),
              votes: JSON.parse(String(p.votes_json || "[]")),
              status: p.status,
            })),
            questions: qRes.results || [],
            captions: (capRes.results || []).reverse(),
            realtime,
          },
          request
        );
      }

      /* Advance slide live */
      const slideMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/slide$/i);
      if (slideMatch && request.method === "POST") {
        const code = slideMatch[1].toUpperCase();
        const room = await env.SHOWOFF_DB.prepare(
          "SELECT host_user_id, deck_id FROM live_rooms WHERE room_code = ?"
        )
          .bind(code)
          .first<{ host_user_id: string; deck_id: string }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (room.host_user_id !== "system_likulabs" && (!session.user || session.user.id !== room.host_user_id)) {
          return json({ error: "Only the room host can advance slides." }, request, 403);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const idx = Math.max(0, Math.floor(Number(body.slideIndex || 0)));
        await env.SHOWOFF_DB.prepare(
          "UPDATE live_rooms SET active_slide_index = ?, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE room_code = ?"
        )
          .bind(idx, code)
          .run();
        await notifyRoom(env, code, { type: "slide_changed", activeSlideIndex: idx });
        return json({ ok: true, activeSlideIndex: idx }, request);
      }

      /* Create a new live poll */
      const createPollMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/polls$/i);
      if (createPollMatch && request.method === "POST") {
        const code = createPollMatch[1].toUpperCase();
        const room = await env.SHOWOFF_DB.prepare("SELECT host_user_id FROM live_rooms WHERE room_code = ?")
          .bind(code)
          .first<{ host_user_id: string }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (room.host_user_id !== "system_likulabs" && (!session.user || session.user.id !== room.host_user_id)) {
          return json({ error: "Only the host can create polls." }, request, 403);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const question = String(body.question || "").trim().slice(0, 160);
        const options = (Array.isArray(body.options) ? body.options : [])
          .map((o) => String(o || "").trim().slice(0, 80))
          .filter(Boolean)
          .slice(0, 5);
        if (question.length < 4 || options.length < 2) {
          return json({ error: "Poll requires a question and at least 2 options." }, request, 400);
        }
        const id = "poll_" + crypto.randomUUID().replace(/-/g, "").slice(0, 10);
        const votes = options.map(() => 0);
        await env.SHOWOFF_DB.prepare(
          "INSERT INTO room_polls (id, room_code, question, options_json, votes_json, status) VALUES (?, ?, ?, ?, ?, 'open')"
        )
          .bind(id, code, question, JSON.stringify(options), JSON.stringify(votes))
          .run();
        await notifyRoom(env, code, { type: "poll_created", pollId: id });
        return json({ ok: true, id, question, options, votes }, request, 201);
      }

      /* Vote in a live poll (open to audience & students!) */
      const votePollMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/polls\/([a-z0-9_-]+)\/vote$/i);
      if (votePollMatch && request.method === "POST") {
        const code = votePollMatch[1].toUpperCase();
        const pollId = votePollMatch[2];
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const optionIndex = Math.floor(Number(body.optionIndex));
        const poll = await env.SHOWOFF_DB.prepare(
          "SELECT options_json, votes_json FROM room_polls WHERE id = ? AND room_code = ? AND status = 'open'"
        )
          .bind(pollId, code)
          .first<{ options_json: string; votes_json: string }>();
        if (!poll) return json({ error: "Open poll not found." }, request, 404);
        const options = JSON.parse(poll.options_json) as string[];
        const votes = JSON.parse(poll.votes_json) as number[];
        if (!Number.isInteger(optionIndex) || optionIndex < 0 || optionIndex >= options.length) {
          return json({ error: "Invalid poll option." }, request, 400);
        }
        votes[optionIndex] = (votes[optionIndex] || 0) + 1;
        await env.SHOWOFF_DB.prepare("UPDATE room_polls SET votes_json = ? WHERE id = ?")
          .bind(JSON.stringify(votes), pollId)
          .run();
        await notifyRoom(env, code, { type: "poll_updated", pollId, votes });
        return json({ ok: true, pollId, votes }, request);
      }

      /* Audience/Student Q&A submission */
      const qCreateMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/questions$/i);
      if (qCreateMatch && request.method === "POST") {
        const code = qCreateMatch[1].toUpperCase();
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const session = await resolveSession(request, env);
        const authorName =
          String(body.authorName || (session.user ? session.user.displayName : "Guest")).trim().slice(0, 60) || "Guest";
        const qBody = String(body.body || "").trim().slice(0, 320);
        if (qBody.length < 4) return json({ error: "Question must be at least 4 characters." }, request, 400);
        const id = "q_" + crypto.randomUUID().replace(/-/g, "").slice(0, 10);
        await env.SHOWOFF_DB.prepare(
          "INSERT INTO room_questions (id, room_code, author_name, body, upvotes, status) VALUES (?, ?, ?, ?, 1, 'open')"
        )
          .bind(id, code, authorName, qBody)
          .run();
        await notifyRoom(env, code, { type: "question_added", questionId: id });
        return json({ ok: true, id, authorName, body: qBody, upvotes: 1, status: "open" }, request, 201);
      }

      /* Upvote question */
      const qUpMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/questions\/([a-z0-9_-]+)\/upvote$/i);
      if (qUpMatch && request.method === "POST") {
        const code = qUpMatch[1].toUpperCase();
        const qId = qUpMatch[2];
        await env.SHOWOFF_DB.prepare(
          "UPDATE room_questions SET upvotes = upvotes + 1 WHERE id = ? AND room_code = ?"
        )
          .bind(qId, code)
          .run();
        await notifyRoom(env, code, { type: "question_updated", questionId: qId });
        return json({ ok: true, questionId: qId }, request);
      }

      /* Push live caption line */
      const capMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/captions$/i);
      if (capMatch && request.method === "POST") {
        const code = capMatch[1].toUpperCase();
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const session = await resolveSession(request, env);
        const speaker = String(body.speakerName || (session.user ? session.user.displayName : "Presenter")).trim().slice(0, 60);
        const text = String(body.text || "").trim().slice(0, 260);
        if (text.length < 2) return json({ error: "Caption text required." }, request, 400);
        const id = "cap_" + crypto.randomUUID().replace(/-/g, "").slice(0, 10);
        await env.SHOWOFF_DB.prepare(
          "INSERT INTO room_captions (id, room_code, speaker_name, text) VALUES (?, ?, ?, ?)"
        )
          .bind(id, code, speaker, text)
          .run();
        await notifyRoom(env, code, { type: "caption_added", id, speakerName: speaker, text });
        return json({ ok: true, id, speakerName: speaker, text }, request, 201);
      }

      /* Hands & Reactions delegated directly to ShowoffRoomDO */
      const handMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/hands$/i);
      if (handMatch && request.method === "POST") {
        const code = handMatch[1].toUpperCase();
        const stub = env.SHOWOFF_ROOM.get(env.SHOWOFF_ROOM.idFromName(code));
        const res = await stub.fetch("https://do/hand", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: await request.text(),
        });
        return json(await res.json(), request, res.status);
      }

      const rxMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/reactions$/i);
      if (rxMatch && request.method === "POST") {
        const code = rxMatch[1].toUpperCase();
        const stub = env.SHOWOFF_ROOM.get(env.SHOWOFF_ROOM.idFromName(code));
        const res = await stub.fetch("https://do/reaction", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: await request.text(),
        });
        return json(await res.json(), request, res.status);
      }

      return json({ error: "Not found." }, request, 404);
    } catch (err) {
      console.error(JSON.stringify({ event: "showoff_api_error", path, message: err instanceof Error ? err.message : String(err) }));
      return json({ error: "Internal server error." }, request, 500);
    }
  },
};
