-- Dedicated D1 Database: likulabs-civicbrief-db
-- Hierarchical National Civic Schema (National -> State -> Regional -> County -> Municipal)

PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS jurisdictions (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  tier TEXT NOT NULL CHECK (tier IN ('National', 'State', 'Regional', 'County', 'Municipal')),
  state_code TEXT NOT NULL DEFAULT 'US',
  parent_id TEXT REFERENCES jurisdictions(id) ON DELETE SET NULL,
  coverage_status TEXT NOT NULL DEFAULT 'live' CHECK (coverage_status IN ('live', 'beta', 'planned')),
  clerk_url TEXT,
  budget_url TEXT,
  comment_deadline TEXT,
  rent_program TEXT,
  county_id TEXT,
  fips TEXT,
  center_lat REAL,
  center_lng REAL,
  bounds_json TEXT,
  aliases_json TEXT,
  crm_provider_json TEXT,
  licensing_json TEXT,
  rent_json TEXT,
  safety_net_json TEXT,
  budget_note TEXT,
  sources_json TEXT
);

CREATE TABLE IF NOT EXISTS zip_jurisdictions (
  zip TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  city_label TEXT NOT NULL,
  county_name TEXT NOT NULL,
  state_code TEXT NOT NULL,
  service_tags_json TEXT NOT NULL DEFAULT '[]'
);

