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
  rent_program TEXT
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
  description TEXT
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
  equity_score REAL NOT NULL DEFAULT 0.5
);

CREATE TABLE IF NOT EXISTS civic_events (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  body_name TEXT,
  title TEXT NOT NULL,
  starts_at TEXT NOT NULL,
  location TEXT,
  agenda_url TEXT,
  comment_deadline TEXT
);

CREATE TABLE IF NOT EXISTS civic_filings (
  id TEXT PRIMARY KEY,
  jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
  filing_type TEXT NOT NULL,
  title TEXT NOT NULL,
  agency TEXT,
  official_url TEXT NOT NULL,
  how_to_submit TEXT,
  fee_hint TEXT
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
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE TABLE IF NOT EXISTS coverage_requests (
  id TEXT PRIMARY KEY,
  zip TEXT NOT NULL,
  city_name TEXT NOT NULL,
  state_code TEXT NOT NULL,
  user_id TEXT,
  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_jurisdictions_parent ON jurisdictions(parent_id);
CREATE INDEX IF NOT EXISTS idx_jurisdictions_state ON jurisdictions(state_code);
CREATE INDEX IF NOT EXISTS idx_entities_jur ON entities(jurisdiction_id);
CREATE INDEX IF NOT EXISTS idx_metrics_entity ON metrics_ledger(entity_id);
CREATE INDEX IF NOT EXISTS idx_proposals_jur ON policy_proposals(jurisdiction_id);
CREATE INDEX IF NOT EXISTS idx_events_jur ON civic_events(jurisdiction_id);
CREATE INDEX IF NOT EXISTS idx_incidents_user ON incident_notes(user_id, created_at DESC);
CREATE INDEX IF NOT EXISTS idx_coverage_req_state ON coverage_requests(state_code, zip);
