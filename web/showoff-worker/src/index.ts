/**
 * LikuLabs Showoff API — Dedicated D1 + SQLite Durable Object Live Rooms Worker
 * Domain: https://showoff-api.likulabs.com
 * Supports Dual-Mode Studio (Build Deck <-> Go Live), Interactive Classroom Lessons,
 * Livestream Stages, real-time WebSocket broadcasts via ShowoffRoomDO, LikuLabs SSO,
 * and Gemini-backed / deterministic fallback AI helpers.
 */

import {
  askSubjectAi,
  generateOutlineToDeck,
  parseSlideSemantics,
  type SubjectGroundingContext,
} from "./ai.ts";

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
  GEMINI_API_KEY?: string;
}

export interface SlideMetricRecord {
  value: string;
  label: string;
  delta?: string;
}

export interface SlideChartRecord {
  title?: string;
  type: "bar" | "progress";
  items: Array<{ label: string; value: number; unit?: string }>;
}

export interface SlideRecord {
  id?: string;
  kind?: "authored-slide" | "imported-image" | "live-capture";
  template?:
    | "title"
    | "title-body"
    | "image-caption"
    | "two-column"
    | "code-focus"
    | "metrics"
    | "quote"
    | "notes-only";
  title: string;
  subtitle: string;
  eyebrow?: string;
  body?: string;
  bullets?: string[];
  code?: string;
  callout?: string;
  quoteAuthor?: string;
  quoteRole?: string;
  metrics?: SlideMetricRecord[];
  chart?: SlideChartRecord;
  notes: string;
  cue: string;
  coverSrc?: string;
  src?: string;
  posterSrc?: string;
  theme?: "likulabs" | "warm-editorial" | "studio-slate" | "chalkboard-lesson" | "crisp-paper" | "midnight-stage";
  align?: "left" | "center";
  titleScale?: "standard" | "display" | "compact";
  backdrop?: "none" | "glow" | "dots" | "grid";
  imageFit?: "contain" | "cover";
  transition?: "smooth" | "slide" | "zoom" | "none";
  showSlideNumber?: boolean;
}

const MAX_SLIDES_COUNT = 60;
const MAX_SLIDES_JSON_BYTES = 850 * 1024; // 870,400 bytes — safely under D1 1 MB limit
const MAX_ACTIVE_HINT_JSON_BYTES = 4000;
const MAX_ACTIVE_DRILLDOWN_JSON_BYTES = 6000;

const ALLOWED_ORIGINS = new Set([
  "https://showoff.likulabs.com",
  "https://www.likulabs.com",
  "https://likulabs.com",
  "https://apollo.likulabs.com",
  "https://civicbrief.likulabs.com",
]);

const LIKULABS_SUBDOMAIN_RE = /^https:\/\/[a-z0-9-]+\.likulabs\.com$/i;
const PAGES_SUBDOMAIN_RE = /^https:\/\/[a-z0-9-]+\.likulabs-showoff\.pages\.dev$/i;

const ALLOWED_REACTIONS = new Set(["👏", "👍", "🎉", "💡", "❤️", "🤔"]);
const VALID_INTERACTIONS = new Set(["none", "poll", "question", "hint", "drilldown"]);
const VALID_SLIDE_KINDS = new Set(["authored-slide", "imported-image", "live-capture"]);
const VALID_SLIDE_TEMPLATES = new Set([
  "title",
  "title-body",
  "image-caption",
  "two-column",
  "code-focus",
  "metrics",
  "quote",
  "notes-only",
]);
const VALID_SLIDE_THEMES = new Set([
  "likulabs",
  "warm-editorial",
  "studio-slate",
  "chalkboard-lesson",
  "crisp-paper",
  "midnight-stage",
]);
const VALID_SLIDE_ALIGNS = new Set(["left", "center"]);
const VALID_TITLE_SCALES = new Set(["standard", "display", "compact"]);
const VALID_BACKDROPS = new Set(["none", "glow", "dots", "grid"]);
const VALID_IMAGE_FITS = new Set(["contain", "cover"]);
const VALID_TRANSITIONS = new Set(["smooth", "slide", "zoom", "none"]);

function isOriginAllowed(origin: string): boolean {
  if (!origin) return false;
  return (
    ALLOWED_ORIGINS.has(origin) ||
    LIKULABS_SUBDOMAIN_RE.test(origin) ||
    PAGES_SUBDOMAIN_RE.test(origin)
  );
}