CREATE TABLE IF NOT EXISTS entities (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  name TEXT NOT NULL,
  type TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS metrics_ledger (
  id TEXT PRIMARY KEY,
  entity_id TEXT NOT NULL REFERENCES entities(id) ON DELETE CASCADE,
  fiscal_year INTEGER NOT NULL,
  type TEXT NOT NULL,
  category TEXT NOT NULL,
  fund_type TEXT DEFAULT 'General Operating Fund',
  positions REAL DEFAULT 0,
  amount REAL NOT NULL,
  description TEXT,
  amount_usd REAL,
  unit TEXT,
  basis TEXT,
  fund_scope TEXT,
  fiscal_year_label TEXT,
  line_item TEXT,
  source_url TEXT,
  retrieved_at TEXT,
  source_id TEXT,
  notes TEXT,
  sums_with_group TEXT,
  source_page TEXT
);

CREATE TABLE IF NOT EXISTS policy_proposals (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  title TEXT NOT NULL,
  description TEXT NOT NULL,
  cost_impact REAL NOT NULL DEFAULT 0,
  type TEXT NOT NULL,
  category TEXT NOT NULL,
  status TEXT NOT NULL DEFAULT 'Pending',
  citizen_sentiment REAL NOT NULL DEFAULT 0.5,
  equity_score REAL NOT NULL DEFAULT 0.5,
  agent_analysis TEXT
);

CREATE TABLE IF NOT EXISTS civic_events (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  body_name TEXT,
  title TEXT NOT NULL,
  starts_at TEXT NOT NULL,
  location TEXT,
  agenda_url TEXT,
  comment_deadline TEXT,
  source TEXT,
  source_event_id TEXT,
  packet_url TEXT,
  raw_json TEXT
);

CREATE TABLE IF NOT EXISTS civic_filings (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  filing_type TEXT NOT NULL,
  title TEXT NOT NULL,
  agency TEXT,
  official_url TEXT NOT NULL,
  how_to_submit TEXT,
  fee_hint TEXT,
  contact TEXT,
  source TEXT,
  source_note TEXT
);

CREATE TABLE IF NOT EXISTS saved_jurisdictions (
  user_id TEXT NOT NULL,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  PRIMARY KEY (user_id, jurisdiction_id)
);

CREATE TABLE IF NOT EXISTS incident_notes (
  id TEXT PRIMARY KEY,
  user_id TEXT NOT NULL,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  category TEXT NOT NULL,
  title TEXT NOT NULL,
  description TEXT NOT NULL,
  street_hint TEXT,
  status TEXT NOT NULL DEFAULT 'personal_note',
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  crm_topic TEXT NOT NULL DEFAULT 'OTHER',
  sub_topic TEXT,
  severity INTEGER NOT NULL DEFAULT 2,
  lat REAL,
  lng REAL,
  exif_scrubbed INTEGER NOT NULL DEFAULT 1,
  evidence_json TEXT NOT NULL DEFAULT '[]'
);

CREATE TABLE IF NOT EXISTS coverage_requests (
  id TEXT PRIMARY KEY,
  zip TEXT NOT NULL,
  city_name TEXT NOT NULL,
  state_code TEXT NOT NULL,
  user_id TEXT,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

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

CREATE TABLE IF NOT EXISTS civic_sync_runs (
  id TEXT PRIMARY KEY,
  trigger_source TEXT NOT NULL DEFAULT 'cron',
  scope TEXT NOT NULL DEFAULT 'meetings',
  status TEXT NOT NULL DEFAULT 'running' CHECK (status IN ('running', 'completed', 'partial', 'failed')),
  started_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')),
  finished_at TEXT,
  feeds_attempted INTEGER NOT NULL DEFAULT 0,
  feeds_succeeded INTEGER NOT NULL DEFAULT 0,
  events_upserted INTEGER NOT NULL DEFAULT 0,
  agenda_items_upserted INTEGER NOT NULL DEFAULT 0,
  votes_upserted INTEGER NOT NULL DEFAULT 0,
  sco_rows_upserted INTEGER NOT NULL DEFAULT 0,
  summary_json TEXT NOT NULL DEFAULT '{}'
);

CREATE INDEX IF NOT EXISTS idx_jurisdictions_parent ON jurisdictions(parent_id);
CREATE INDEX IF NOT EXISTS idx_jurisdictions_state ON jurisdictions(state_code);
CREATE INDEX IF NOT EXISTS idx_entities_jur ON entities(jurisdiction_id);
CREATE INDEX IF NOT EXISTS idx_metrics_entity ON metrics_ledger(entity_id);
CREATE INDEX IF NOT EXISTS idx_proposals_jur ON policy_proposals(jurisdiction_id);
CREATE INDEX IF NOT EXISTS idx_events_jur ON civic_events(jurisdiction_id);
CREATE INDEX IF NOT EXISTS idx_civic_events_jur_starts ON civic_events(jurisdiction_id, starts_at DESC);
CREATE UNIQUE INDEX IF NOT EXISTS idx_civic_events_source_event ON civic_events(source, source_event_id);
CREATE INDEX IF NOT EXISTS idx_civic_agenda_items_event ON civic_agenda_items(event_id);
CREATE INDEX IF NOT EXISTS idx_official_votes_jur_date ON official_votes(jurisdiction_id, event_date DESC);
CREATE UNIQUE INDEX IF NOT EXISTS idx_official_votes_source_rc ON official_votes(source, roll_call_key);
CREATE INDEX IF NOT EXISTS idx_civic_measures_jur_date ON civic_measures(jurisdiction_id, election_date DESC);
CREATE INDEX IF NOT EXISTS idx_measure_results_measure ON measure_results(measure_id);
CREATE UNIQUE INDEX IF NOT EXISTS idx_measure_results_measure_area ON measure_results(measure_id, area_id);
CREATE INDEX IF NOT EXISTS idx_incidents_user ON incident_notes(user_id, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_coverage_req_state ON coverage_requests(state_code, zip);
CREATE INDEX IF NOT EXISTS idx_user_bookmarks_user ON user_bookmarks(user_id, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_user_chat_history_user ON user_chat_history(user_id, updated_at DESC);
CREATE INDEX IF NOT EXISTS idx_user_petitions_user ON user_petitions(user_id, updated_at DESC);
CREATE INDEX IF NOT EXISTS idx_civic_sync_runs_started ON civic_sync_runs(started_at DESC);
