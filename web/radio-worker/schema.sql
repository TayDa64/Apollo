-- Dedicated D1 Database: likulabs-apollo-charts-db
-- Apollo Radio SiriusXM-style Genre Channels + Apple Music-style Community Charts & Voting

PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS channels (
  id TEXT PRIMARY KEY,
  channel_number INTEGER NOT NULL UNIQUE,
  slug TEXT NOT NULL UNIQUE,
  name TEXT NOT NULL,
  tagline TEXT NOT NULL,
  palette TEXT NOT NULL,
  sort_order INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS tracks (
  id TEXT PRIMARY KEY,
  creator_user_id TEXT NOT NULL,
  creator_name TEXT NOT NULL,
  title TEXT NOT NULL,
  channel_id TEXT NOT NULL REFERENCES channels(id) ON DELETE RESTRICT,
  bpm INTEGER NOT NULL DEFAULT 90,
  musical_key TEXT NOT NULL DEFAULT 'C Minor',
  duration_sec INTEGER NOT NULL DEFAULT 45,
  audio_r2_key TEXT NOT NULL,
  content_type TEXT NOT NULL DEFAULT 'audio/mpeg',
  cover_r2_key TEXT,
  cover_palette TEXT NOT NULL DEFAULT 'sage',
  notes TEXT NOT NULL DEFAULT '',
  parent_track_id TEXT REFERENCES tracks(id) ON DELETE SET NULL,
  remix_count INTEGER NOT NULL DEFAULT 0,
  midi_r2_key TEXT,
  stems_json TEXT NOT NULL DEFAULT '[]',
  remix_recipe_json TEXT,
  allow_remix INTEGER NOT NULL DEFAULT 1,
  vote_count INTEGER NOT NULL DEFAULT 1,
  play_count INTEGER NOT NULL DEFAULT 0,
  status TEXT NOT NULL DEFAULT 'published' CHECK (status IN ('published', 'hidden')),
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE TABLE IF NOT EXISTS track_votes (
  track_id TEXT NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
  user_id TEXT NOT NULL,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  PRIMARY KEY (track_id, user_id)
);

CREATE INDEX IF NOT EXISTS idx_tracks_channel ON tracks(channel_id, vote_count DESC);
CREATE INDEX IF NOT EXISTS idx_tracks_votes ON tracks(status, vote_count DESC, play_count DESC);
CREATE INDEX IF NOT EXISTS idx_tracks_created ON tracks(status, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_tracks_parent ON tracks(parent_track_id);
CREATE INDEX IF NOT EXISTS idx_votes_user ON track_votes(user_id);
