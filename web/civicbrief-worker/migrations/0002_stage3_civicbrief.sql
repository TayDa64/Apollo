-- Stage 3 Declarative DDL Migration (CREATE TABLE IF NOT EXISTS + CREATE INDEX IF NOT EXISTS only)
-- Missing columns on pre-existing Stage 2 tables are checked and added idempotently via PRAGMA table_info in scripts/apply_d1.mjs.

CREATE TABLE IF NOT EXISTS civic_agenda_items (
  id TEXT PRIMARY KEY,
  event_id TEXT NOT NULL,
  matter_id TEXT,
  title TEXT,
  item_type TEXT,
  fiscal_hint_usd REAL,
  summary_md TEXT,
  source_url TEXT
);

CREATE TABLE IF NOT EXISTS official_votes (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL,
  source TEXT,
  source_event_id TEXT,
  matter_id TEXT,
  person_name TEXT,
  office_title TEXT,
  vote_value TEXT,
  event_date TEXT,
  matter_title TEXT,
  source_url TEXT,
  elected INTEGER,
  roll_call_key TEXT,
  raw_json TEXT,
  UNIQUE(source, roll_call_key)
);

CREATE TABLE IF NOT EXISTS civic_measures (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL,
  election_date TEXT,
  measure_code TEXT,
  title TEXT NOT NULL,
  summary TEXT,
  status TEXT NOT NULL DEFAULT 'announced',
  official_text_url TEXT,
  fiscal_impact_url TEXT,
  pamphlet_url TEXT,
  source TEXT NOT NULL,
  source_note TEXT,
  created_at TEXT
);

CREATE TABLE IF NOT EXISTS civic_measure_sections (
  id TEXT PRIMARY KEY,
  measure_id TEXT NOT NULL,
  section TEXT NOT NULL,
  heading TEXT NOT NULL,
  body TEXT NOT NULL,
  attribution TEXT,
  source_url TEXT NOT NULL,
  fetched_at TEXT
);

CREATE TABLE IF NOT EXISTS measure_results (
  id TEXT PRIMARY KEY,
  measure_id TEXT NOT NULL,
  jurisdiction_id TEXT NOT NULL,
  area_id TEXT NOT NULL,
  area_name TEXT NOT NULL,
  yes_votes INTEGER NOT NULL,
  no_votes INTEGER NOT NULL,
  yes_percent TEXT,
  no_percent TEXT,
  reporting TEXT,
  reporting_time TEXT,
  as_of TEXT,
  status TEXT NOT NULL CHECK (status IN ('unofficial', 'certified')),
  source TEXT NOT NULL,
  source_url TEXT NOT NULL,
  certified_source_url TEXT,
  fetched_at TEXT NOT NULL,
  UNIQUE(measure_id, area_id)
);

CREATE TABLE IF NOT EXISTS state_cash_snapshots (
  id TEXT PRIMARY KEY,
  state_code TEXT NOT NULL,
  period_label TEXT NOT NULL,
  statement_date TEXT NOT NULL,
  statement_url TEXT NOT NULL,
  controller_name TEXT NOT NULL,
  receipts_actual_thousands REAL NOT NULL,
  receipts_estimate_thousands REAL NOT NULL,
  disbursements_actual_thousands REAL NOT NULL,
  disbursements_estimate_thousands REAL NOT NULL,
  beginning_cash_label TEXT NOT NULL,
  ending_cash_label TEXT NOT NULL,
  unused_borrowable_label TEXT NOT NULL,
  lines_json TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS user_bookmarks (
  user_id TEXT NOT NULL,
  item_type TEXT NOT NULL,
  item_id TEXT NOT NULL,
  jurisdiction_id TEXT,
  title TEXT NOT NULL,
  url TEXT,
  metadata_json TEXT NOT NULL DEFAULT '{}',
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  PRIMARY KEY (user_id, item_type, item_id)
);

CREATE TABLE IF NOT EXISTS user_chat_history (
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  jurisdiction_id TEXT NOT NULL,
  workspace_title TEXT NOT NULL,
  messages_json TEXT NOT NULL,
  updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE TABLE IF NOT EXISTS user_petitions (
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  jurisdiction_id TEXT NOT NULL,
  title TEXT NOT NULL,
  petition_type TEXT NOT NULL,
  draft_json TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'draft',
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_civic_events_jur_starts ON civic_events(jurisdiction_id, starts_at DESC);
CREATE UNIQUE INDEX IF NOT EXISTS idx_civic_events_source_event ON civic_events(source, source_event_id);
CREATE INDEX IF NOT EXISTS idx_civic_agenda_items_event ON civic_agenda_items(event_id);
CREATE INDEX IF NOT EXISTS idx_official_votes_jur_date ON official_votes(jurisdiction_id, event_date DESC);
CREATE UNIQUE INDEX IF NOT EXISTS idx_official_votes_source_rc ON official_votes(source, roll_call_key);
CREATE INDEX IF NOT EXISTS idx_civic_measures_jur_date ON civic_measures(jurisdiction_id, election_date DESC);
CREATE INDEX IF NOT EXISTS idx_measure_results_measure ON measure_results(measure_id);
CREATE UNIQUE INDEX IF NOT EXISTS idx_measure_results_measure_area ON measure_results(measure_id, area_id);
CREATE INDEX IF NOT EXISTS idx_user_bookmarks_user ON user_bookmarks(user_id, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_user_chat_history_user ON user_chat_history(user_id, updated_at DESC);
CREATE INDEX IF NOT EXISTS idx_user_petitions_user ON user_petitions(user_id, updated_at DESC);
