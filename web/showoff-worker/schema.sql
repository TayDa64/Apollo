-- Dedicated D1 Database: likulabs-showoff-db
-- Presentations, Livestreams, Interactive Teacher Lessons, Live Rooms, Polls, Q&A & Captions

PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS decks (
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

CREATE TABLE IF NOT EXISTS live_rooms (
  room_code TEXT PRIMARY KEY,
  deck_id TEXT NOT NULL REFERENCES decks(id) ON DELETE CASCADE,
  host_user_id TEXT NOT NULL,
  host_name TEXT NOT NULL,
  title TEXT NOT NULL,
  mode TEXT NOT NULL DEFAULT 'presentation' CHECK (mode IN ('presentation', 'livestream', 'lesson')),
  status TEXT NOT NULL DEFAULT 'live' CHECK (status IN ('live', 'ended')),
  active_slide_index INTEGER NOT NULL DEFAULT 0,
  stream_url TEXT,
  captions_enabled INTEGER NOT NULL DEFAULT 1,
  active_interaction TEXT NOT NULL DEFAULT 'none' CHECK (active_interaction IN ('none', 'poll', 'question', 'hint', 'drilldown')),
  pinned_question_id TEXT,
  poll_results_visible INTEGER NOT NULL DEFAULT 1,
  active_hint_json TEXT,
  active_drilldown_json TEXT,
  announcement TEXT,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE TABLE IF NOT EXISTS room_polls (
  id TEXT PRIMARY KEY,
  room_code TEXT NOT NULL REFERENCES live_rooms(room_code) ON DELETE CASCADE,
  question TEXT NOT NULL,
  options_json TEXT NOT NULL,
  votes_json TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'open' CHECK (status IN ('open', 'closed')),
  results_visible INTEGER NOT NULL DEFAULT 1,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE TABLE IF NOT EXISTS room_questions (
  id TEXT PRIMARY KEY,
  room_code TEXT NOT NULL REFERENCES live_rooms(room_code) ON DELETE CASCADE,
  author_name TEXT NOT NULL,
  body TEXT NOT NULL,
  upvotes INTEGER NOT NULL DEFAULT 1,
  status TEXT NOT NULL DEFAULT 'open' CHECK (status IN ('open', 'pinned', 'answered')),
  answer_text TEXT,
  answered_at TEXT,
  escalated_from_ai INTEGER NOT NULL DEFAULT 0,
  dismissed_at TEXT,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE TABLE IF NOT EXISTS room_captions (
  id TEXT PRIMARY KEY,
  room_code TEXT NOT NULL REFERENCES live_rooms(room_code) ON DELETE CASCADE,
  speaker_name TEXT NOT NULL,
  text TEXT NOT NULL,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_decks_owner ON decks(owner_user_id, updated_at DESC);
CREATE INDEX IF NOT EXISTS idx_rooms_status ON live_rooms(status, updated_at DESC);
CREATE INDEX IF NOT EXISTS idx_polls_room ON room_polls(room_code, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_questions_room ON room_questions(room_code, upvotes DESC, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_captions_room ON room_captions(room_code, created_at DESC);