function corsHeaders(request: Request): Record<string, string> {
  const origin = request.headers.get("Origin") || "";
  const headers: Record<string, string> = {
    "Access-Control-Allow-Methods": "GET, POST, PUT, DELETE, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type",
    "Access-Control-Allow-Credentials": "true",
    Vary: "Origin",
  };
  if (isOriginAllowed(origin)) {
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

function sanitizeMediaSrc(value: unknown): string | undefined {
  if (typeof value !== "string") return undefined;
  const trimmed = value.trim();
  if (!trimmed) return undefined;
  if (
    trimmed.startsWith("https://") ||
    trimmed.startsWith("http://") ||
    trimmed.startsWith("/") ||
    /^data:image\/[a-z0-9+.-]+;base64,/i.test(trimmed)
  ) {
    return trimmed;
  }
  return undefined;
}

function safeJsonParse<T>(raw: unknown, fallback: T): T {
  if (typeof raw !== "string" || !raw.trim()) return fallback;
  try {
    return JSON.parse(raw) as T;
  } catch {
    return fallback;
  }
}

function normalizeAndValidateSlides(
  rawInput: unknown
): { ok: true; slides: SlideRecord[]; slidesJson: string } | { ok: false; status: number; error: string } {
  const rawSlides = Array.isArray(rawInput) ? rawInput : [];
  const slides: SlideRecord[] = rawSlides.slice(0, MAX_SLIDES_COUNT).map((item, idx) => {
    const obj = (item && typeof item === "object" ? item : {}) as Record<string, unknown>;
    const coverSrc = sanitizeMediaSrc(obj.coverSrc);
    const src = sanitizeMediaSrc(obj.src);
    const posterSrc = sanitizeMediaSrc(obj.posterSrc);
    const rawKind = typeof obj.kind === "string" ? obj.kind.trim() : "";
    const rawTemplate = typeof obj.template === "string" ? obj.template.trim() : "";
    const titleText = String(obj.title || "").trim().slice(0, 160);

    const slide: SlideRecord = {
      title: titleText || `Slide ${idx + 1}`,
      subtitle: String(obj.subtitle || "").trim().slice(0, 300),
      notes: String(obj.notes || "").trim().slice(0, 2000),
      cue: String(obj.cue || "").trim().slice(0, 400),
    };

    if (typeof obj.id === "string" && obj.id.trim()) {
      slide.id = obj.id.trim().slice(0, 80);
    }
    if (VALID_SLIDE_KINDS.has(rawKind)) {
      slide.kind = rawKind as SlideRecord["kind"];
    } else if (coverSrc || src || posterSrc) {
      slide.kind = "imported-image";
    }
    if (VALID_SLIDE_TEMPLATES.has(rawTemplate)) {
      slide.template = rawTemplate as SlideRecord["template"];
    }
    if (typeof obj.body === "string" && obj.body.trim()) {
      slide.body = obj.body.trim().slice(0, 4000);
    }
    if (Array.isArray(obj.bullets)) {
      const bullets = obj.bullets
        .map((b) => String(b || "").trim().slice(0, 300))
        .filter(Boolean)
        .slice(0, 15);
      if (bullets.length > 0) slide.bullets = bullets;
    }
    if (typeof obj.code === "string" && obj.code.length > 0) {
      slide.code = obj.code.slice(0, 8000);
    }
    if (typeof obj.eyebrow === "string" && obj.eyebrow.trim()) {
      slide.eyebrow = obj.eyebrow.trim().slice(0, 80);
    }
    if (typeof obj.callout === "string" && obj.callout.trim()) {
      slide.callout = obj.callout.trim().slice(0, 320);
    }
    if (typeof obj.quoteAuthor === "string" && obj.quoteAuthor.trim()) {
      slide.quoteAuthor = obj.quoteAuthor.trim().slice(0, 120);
    }
    if (typeof obj.quoteRole === "string" && obj.quoteRole.trim()) {
      slide.quoteRole = obj.quoteRole.trim().slice(0, 120);
    }
    if (Array.isArray(obj.metrics)) {
      const metrics = obj.metrics
        .slice(0, 4)
        .map((m) => {
          const rec = (m && typeof m === "object" ? m : {}) as Record<string, unknown>;
          const value = String(rec.value || "").trim().slice(0, 32);
          const label = String(rec.label || "").trim().slice(0, 80);
          const delta = typeof rec.delta === "string" && rec.delta.trim() ? rec.delta.trim().slice(0, 40) : undefined;
          return value || label ? { value, label, ...(delta ? { delta } : {}) } : null;
        })
        .filter((m): m is SlideMetricRecord => m !== null);
      if (metrics.length > 0) slide.metrics = metrics;
    }
    if (obj.chart && typeof obj.chart === "object") {
      const ch = obj.chart as Record<string, unknown>;
      const chartType = ch.type === "progress" ? "progress" : "bar";
      const rawItems = Array.isArray(ch.items) ? ch.items : [];
      const items = rawItems
        .slice(0, 8)
        .map((entry) => {
          const e = (entry && typeof entry === "object" ? entry : {}) as Record<string, unknown>;
          const label = String(e.label || "").trim().slice(0, 48);
          const num = Number(e.value);
          const unit = typeof e.unit === "string" && e.unit.trim() ? e.unit.trim().slice(0, 12) : undefined;
          return label && Number.isFinite(num) ? { label, value: Math.max(0, Math.min(1e9, num)), ...(unit ? { unit } : {}) } : null;
        })
        .filter((item): item is { label: string; value: number; unit?: string } => item !== null);
      if (items.length > 0) {
        slide.chart = {
          ...(typeof ch.title === "string" && ch.title.trim() ? { title: ch.title.trim().slice(0, 100) } : {}),
          type: chartType,
          items,
        };
      }
    }
    if (typeof obj.theme === "string" && VALID_SLIDE_THEMES.has(obj.theme.trim())) {
      slide.theme = obj.theme.trim() as SlideRecord["theme"];
    }
    if (typeof obj.align === "string" && VALID_SLIDE_ALIGNS.has(obj.align.trim())) {
      slide.align = obj.align.trim() as SlideRecord["align"];
    }
    if (typeof obj.titleScale === "string" && VALID_TITLE_SCALES.has(obj.titleScale.trim())) {
      slide.titleScale = obj.titleScale.trim() as SlideRecord["titleScale"];
    }
    if (typeof obj.backdrop === "string" && VALID_BACKDROPS.has(obj.backdrop.trim())) {
      slide.backdrop = obj.backdrop.trim() as SlideRecord["backdrop"];
    }
    if (typeof obj.imageFit === "string" && VALID_IMAGE_FITS.has(obj.imageFit.trim())) {
      slide.imageFit = obj.imageFit.trim() as SlideRecord["imageFit"];
    }
    if (typeof obj.transition === "string" && VALID_TRANSITIONS.has(obj.transition.trim())) {
      slide.transition = obj.transition.trim() as SlideRecord["transition"];
    }
    if (typeof obj.showSlideNumber === "boolean") {
      slide.showSlideNumber = obj.showSlideNumber;
    }
    if (coverSrc) slide.coverSrc = coverSrc;
    if (src) slide.src = src;
    if (posterSrc) slide.posterSrc = posterSrc;

    return slide;
  });

  if (slides.length === 0) {
    return { ok: false, status: 400, error: "Provide at least 1 slide." };
  }

  const slidesJson = JSON.stringify(slides);
  const byteLength = new TextEncoder().encode(slidesJson).byteLength;
  if (byteLength > MAX_SLIDES_JSON_BYTES) {
    return {
      ok: false,
      status: 413,
      error: "Deck slides payload exceeds 850 KB limit.",
    };
  }

  return { ok: true, slides, slidesJson };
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

function isRoomHost(roomHostUserId: string, session: AuthSessionResponse): boolean {
  return Boolean(
    roomHostUserId === "system_likulabs" ||
      (session.authenticated && session.user && session.user.id === roomHostUserId)
  );
}

/**
 * SQLite-backed Durable Object managing ephemeral real-time room state
 * (WebSocket clients, raised hands, live reactions, runtime cache, broadcast notifications).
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
        CREATE TABLE IF NOT EXISTS room_runtime (
          id INTEGER PRIMARY KEY CHECK (id = 1),
          runtime_json TEXT NOT NULL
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

  private getSnapshot(): {
    hands: Array<{ participantId: string; displayName: string; raisedAt: number }>;
    reactions: Record<string, number>;
    viewers: number;
    runtime?: Record<string, unknown>;
  } {
    const handsRows = this.ctx.storage.sql
      .exec<{ participant_id: string; display_name: string; raised_at: number }>(
        "SELECT participant_id, display_name, raised_at FROM hands ORDER BY raised_at ASC"
      )
      .toArray();
    const rxRows = this.ctx.storage.sql
      .exec<{ emoji: string; total: number }>("SELECT emoji, total FROM reaction_counts")
      .toArray();
    const runtimeRows = this.ctx.storage.sql
      .exec<{ runtime_json: string }>("SELECT runtime_json FROM room_runtime WHERE id = 1")
      .toArray();
    const reactions: Record<string, number> = {};
    for (const r of rxRows) reactions[r.emoji] = r.total;
    const snap: {
      hands: Array<{ participantId: string; displayName: string; raisedAt: number }>;
      reactions: Record<string, number>;
      viewers: number;
      runtime?: Record<string, unknown>;
    } = {
      hands: handsRows.map((h) => ({
        participantId: h.participant_id,
        displayName: h.display_name,
        raisedAt: h.raised_at,
      })),
      reactions,
      viewers: Math.max(1, this.ctx.getWebSockets().length),
    };
    if (runtimeRows[0]?.runtime_json) {
      const parsed = safeJsonParse<Record<string, unknown> | null>(runtimeRows[0].runtime_json, null);
      if (parsed) snap.runtime = parsed;
    }
    return snap;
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
      const displayName = String(body.displayName || "Participant").trim().slice(0, 60) || "Participant";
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

    if (url.pathname === "/hands/lower" && request.method === "POST") {
      const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
      const participantId = String(body.participantId || "").trim().slice(0, 64);
      if (!participantId) return Response.json({ error: "participantId required" }, { status: 400 });
      this.ctx.storage.sql.exec("DELETE FROM hands WHERE participant_id = ?", participantId);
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
      if (payload.type === "runtime_synced" && payload.room && typeof payload.room === "object") {
        this.ctx.storage.sql.exec(
          "INSERT OR REPLACE INTO room_runtime (id, runtime_json) VALUES (1, ?)",
          JSON.stringify(payload.room)
        );
      }
      this.broadcast(payload);
      return Response.json({ ok: true });
    }

    return Response.json({ error: "Not found" }, { status: 404 });
  }

  webSocketMessage(ws: WebSocket, message: string | ArrayBuffer): void {
    try {
      const raw = typeof message === "string" ? message : new TextDecoder().decode(message);
      const parsed = JSON.parse(raw) as { type?: unknown };
      if (parsed && parsed.type === "ping") {
        ws.send(JSON.stringify({ type: "pong", ts: Date.now() }));
      }
    } catch {
      /* ignore malformed client WebSocket payloads */
    }
  }

  webSocketClose(): void {
    this.broadcast({ type: "presence", viewers: Math.max(1, this.ctx.getWebSockets().length) });
  }

  webSocketError(ws: WebSocket, _err: unknown): void {
    try {
      ws.close(1011, "WebSocket error");
    } catch {
      /* ignore already-closed socket */
    }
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

async function buildRoomDetailResponse(
  env: Env,
  code: string,
  session: AuthSessionResponse
): Promise<Record<string, unknown> | null> {
  const room = await env.SHOWOFF_DB.prepare(
    `SELECT r.room_code, r.deck_id, r.host_user_id, r.host_name, r.title, r.mode, r.status,
            r.active_slide_index, r.stream_url, r.captions_enabled, r.active_interaction,
            r.pinned_question_id, r.poll_results_visible, r.active_hint_json,
            r.active_drilldown_json, r.announcement, r.created_at,
            d.slides_json, d.subject_tag
     FROM live_rooms r
     JOIN decks d ON d.id = r.deck_id
     WHERE r.room_code = ?`
  )
    .bind(code)
    .first<Record<string, unknown>>();
  if (!room) return null;

  const [pollsRes, qRes, capRes, realtime] = await Promise.all([
    env.SHOWOFF_DB.prepare(
      "SELECT id, question, options_json, votes_json, status, results_visible, created_at FROM room_polls WHERE room_code = ? ORDER BY created_at DESC LIMIT 10"
    )
      .bind(code)
      .all(),
    env.SHOWOFF_DB.prepare(
      `SELECT id, author_name, body, upvotes, status, answer_text, answered_at, escalated_from_ai, dismissed_at, created_at
       FROM room_questions
       WHERE room_code = ? AND dismissed_at IS NULL
       ORDER BY CASE status WHEN 'pinned' THEN 0 WHEN 'open' THEN 1 ELSE 2 END, upvotes DESC, created_at DESC
       LIMIT 40`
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

  const isHost = isRoomHost(String(room.host_user_id), session);
  return {
    room: {
      roomCode: room.room_code,
      deckId: room.deck_id,
      hostName: room.host_name,
      title: room.title,
      mode: room.mode,
      subjectTag: room.subject_tag,
      status: room.status,
      activeSlideIndex: Number(room.active_slide_index || 0),
      streamUrl: room.stream_url ?? null,
      captionsEnabled: Boolean(room.captions_enabled ?? 1),
      activeInteraction: String(room.active_interaction || "none"),
      pinnedQuestionId: room.pinned_question_id ?? null,
      pollResultsVisible: Boolean(room.poll_results_visible ?? 1),
      activeHint: safeJsonParse<Record<string, unknown> | null>(room.active_hint_json, null),
      activeDrilldown: safeJsonParse<Record<string, unknown> | null>(room.active_drilldown_json, null),
      announcement: room.announcement ?? null,
      slides: safeJsonParse<SlideRecord[]>(room.slides_json, []),
      isHost,
    },
    polls: (pollsRes.results || []).map((p: Record<string, unknown>) => ({
      id: p.id,
      question: p.question,
      options: safeJsonParse<string[]>(p.options_json, []),
      votes: safeJsonParse<number[]>(p.votes_json, []),
      status: p.status,
      resultsVisible: Boolean(p.results_visible ?? 1),
    })),
    questions: (qRes.results || []).map((q: Record<string, unknown>) => ({
      id: q.id,
      author_name: q.author_name,
      body: q.body,
      upvotes: Number(q.upvotes || 0),
      status: q.status,
      answer_text: q.answer_text ?? null,
      answered_at: q.answered_at ?? null,
      escalated_from_ai: Boolean(q.escalated_from_ai),
      dismissed_at: q.dismissed_at ?? null,
      created_at: q.created_at,
    })),
    captions: (capRes.results || []).slice().reverse(),
    realtime,
  };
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
              "SELECT id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public, created_at, updated_at FROM decks WHERE is_public = 1 OR owner_user_id = ? ORDER BY CASE WHEN owner_user_id = ? THEN 0 ELSE 1 END, updated_at DESC LIMIT 40"
            )
              .bind(session.user.id, session.user.id)
              .all()
          : await env.SHOWOFF_DB.prepare(
              "SELECT id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public, created_at, updated_at FROM decks WHERE is_public = 1 ORDER BY updated_at DESC LIMIT 20"
            ).all();
        const decks = (rows.results || []).map((r: Record<string, unknown>) => ({
          ...r,
          slides: safeJsonParse<SlideRecord[]>(r.slides_json, []),
          isOwner: Boolean(session.user && r.owner_user_id === session.user.id),
        }));
        return json({ decks }, request);
      }

      /* Get single deck by id (public or owned) */
      const getDeckMatch = path.match(/^\/v1\/decks\/([a-z0-9_-]+)$/i);
      if (getDeckMatch && request.method === "GET") {
        const deckId = getDeckMatch[1];
        const session = await resolveSession(request, env);
        const row = session.user
          ? await env.SHOWOFF_DB.prepare(
              "SELECT id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public, created_at, updated_at FROM decks WHERE id = ? AND (is_public = 1 OR owner_user_id = ?)"
            )
              .bind(deckId, session.user.id)
              .first<Record<string, unknown>>()
          : await env.SHOWOFF_DB.prepare(
              "SELECT id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public, created_at, updated_at FROM decks WHERE id = ? AND is_public = 1"
            )
              .bind(deckId)
              .first<Record<string, unknown>>();
        if (!row) {
          return json({ error: "Deck not found." }, request, 404);
        }
        return json(
          {
            deck: {
              ...row,
              slides: safeJsonParse<SlideRecord[]>(row.slides_json, []),
              isOwner: Boolean(session.user && row.owner_user_id === session.user.id),
            },
          },
          request
        );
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
        if (title.length < 3) {
          return json({ error: "Provide a title (3+ chars) and at least 1 slide." }, request, 400);
        }
        const normalized = normalizeAndValidateSlides(body.slides);
        if (!normalized.ok) {
          return json({ error: normalized.error }, request, normalized.status);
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
            normalized.slidesJson
          )
          .run();
        return json({ ok: true, id, title, mode, subjectTag, slides: normalized.slides }, request, 201);
      }

      /* Update owned deck */
      const putDeckMatch = path.match(/^\/v1\/decks\/([a-z0-9_-]+)$/i);
      if (putDeckMatch && request.method === "PUT") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Authentication required." }, request, 401);
        }
        const deckId = putDeckMatch[1];
        const existing = await env.SHOWOFF_DB.prepare(
          "SELECT id, owner_user_id, title, mode, subject_tag, stream_url, slides_json FROM decks WHERE id = ?"
        )
          .bind(deckId)
          .first<{
            id: string;
            owner_user_id: string;
            title: string;
            mode: string;
            subject_tag: string;
            stream_url: string | null;
            slides_json: string;
          }>();
        if (!existing) {
          return json({ error: "Deck not found." }, request, 404);
        }
        if (existing.owner_user_id !== session.user.id) {
          return json({ error: "Only the deck owner can update this deck." }, request, 403);
        }

        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const title =
          body.title !== undefined ? String(body.title || "").trim().slice(0, 120) : existing.title;
        if (title.length < 3) {
          return json({ error: "Deck title must be at least 3 characters." }, request, 400);
        }
        const modeRaw = body.mode !== undefined ? String(body.mode || "").trim() : existing.mode;
        const mode = modeRaw === "lesson" || modeRaw === "livestream" ? modeRaw : "presentation";
        const subjectTag =
          body.subjectTag !== undefined
            ? String(body.subjectTag || "General").trim().slice(0, 50) || "General"
            : existing.subject_tag;

        let streamUrl = existing.stream_url;
        if (body.streamUrl !== undefined) {
          const nextStream = String(body.streamUrl || "").trim().slice(0, 240);
          streamUrl = nextStream || null;
          if (streamUrl && !streamUrl.startsWith("https://")) {
            return json({ error: "Stream URL must start with https://" }, request, 400);
          }
        }

        let slides = safeJsonParse<SlideRecord[]>(existing.slides_json, []);
        let slidesJson = existing.slides_json;
        if (body.slides !== undefined) {
          const normalized = normalizeAndValidateSlides(body.slides);
          if (!normalized.ok) {
            return json({ error: normalized.error }, request, normalized.status);
          }
          slides = normalized.slides;
          slidesJson = normalized.slidesJson;
        }

        await env.SHOWOFF_DB.prepare(
          "UPDATE decks SET title = ?, mode = ?, subject_tag = ?, stream_url = ?, slides_json = ?, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE id = ? AND owner_user_id = ?"
        )
          .bind(title, mode, subjectTag, streamUrl, slidesJson, deckId, session.user.id)
          .run();

        return json({ ok: true, id: deckId, title, mode, subjectTag, slides }, request);
      }

      /* Delete owned deck */
      const delDeckMatch = path.match(/^\/v1\/decks\/([a-z0-9_-]+)$/i);
      if (delDeckMatch && request.method === "DELETE") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Authentication required." }, request, 401);
        }
        const deckId = delDeckMatch[1];
        const existing = await env.SHOWOFF_DB.prepare("SELECT owner_user_id FROM decks WHERE id = ?")
          .bind(deckId)
          .first<{ owner_user_id: string }>();
        if (!existing) {
          return json({ error: "Deck not found." }, request, 404);
        }
        if (existing.owner_user_id !== session.user.id) {
          return json({ error: "Only the deck owner can delete this deck." }, request, 403);
        }
        await env.SHOWOFF_DB.prepare("DELETE FROM decks WHERE id = ? AND owner_user_id = ?")
          .bind(deckId, session.user.id)
          .run();
        return json({ ok: true, deleted: deckId }, request);
      }

      /* List active live rooms */
      if (path === "/v1/rooms" && request.method === "GET") {
        const rows = await env.SHOWOFF_DB.prepare(
          "SELECT room_code, deck_id, host_name, title, mode, status, active_slide_index, created_at FROM live_rooms WHERE status = 'live' ORDER BY updated_at DESC LIMIT 20"
        ).all();
        return json({ rooms: rows.results }, request);
      }

      /* Launch a real live room from existing deckId OR inline deck payload (requires LikuLabs SSO) */
      if (path === "/v1/rooms" && request.method === "POST") {
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Sign in with your LikuLabs Account to launch a live room." }, request, 401);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const requestedDeckId = String(body.deckId || "").trim();

        let deck: { id: string; title: string; mode: string; stream_url: string | null } | null = null;

        if (requestedDeckId) {
          deck = await env.SHOWOFF_DB.prepare(
            "SELECT id, title, mode, stream_url FROM decks WHERE id = ? AND (is_public = 1 OR owner_user_id = ?)"
          )
            .bind(requestedDeckId, session.user.id)
            .first<{ id: string; title: string; mode: string; stream_url: string | null }>();
          if (!deck) {
            return json({ error: "Deck not found." }, request, 404);
          }
        } else if (Array.isArray(body.slides)) {
          const title = String(body.title || "Untitled Live Deck").trim().slice(0, 120) || "Untitled Live Deck";
          const modeRaw = String(body.mode || "presentation").trim();
          const mode = modeRaw === "lesson" || modeRaw === "livestream" ? modeRaw : "presentation";
          const subjectTag = String(body.subjectTag || "General").trim().slice(0, 50) || "General";
          const streamUrl = String(body.streamUrl || "").trim().slice(0, 240) || null;
          if (streamUrl && !streamUrl.startsWith("https://")) {
            return json({ error: "Stream URL must start with https://" }, request, 400);
          }
          const normalized = normalizeAndValidateSlides(body.slides);
          if (!normalized.ok) {
            return json({ error: normalized.error }, request, normalized.status);
          }
          const newDeckId = "deck_" + crypto.randomUUID().replace(/-/g, "").slice(0, 12);
          await env.SHOWOFF_DB.prepare(
            "INSERT INTO decks (id, owner_user_id, owner_name, title, mode, subject_tag, stream_url, slides_json, is_public) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 0)"
          )
            .bind(
              newDeckId,
              session.user.id,
              session.user.displayName || session.user.email,
              title,
              mode,
              subjectTag,
              streamUrl,
              normalized.slidesJson
            )
            .run();
          deck = { id: newDeckId, title, mode, stream_url: streamUrl };
        } else {
          return json({ error: "Provide deckId or inline slides." }, request, 400);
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
        return json({ ok: true, roomCode, deckId: deck.id, title: deck.title, mode: deck.mode }, request, 201);
      }

      /* Get complete room state (D1 durable state + Durable Object realtime state) */
      const roomMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})$/i);
      if (roomMatch && request.method === "GET") {
        const code = roomMatch[1].toUpperCase();
        const session = await resolveSession(request, env);
        const detail = await buildRoomDetailResponse(env, code, session);
        if (!detail) {
          return json({ error: "Room code not found." }, request, 404);
        }
        return json(detail, request);
      }

      /* End / delete live room (authenticated owner only; system_likulabs demo rooms protected) */
      const endMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/end$/i);
      const delRoomMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})$/i);
      if ((endMatch && request.method === "POST") || (delRoomMatch && request.method === "DELETE")) {
        const code = (endMatch ? endMatch[1] : delRoomMatch![1]).toUpperCase();
        const session = await resolveSession(request, env);
        if (!session.authenticated || !session.user) {
          return json({ error: "Authentication required to end a live room." }, request, 401);
        }
        const room = await env.SHOWOFF_DB.prepare(
          "SELECT host_user_id FROM live_rooms WHERE room_code = ?"
        )
          .bind(code)
          .first<{ host_user_id: string }>();
        if (!room) {
          return json({ error: "Room not found." }, request, 404);
        }
        if (room.host_user_id === "system_likulabs") {
          return json({ error: "Public demo rooms cannot be ended." }, request, 403);
        }
        if (room.host_user_id !== session.user.id) {
          return json({ error: "Only the room owner can end this live room." }, request, 403);
        }
        await env.SHOWOFF_DB.prepare(
          "UPDATE live_rooms SET status = 'ended', updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE room_code = ?"
        )
          .bind(code)
          .run();
        await notifyRoom(env, code, { type: "session_closed", roomCode: code });
        return json({ ok: true, status: "ended" }, request);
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
        if (!isRoomHost(room.host_user_id, session)) {
          return json({ error: "Only the room host can advance slides." }, request, 403);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const rawSlideIndex = Number(body.slideIndex);
        const idx = Number.isFinite(rawSlideIndex) ? Math.max(0, Math.floor(rawSlideIndex)) : 0;
        await env.SHOWOFF_DB.prepare(
          "UPDATE live_rooms SET active_slide_index = ?, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE room_code = ?"
        )
          .bind(idx, code)
          .run();
        await notifyRoom(env, code, { type: "slide_changed", activeSlideIndex: idx });
        return json({ ok: true, activeSlideIndex: idx }, request);
      }

      /* Sync full studio runtime state (and optionally owned deck slides) */
      const syncMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/sync$/i);
      if (syncMatch && request.method === "POST") {
        const code = syncMatch[1].toUpperCase();
        const roomRow = await env.SHOWOFF_DB.prepare(
          `SELECT r.room_code, r.deck_id, r.host_user_id, r.active_slide_index,
                  r.captions_enabled, r.active_interaction, r.pinned_question_id,
                  r.poll_results_visible, r.active_hint_json, r.active_drilldown_json, r.announcement,
                  d.owner_user_id AS deck_owner_user_id
           FROM live_rooms r
           JOIN decks d ON d.id = r.deck_id
           WHERE r.room_code = ?`
        )
          .bind(code)
          .first<{
            room_code: string;
            deck_id: string;
            host_user_id: string;
            active_slide_index: number;
            captions_enabled: number;
            active_interaction: string;
            pinned_question_id: string | null;
            poll_results_visible: number;
            active_hint_json: string | null;
            active_drilldown_json: string | null;
            announcement: string | null;
            deck_owner_user_id: string;
          }>();
        if (!roomRow) return json({ error: "Room not found." }, request, 404);

        const session = await resolveSession(request, env);
        if (!isRoomHost(roomRow.host_user_id, session)) {
          return json({ error: "Only the room host can sync room state." }, request, 403);
        }

        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;

        let nextSlidesJson: string | null = null;
        if (body.slides !== undefined) {
          if (roomRow.host_user_id === "system_likulabs") {
            return json({ error: "Cannot mutate deck slides on public demo rooms." }, request, 403);
          }
          if (!session.authenticated || !session.user || session.user.id !== roomRow.deck_owner_user_id) {
            return json({ error: "Only the authenticated deck owner can mutate deck slides." }, request, 403);
          }
          const normalized = normalizeAndValidateSlides(body.slides);
          if (!normalized.ok) {
            return json({ error: normalized.error }, request, normalized.status);
          }
          nextSlidesJson = normalized.slidesJson;
        }

        const rawActiveSlideIndex = Number(body.activeSlideIndex);
        const activeSlideIndex =
          body.activeSlideIndex !== undefined
            ? Number.isFinite(rawActiveSlideIndex)
              ? Math.max(0, Math.floor(rawActiveSlideIndex))
              : 0
            : Number(roomRow.active_slide_index || 0);

        const activeInteraction =
          body.activeInteraction !== undefined && VALID_INTERACTIONS.has(String(body.activeInteraction))
            ? String(body.activeInteraction)
            : roomRow.active_interaction;

        const pinnedQuestionId =
          body.pinnedQuestionId !== undefined
            ? body.pinnedQuestionId === null
              ? null
              : String(body.pinnedQuestionId).trim().slice(0, 64) || null
            : roomRow.pinned_question_id;

        const captionsEnabled =
          body.captionsEnabled !== undefined
            ? body.captionsEnabled
              ? 1
              : 0
            : Number(roomRow.captions_enabled ?? 1);

        const pollResultsVisible =
          body.pollResultsVisible !== undefined
            ? body.pollResultsVisible
              ? 1
              : 0
            : Number(roomRow.poll_results_visible ?? 1);

        const encoder = new TextEncoder();

        let activeHintJson = roomRow.active_hint_json;
        if (body.activeHint !== undefined) {
          if (body.activeHint === null) {
            activeHintJson = null;
          } else {
            const serializedHint = JSON.stringify(body.activeHint);
            if (encoder.encode(serializedHint).byteLength > MAX_ACTIVE_HINT_JSON_BYTES) {
              return json(
                { error: `activeHint payload exceeds ${MAX_ACTIVE_HINT_JSON_BYTES} byte limit.` },
                request,
                413
              );
            }
            activeHintJson = serializedHint;
          }
        }

        let activeDrilldownJson = roomRow.active_drilldown_json;
        if (body.activeDrilldown !== undefined) {
          if (body.activeDrilldown === null) {
            activeDrilldownJson = null;
          } else {
            const serializedDrilldown = JSON.stringify(body.activeDrilldown);
            if (encoder.encode(serializedDrilldown).byteLength > MAX_ACTIVE_DRILLDOWN_JSON_BYTES) {
              return json(
                { error: `activeDrilldown payload exceeds ${MAX_ACTIVE_DRILLDOWN_JSON_BYTES} byte limit.` },
                request,
                413
              );
            }
            activeDrilldownJson = serializedDrilldown;
          }
        }

        if (nextSlidesJson !== null) {
          await env.SHOWOFF_DB.prepare(
            "UPDATE decks SET slides_json = ?, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE id = ?"
          )
            .bind(nextSlidesJson, roomRow.deck_id)
            .run();
        }

        const announcement =
          body.announcement !== undefined
            ? body.announcement === null
              ? null
              : String(body.announcement).trim().slice(0, 400) || null
            : roomRow.announcement;

        await env.SHOWOFF_DB.prepare(
          `UPDATE live_rooms
           SET active_slide_index = ?,
               active_interaction = ?,
               pinned_question_id = ?,
               captions_enabled = ?,
               poll_results_visible = ?,
               active_hint_json = ?,
               active_drilldown_json = ?,
               announcement = ?,
               updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now')
           WHERE room_code = ?`
        )
          .bind(
            activeSlideIndex,
            activeInteraction,
            pinnedQuestionId,
            captionsEnabled,
            pollResultsVisible,
            activeHintJson,
            activeDrilldownJson,
            announcement,
            code
          )
          .run();

        const detail = await buildRoomDetailResponse(env, code, session);
        const syncedRoom = detail?.room ?? {
          roomCode: code,
          activeSlideIndex,
          activeInteraction,
          pinnedQuestionId,
          captionsEnabled: Boolean(captionsEnabled),
          pollResultsVisible: Boolean(pollResultsVisible),
          activeHint: safeJsonParse(activeHintJson, null),
          activeDrilldown: safeJsonParse(activeDrilldownJson, null),
          announcement,
        };

        await notifyRoom(env, code, { type: "runtime_synced", room: syncedRoom });
        if (body.announcement !== undefined) {
          await notifyRoom(env, code, { type: "announcement_updated", announcement });
        }

        return json({ ok: true, room: syncedRoom }, request);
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
        if (!isRoomHost(room.host_user_id, session)) {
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
          "INSERT INTO room_polls (id, room_code, question, options_json, votes_json, status, results_visible) VALUES (?, ?, ?, ?, ?, 'open', 1)"
        )
          .bind(id, code, question, JSON.stringify(options), JSON.stringify(votes))
          .run();
        await notifyRoom(env, code, { type: "poll_created", pollId: id });
        return json({ ok: true, id, question, options, votes }, request, 201);
      }

      /* Update poll status or results visibility */
      const pollStatusMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/polls\/([a-z0-9_-]+)\/status$/i);
      if (pollStatusMatch && request.method === "POST") {
        const code = pollStatusMatch[1].toUpperCase();
        const pollId = pollStatusMatch[2];
        const room = await env.SHOWOFF_DB.prepare("SELECT host_user_id FROM live_rooms WHERE room_code = ?")
          .bind(code)
          .first<{ host_user_id: string }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (!isRoomHost(room.host_user_id, session)) {
          return json({ error: "Only the host can update poll status." }, request, 403);
        }
        const poll = await env.SHOWOFF_DB.prepare(
          "SELECT status, results_visible FROM room_polls WHERE id = ? AND room_code = ?"
        )
          .bind(pollId, code)
          .first<{ status: string; results_visible: number }>();
        if (!poll) return json({ error: "Poll not found." }, request, 404);

        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const nextStatus =
          body.status === "open" || body.status === "closed" ? body.status : poll.status;
        const nextResultsVisible =
          body.resultsVisible !== undefined
            ? Boolean(body.resultsVisible)
            : Boolean(poll.results_visible ?? 1);

        await env.SHOWOFF_DB.prepare(
          "UPDATE room_polls SET status = ?, results_visible = ? WHERE id = ? AND room_code = ?"
        )
          .bind(nextStatus, nextResultsVisible ? 1 : 0, pollId, code)
          .run();

        await notifyRoom(env, code, {
          type: "poll_updated",
          pollId,
          status: nextStatus,
          resultsVisible: nextResultsVisible,
        });
        return json(
          { ok: true, pollId, status: nextStatus, resultsVisible: nextResultsVisible },
          request
        );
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

      /* Audience/Student Q&A submission (including Escalate from Subject AI) */
      const qCreateMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/questions$/i);
      if (qCreateMatch && request.method === "POST") {
        const code = qCreateMatch[1].toUpperCase();
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const session = await resolveSession(request, env);
        const authorName =
          String(body.authorName || (session.user ? session.user.displayName : "Guest"))
            .trim()
            .slice(0, 60) || "Guest";
        const qBody = String(body.body || "").trim().slice(0, 320);
        const escalatedFromAi = Boolean(body.escalatedFromAi);
        if (qBody.length < 4) return json({ error: "Question must be at least 4 characters." }, request, 400);
        const roomExists = await env.SHOWOFF_DB.prepare("SELECT room_code FROM live_rooms WHERE room_code = ?")
          .bind(code)
          .first<{ room_code: string }>();
        if (!roomExists) return json({ error: "Room not found." }, request, 404);

        const id = "q_" + crypto.randomUUID().replace(/-/g, "").slice(0, 10);
        await env.SHOWOFF_DB.prepare(
          "INSERT INTO room_questions (id, room_code, author_name, body, upvotes, status, escalated_from_ai) VALUES (?, ?, ?, ?, 1, 'open', ?)"
        )
          .bind(id, code, authorName, qBody, escalatedFromAi ? 1 : 0)
          .run();
        await notifyRoom(env, code, { type: "question_added", questionId: id, escalatedFromAi });
        return json(
          {
            ok: true,
            id,
            authorName,
            body: qBody,
            upvotes: 1,
            status: "open",
            escalated_from_ai: escalatedFromAi,
          },
          request,
          201
        );
      }

      /* Upvote question */
      const qUpMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/questions\/([a-z0-9_-]+)\/upvote$/i);
      if (qUpMatch && request.method === "POST") {
        const code = qUpMatch[1].toUpperCase();
        const qId = qUpMatch[2];
        await env.SHOWOFF_DB.prepare(
          "UPDATE room_questions SET upvotes = upvotes + 1 WHERE id = ? AND room_code = ? AND dismissed_at IS NULL"
        )
          .bind(qId, code)
          .run();
        await notifyRoom(env, code, { type: "question_updated", questionId: qId });
        return json({ ok: true, questionId: qId }, request);
      }

      /* Moderate / answer / pin / dismiss question (host only) */
      const qStatusMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/questions\/([a-z0-9_-]+)\/status$/i);
      if (qStatusMatch && request.method === "POST") {
        const code = qStatusMatch[1].toUpperCase();
        const qId = qStatusMatch[2];
        const room = await env.SHOWOFF_DB.prepare(
          "SELECT host_user_id, pinned_question_id FROM live_rooms WHERE room_code = ?"
        )
          .bind(code)
          .first<{ host_user_id: string; pinned_question_id: string | null }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (!isRoomHost(room.host_user_id, session)) {
          return json({ error: "Only the host can moderate questions." }, request, 403);
        }

        const existingQ = await env.SHOWOFF_DB.prepare(
          "SELECT id, status, answer_text, dismissed_at FROM room_questions WHERE id = ? AND room_code = ?"
        )
          .bind(qId, code)
          .first<{ id: string; status: string; answer_text: string | null; dismissed_at: string | null }>();
        if (!existingQ) return json({ error: "Question not found." }, request, 404);

        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const requestedStatus = String(body.status || "").trim();
        if (!["open", "pinned", "answered", "dismissed"].includes(requestedStatus)) {
          return json({ error: "Status must be open, pinned, answered, or dismissed." }, request, 400);
        }

        const nowIso = new Date().toISOString().replace(/\.\d{3}Z$/, "Z");
        let nextAnswerText = existingQ.answer_text;
        let nextDismissedAt: string | null = null;

        if (requestedStatus === "dismissed") {
          nextDismissedAt = nowIso;
          await env.SHOWOFF_DB.prepare(
            "UPDATE room_questions SET dismissed_at = ? WHERE id = ? AND room_code = ?"
          )
            .bind(nextDismissedAt, qId, code)
            .run();
          if (room.pinned_question_id === qId) {
            await env.SHOWOFF_DB.prepare(
              "UPDATE live_rooms SET pinned_question_id = NULL, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE room_code = ?"
            )
              .bind(code)
              .run();
          }
        } else {
          if (body.answerText !== undefined) {
            nextAnswerText = String(body.answerText || "").trim().slice(0, 600) || null;
          }
          const answeredAt = requestedStatus === "answered" ? nowIso : null;
          await env.SHOWOFF_DB.prepare(
            "UPDATE room_questions SET status = ?, answer_text = ?, answered_at = ?, dismissed_at = NULL WHERE id = ? AND room_code = ?"
          )
            .bind(requestedStatus, nextAnswerText, answeredAt, qId, code)
            .run();

          if (requestedStatus === "pinned") {
            await env.SHOWOFF_DB.prepare(
              "UPDATE live_rooms SET pinned_question_id = ?, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE room_code = ?"
            )
              .bind(qId, code)
              .run();
          } else if (room.pinned_question_id === qId) {
            await env.SHOWOFF_DB.prepare(
              "UPDATE live_rooms SET pinned_question_id = NULL, updated_at = strftime('%Y-%m-%dT%H:%M:%SZ', 'now') WHERE room_code = ?"
            )
              .bind(code)
              .run();
          }
        }

        await notifyRoom(env, code, {
          type: "question_updated",
          questionId: qId,
          status: requestedStatus,
          answerText: nextAnswerText,
          dismissed_at: nextDismissedAt,
        });

        return json(
          {
            ok: true,
            questionId: qId,
            status: requestedStatus,
            answerText: nextAnswerText,
            dismissed_at: nextDismissedAt,
          },
          request
        );
      }

      /* Push live caption line */
      const capMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/captions$/i);
      if (capMatch && request.method === "POST") {
        const code = capMatch[1].toUpperCase();
        const room = await env.SHOWOFF_DB.prepare("SELECT host_user_id FROM live_rooms WHERE room_code = ?")
          .bind(code)
          .first<{ host_user_id: string }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (!isRoomHost(room.host_user_id, session)) {
          return json({ error: "Only the room host can publish captions." }, request, 403);
        }
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const speaker =
          String(body.speakerName || (session.user ? session.user.displayName : "Presenter"))
            .trim()
            .slice(0, 60) || "Presenter";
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

      /* Clear all raised hands (host only — verify auth BEFORE calling DO) */
      const handsClearMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/hands\/clear$/i);
      if (handsClearMatch && request.method === "POST") {
        const code = handsClearMatch[1].toUpperCase();
        const room = await env.SHOWOFF_DB.prepare("SELECT host_user_id FROM live_rooms WHERE room_code = ?")
          .bind(code)
          .first<{ host_user_id: string }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (!isRoomHost(room.host_user_id, session)) {
          return json({ error: "Only the room host can clear raised hands." }, request, 403);
        }
        const stub = env.SHOWOFF_ROOM.get(env.SHOWOFF_ROOM.idFromName(code));
        const res = await stub.fetch("https://do/hands/clear", { method: "POST" });
        return json(await res.json(), request, res.status);
      }

      /* Lower a specific participant's raised hand (host only — verify auth BEFORE calling DO) */
      const handLowerMatch = path.match(/^\/v1\/rooms\/([A-Z0-9]{4,12})\/hands\/([^/]+)\/lower$/i);
      if (handLowerMatch && request.method === "POST") {
        const code = handLowerMatch[1].toUpperCase();
        const participantId = decodeURIComponent(handLowerMatch[2]).trim().slice(0, 64);
        const room = await env.SHOWOFF_DB.prepare("SELECT host_user_id FROM live_rooms WHERE room_code = ?")
          .bind(code)
          .first<{ host_user_id: string }>();
        if (!room) return json({ error: "Room not found." }, request, 404);
        const session = await resolveSession(request, env);
        if (!isRoomHost(room.host_user_id, session)) {
          return json({ error: "Only the room host can lower raised hands." }, request, 403);
        }
        const stub = env.SHOWOFF_ROOM.get(env.SHOWOFF_ROOM.idFromName(code));
        const res = await stub.fetch("https://do/hands/lower", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ participantId }),
        });
        return json(await res.json(), request, res.status);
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

      /* AI: Outline to Deck */
      if (path === "/v1/ai/outline-to-deck" && request.method === "POST") {
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const topic = String(body.topic || "").trim();
        const outline = String(body.outline || "").trim();
        if (!topic && !outline) {
          return json({ error: "Provide a topic or outline." }, request, 400);
        }
        const result = await generateOutlineToDeck(
          {
            topic,
            outline,
            mode: typeof body.mode === "string" ? body.mode : "presentation",
            slideCount: typeof body.slideCount === "number" ? body.slideCount : undefined,
          },
          env.GEMINI_API_KEY
        );
        return json(result, request);
      }

      /* AI: Ask Subject AI (slide- and speaker-notes-grounded tutor) */
      if (path === "/v1/ai/ask-subject" && request.method === "POST") {
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const question = String(body.question || "").trim().slice(0, 600);
        if (question.length < 2) {
          return json({ error: "Provide a question (2+ chars)." }, request, 400);
        }

        const roomCode = String(body.roomCode || "").trim().toUpperCase();
        let ctx: SubjectGroundingContext = {
          deckTitle: String(body.deckTitle || "Live Session").trim().slice(0, 140) || "Live Session",
          subjectTag: String(body.subjectTag || "General").trim().slice(0, 60) || "General",
          slideTitle: String(body.slideTitle || "Current Slide").trim().slice(0, 160),
          slideSubtitle: String(body.slideSubtitle || "").trim().slice(0, 300),
          slideBody: String(body.slideBody || "").trim().slice(0, 4000),
          slideBullets: Array.isArray(body.slideBullets)
            ? body.slideBullets.map((b) => String(b || "").trim()).filter(Boolean).slice(0, 12)
            : [],
          slideCode: typeof body.slideCode === "string" ? body.slideCode.slice(0, 4000) : "",
          slideNotes: String(body.slideNotes || "").trim().slice(0, 2000),
          slideCue: String(body.slideCue || "").trim().slice(0, 400),
        };

        if (roomCode) {
          const roomRow = await env.SHOWOFF_DB.prepare(
            `SELECT r.active_slide_index, d.title AS deck_title, d.subject_tag, d.slides_json
             FROM live_rooms r
             JOIN decks d ON d.id = r.deck_id
             WHERE r.room_code = ?`
          )
            .bind(roomCode)
            .first<{
              active_slide_index: number;
              deck_title: string;
              subject_tag: string;
              slides_json: string;
            }>();
          if (roomRow) {
            const slides = safeJsonParse<SlideRecord[]>(roomRow.slides_json, []);
            const requestedIdx =
              body.slideIndex !== undefined ? Math.max(0, Math.floor(Number(body.slideIndex) || 0)) : roomRow.active_slide_index;
            const slide = slides[requestedIdx] || slides[roomRow.active_slide_index] || slides[0];
            ctx = {
              deckTitle: roomRow.deck_title || ctx.deckTitle,
              subjectTag: roomRow.subject_tag || ctx.subjectTag,
              slideTitle: slide?.title || ctx.slideTitle,
              slideSubtitle: slide?.subtitle || ctx.slideSubtitle,
              slideBody: slide?.body || ctx.slideBody,
              slideBullets: Array.isArray(slide?.bullets) && slide.bullets.length > 0 ? slide.bullets : ctx.slideBullets,
              slideCode: slide?.code || ctx.slideCode,
              slideNotes: slide?.notes || ctx.slideNotes,
              slideCue: slide?.cue || ctx.slideCue,
            };
          }
        }

        const result = await askSubjectAi(question, ctx, env.GEMINI_API_KEY);
        return json(result, request);
      }

      /* AI: Parse Slide Semantics */
      if (path === "/v1/ai/parse-slide" && request.method === "POST") {
        const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
        const result = await parseSlideSemantics(
          {
            imageBase64: typeof body.imageBase64 === "string" ? body.imageBase64 : undefined,
            slideTitle: typeof body.slideTitle === "string" ? body.slideTitle : undefined,
            slideBody: typeof body.slideBody === "string" ? body.slideBody : undefined,
            slideNotes: typeof body.slideNotes === "string" ? body.slideNotes : undefined,
          },
          env.GEMINI_API_KEY
        );
        return json(result, request);
      }

      return json({ error: "Not found." }, request, 404);
    } catch (err) {
      console.error(
        JSON.stringify({
          event: "showoff_api_error",
          path,
          message: err instanceof Error ? err.message : String(err),
        })
      );
      return json({ error: "Internal server error." }, request, 500);
    }
  },
};
