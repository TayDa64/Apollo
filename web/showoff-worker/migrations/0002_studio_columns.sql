-- One-time additive migration for Showoff Dual-Mode Studio & Audience AI Escalation
-- Inspect live columns via PRAGMA table_info(...) before applying to an existing D1 database.

ALTER TABLE live_rooms ADD COLUMN captions_enabled INTEGER NOT NULL DEFAULT 1;
ALTER TABLE live_rooms ADD COLUMN active_interaction TEXT NOT NULL DEFAULT 'none' CHECK (active_interaction IN ('none', 'poll', 'question', 'hint', 'drilldown'));
ALTER TABLE live_rooms ADD COLUMN pinned_question_id TEXT;
ALTER TABLE live_rooms ADD COLUMN poll_results_visible INTEGER NOT NULL DEFAULT 1;
ALTER TABLE live_rooms ADD COLUMN active_hint_json TEXT;
ALTER TABLE live_rooms ADD COLUMN active_drilldown_json TEXT;
ALTER TABLE live_rooms ADD COLUMN announcement TEXT;

ALTER TABLE room_polls ADD COLUMN results_visible INTEGER NOT NULL DEFAULT 1;

ALTER TABLE room_questions ADD COLUMN answer_text TEXT;
ALTER TABLE room_questions ADD COLUMN answered_at TEXT;
ALTER TABLE room_questions ADD COLUMN escalated_from_ai INTEGER NOT NULL DEFAULT 0;
ALTER TABLE room_questions ADD COLUMN dismissed_at TEXT;
