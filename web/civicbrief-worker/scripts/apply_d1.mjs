#!/usr/bin/env node
/**
 * Idempotent D1 Schema Migration & Chunked Remote Seed Runner for `likulabs-civicbrief-db`.
 *
 * Flags:
 *   --migrate     Run PRAGMA table_info column checks + ALTER TABLE for missing columns + declarative DDL
 *   --seed        Run topological chunked seeding for seed.sql, seed_events.sql, seed_votes.sql
 *   --dry-run     Plan migrations and chunk files without calling remote Wrangler D1
 *   --verify-local  Simulate Stage-2 -> Stage-3 migration & chunked seed in local :memory: SQLite
 */
import fs from "node:fs";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WORKER_DIR = path.resolve(__dirname, "..");
const WRANGLER_BIN = "c:\\dev\\apollo\\web\\worker\\node_modules\\wrangler\\bin\\wrangler.js";
const WRANGLER_CONFIG = path.join(WORKER_DIR, "wrangler.jsonc");
const DB_NAME = "likulabs-civicbrief-db";
const STAGE_DIR = path.join(WORKER_DIR, ".wrangler", "d1-chunks");

const MAX_STATEMENTS_PER_CHUNK = 200;
const MAX_BYTES_PER_CHUNK = 440 * 1024; // strictly < 450 KB

const LEGACY_JURISDICTION_ALIASES = [
  ["mv", "mountain-view"],
  ["sc_county", "ca-county-06085"],
  ["sf_county", "ca-county-06075"],
  ["alameda_county", "ca-county-06001"],
  ["sac_county", "ca-county-06067"],
];

const USER_JURISDICTION_TABLES = [
  "saved_jurisdictions",
  "incident_notes",
  "user_bookmarks",
  "user_chat_history",
  "user_petitions",
];

function buildLegacyAliasCaseSql(columnExpr) {
  const whenClauses = LEGACY_JURISDICTION_ALIASES
    .map(([legacy, canonical]) => `WHEN '${legacy}' THEN '${canonical}'`)
    .join(" ");
  return `CASE ${columnExpr} ${whenClauses} END`;
}

function buildLegacyAliasCleanupStatements() {
  const legacyIdsSql = LEGACY_JURISDICTION_ALIASES.map(([legacy]) => `'${legacy}'`).join(", ");
  const statements = [];

  for (const table of USER_JURISDICTION_TABLES) {
    const targetExpr = buildLegacyAliasCaseSql(`${table}.jurisdiction_id`);
    statements.push(
      `UPDATE OR IGNORE ${table} SET jurisdiction_id = ${buildLegacyAliasCaseSql("jurisdiction_id")} WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${targetExpr});`
    );
    statements.push(
      `DELETE FROM ${table} WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${targetExpr});`
    );
  }

  statements.push(
    `UPDATE OR IGNORE jurisdictions SET parent_id = ${buildLegacyAliasCaseSql("parent_id")} WHERE parent_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("jurisdictions.parent_id")});`
  );

  statements.push(
    `DELETE FROM metrics_ledger WHERE entity_id IN (SELECT e.id FROM entities e WHERE e.jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("e.jurisdiction_id")}));`
  );
  statements.push(
    `DELETE FROM entities WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("entities.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM zip_jurisdictions WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("zip_jurisdictions.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM policy_proposals WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("policy_proposals.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM civic_agenda_items WHERE event_id IN (SELECT ev.id FROM civic_events ev WHERE ev.jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("ev.jurisdiction_id")}));`
  );
  statements.push(
    `DELETE FROM civic_events WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("civic_events.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM official_votes WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("official_votes.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM civic_measure_sections WHERE measure_id IN (SELECT m.id FROM civic_measures m WHERE m.jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("m.jurisdiction_id")}));`
  );
  statements.push(
    `DELETE FROM measure_results WHERE (jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("measure_results.jurisdiction_id")})) OR measure_id IN (SELECT m.id FROM civic_measures m WHERE m.jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("m.jurisdiction_id")}));`
  );
  statements.push(
    `DELETE FROM civic_measures WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("civic_measures.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM civic_filings WHERE jurisdiction_id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("civic_filings.jurisdiction_id")});`
  );
  statements.push(
    `DELETE FROM jurisdictions WHERE id IN (${legacyIdsSql}) AND EXISTS (SELECT 1 FROM jurisdictions j WHERE j.id = ${buildLegacyAliasCaseSql("jurisdictions.id")});`
  );

  return statements;
}

const COLUMN_MIGRATIONS = {
  jurisdictions: [
    ["county_id", "TEXT"],
    ["fips", "TEXT"],
    ["center_lat", "REAL"],
    ["center_lng", "REAL"],
    ["bounds_json", "TEXT"],
    ["aliases_json", "TEXT"],
    ["crm_provider_json", "TEXT"],
    ["licensing_json", "TEXT"],
    ["rent_json", "TEXT"],
    ["safety_net_json", "TEXT"],
    ["budget_note", "TEXT"],
    ["sources_json", "TEXT"],
  ],
  metrics_ledger: [
    ["amount_usd", "REAL"],
    ["unit", "TEXT"],
    ["basis", "TEXT"],
    ["fund_scope", "TEXT"],
    ["fiscal_year_label", "TEXT"],
    ["line_item", "TEXT"],
    ["source_url", "TEXT"],
    ["retrieved_at", "TEXT"],
    ["source_id", "TEXT"],
    ["notes", "TEXT"],
    ["sums_with_group", "TEXT"],
    ["source_page", "TEXT"],
  ],
  policy_proposals: [
    ["agent_analysis", "TEXT"],
  ],
  civic_events: [
    ["source", "TEXT"],
    ["source_event_id", "TEXT"],
    ["packet_url", "TEXT"],
    ["raw_json", "TEXT"],
  ],
  civic_filings: [
    ["contact", "TEXT"],
    ["source", "TEXT"],
    ["source_note", "TEXT"],
  ],
  incident_notes: [
    ["crm_topic", "TEXT NOT NULL DEFAULT 'OTHER'"],
    ["sub_topic", "TEXT"],
    ["severity", "INTEGER NOT NULL DEFAULT 2"],
    ["lat", "REAL"],
    ["lng", "REAL"],
    ["exif_scrubbed", "INTEGER NOT NULL DEFAULT 1"],
    ["evidence_json", "TEXT NOT NULL DEFAULT '[]'"],
  ],
};

function runWrangler(args) {
  const out = execFileSync(process.execPath, [WRANGLER_BIN, ...args], {
    cwd: WORKER_DIR,
    shell: false,
    encoding: "utf8",
    maxBuffer: 32 * 1024 * 1024,
  });
  return out;
}

function splitSqlStatements(sqlText) {
  // Generated seed files have one statement per line (or multi-line strings escaped inside single quotes),
  // so parse SQL quotes properly to split on top-level semicolons.
  const statements = [];
  let current = [];
  let inSingle = false;
  let inLineComment = false;

  for (let i = 0; i < sqlText.length; i += 1) {
    const ch = sqlText[i];
    const next = sqlText[i + 1];

    if (inLineComment) {
      if (ch === "\n") inLineComment = false;
      continue;
    }

    if (!inSingle && ch === "-" && next === "-") {
      inLineComment = true;
      i += 1;
      continue;
    }

    if (ch === "'") {
      current.push(ch);
      if (inSingle && next === "'") {
        current.push(next);
        i += 1;
      } else {
        inSingle = !inSingle;
      }
      continue;
    }

    if (!inSingle && ch === ";") {
      const stmt = current.join("").trim();
      if (stmt) statements.push(`${stmt};`);
      current = [];
      continue;
    }

    current.push(ch);
  }

  const tail = current.join("").trim();
  if (tail) statements.push(tail.endsWith(";") ? tail : `${tail};`);
  return statements;
}

function chunkStatements(statements) {
  const chunks = [];
  let batch = [];
  let batchBytes = 0;

  for (const stmt of statements) {
    const stmtBytes = Buffer.byteLength(stmt, "utf8") + 1;
    if (
      batch.length > 0 &&
      (batch.length >= MAX_STATEMENTS_PER_CHUNK || batchBytes + stmtBytes > MAX_BYTES_PER_CHUNK)
    ) {
      chunks.push(batch.join("\n"));
      batch = [];
      batchBytes = 0;
    }
    batch.push(stmt);
    batchBytes += stmtBytes;
  }

  if (batch.length > 0) {
    chunks.push(batch.join("\n"));
  }
  return chunks;
}

function queryRemoteTableColumns(tableName) {
  const raw = runWrangler([
    "d1", "execute", DB_NAME,
    "--remote", "--yes", "--json",
    "--config", WRANGLER_CONFIG,
    "--command", `PRAGMA table_info(${tableName});`,
  ]);
  const parsed = JSON.parse(raw);
  const rows = parsed?.[0]?.results || [];
  return new Set(rows.map((r) => String(r.name)));
}

function executeRemoteSqlChunk(sqlContent, label, dryRun) {
  fs.mkdirSync(STAGE_DIR, { recursive: true });
  const chunkFile = path.join(STAGE_DIR, `${label}-${Date.now()}-${Math.random().toString(36).slice(2, 8)}.sql`);
  try {
    fs.writeFileSync(chunkFile, sqlContent, "utf8");
    if (!dryRun) {
      runWrangler([
        "d1", "execute", DB_NAME,
        "--remote", "--yes",
        "--config", WRANGLER_CONFIG,
        "--file", chunkFile,
      ]);
    }
  } finally {
    if (fs.existsSync(chunkFile)) {
      fs.unlinkSync(chunkFile);
    }
  }
}

async function verifyLocal() {
  const { DatabaseSync } = await import("node:sqlite");
  const db = new DatabaseSync(":memory:");
  // Start from legacy Stage 2 baseline schema (10 tables) to verify idempotent upgrade
  db.exec(`
    PRAGMA foreign_keys = ON;
    CREATE TABLE jurisdictions (
      id TEXT PRIMARY KEY, name TEXT NOT NULL, tier TEXT NOT NULL, state_code TEXT NOT NULL DEFAULT 'US',
      parent_id TEXT REFERENCES jurisdictions(id) ON DELETE SET NULL,
      coverage_status TEXT NOT NULL DEFAULT 'live', clerk_url TEXT, budget_url TEXT, comment_deadline TEXT, rent_program TEXT
    );
    CREATE TABLE zip_jurisdictions (
      zip TEXT PRIMARY KEY, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      city_label TEXT NOT NULL, county_name TEXT NOT NULL, state_code TEXT NOT NULL, service_tags_json TEXT NOT NULL DEFAULT '[]'
    );
    CREATE TABLE entities (
      id TEXT PRIMARY KEY, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      name TEXT NOT NULL, type TEXT NOT NULL
    );
    CREATE TABLE metrics_ledger (
      id TEXT PRIMARY KEY, entity_id TEXT NOT NULL REFERENCES entities(id) ON DELETE CASCADE,
      fiscal_year INTEGER NOT NULL, type TEXT NOT NULL, category TEXT NOT NULL, fund_type TEXT DEFAULT 'General Operating Fund',
      positions REAL DEFAULT 0, amount REAL NOT NULL, description TEXT
    );
    CREATE TABLE policy_proposals (
      id TEXT PRIMARY KEY, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      title TEXT NOT NULL, description TEXT NOT NULL, cost_impact REAL NOT NULL DEFAULT 0,
      type TEXT NOT NULL, category TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'Pending',
      citizen_sentiment REAL NOT NULL DEFAULT 0.5, equity_score REAL NOT NULL DEFAULT 0.5
    );
    CREATE TABLE civic_events (
      id TEXT PRIMARY KEY, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      body_name TEXT, title TEXT NOT NULL, starts_at TEXT NOT NULL, location TEXT, agenda_url TEXT, comment_deadline TEXT
    );
    CREATE TABLE civic_filings (
      id TEXT PRIMARY KEY, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      filing_type TEXT NOT NULL, title TEXT NOT NULL, agency TEXT, official_url TEXT NOT NULL, how_to_submit TEXT, fee_hint TEXT
    );
    CREATE TABLE saved_jurisdictions (
      user_id TEXT NOT NULL, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now')), PRIMARY KEY (user_id, jurisdiction_id)
    );
    CREATE TABLE incident_notes (
      id TEXT PRIMARY KEY, user_id TEXT NOT NULL, jurisdiction_id TEXT NOT NULL REFERENCES jurisdictions(id) ON DELETE CASCADE,
      category TEXT NOT NULL, title TEXT NOT NULL, description TEXT NOT NULL, street_hint TEXT,
      status TEXT NOT NULL DEFAULT 'personal_note', created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
    );
    CREATE TABLE coverage_requests (
      id TEXT PRIMARY KEY, zip TEXT NOT NULL, city_name TEXT NOT NULL, state_code TEXT NOT NULL,
      user_id TEXT, created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ', 'now'))
    );
  `);

  // Run idempotent PRAGMA table_info column check twice to prove idempotency
  for (let pass = 0; pass < 2; pass += 1) {
    for (const [table, cols] of Object.entries(COLUMN_MIGRATIONS)) {
      const existing = new Set(db.prepare(`PRAGMA table_info(${table})`).all().map((r) => String(r.name)));
      for (const [colName, colDef] of cols) {
        if (!existing.has(colName)) {
          db.exec(`ALTER TABLE ${table} ADD COLUMN ${colName} ${colDef};`);
        }
      }
    }
    db.exec(fs.readFileSync(path.join(WORKER_DIR, "migrations/0002_stage3_civicbrief.sql"), "utf8"));
  }

  // Seed legacy Stage-2 rows + user/child rows (including conflicting duplicates) to verify idempotent cleanup
  db.exec(`
    INSERT INTO jurisdictions (id, name, tier, state_code, coverage_status) VALUES
      ('mv', 'Mountain View (Legacy)', 'Municipal', 'CA', 'live'),
      ('sc_county', 'Santa Clara County (Legacy)', 'County', 'CA', 'live'),
      ('sf_county', 'San Francisco County (Legacy)', 'County', 'CA', 'live'),
      ('alameda_county', 'Alameda County (Legacy)', 'County', 'CA', 'live'),
      ('sac_county', 'Sacramento County (Legacy)', 'County', 'CA', 'live');
    INSERT INTO entities (id, jurisdiction_id, name, type) VALUES ('legacy_ent_mv', 'mv', 'Legacy Dept', 'department');
    INSERT INTO metrics_ledger (id, entity_id, fiscal_year, type, category, amount) VALUES ('legacy_met_mv', 'legacy_ent_mv', 2025, 'Expenditure', 'General', 100);
    INSERT INTO zip_jurisdictions (zip, jurisdiction_id, city_label, county_name, state_code) VALUES ('94049', 'mv', 'Mountain View', 'Santa Clara', 'CA');
    INSERT INTO policy_proposals (id, jurisdiction_id, title, description, type, category) VALUES ('legacy_prop_mv', 'mv', 'Legacy Prop', 'Desc', 'Expenditure', 'General');
    INSERT INTO civic_events (id, jurisdiction_id, title, starts_at) VALUES ('legacy_ev_mv', 'mv', 'Legacy Meeting', '2025-01-01T00:00:00Z');
    INSERT INTO civic_agenda_items (id, event_id, title) VALUES ('legacy_ag_mv', 'legacy_ev_mv', 'Legacy Item');
    INSERT INTO official_votes (id, jurisdiction_id, person_name) VALUES ('legacy_vote_sc', 'sc_county', 'Legacy Supervisor');
    INSERT INTO civic_measures (id, jurisdiction_id, title, source) VALUES ('legacy_meas_sf', 'sf_county', 'Legacy Measure', 'legacy');
    INSERT INTO civic_measure_sections (id, measure_id, section, heading, body, source_url) VALUES ('legacy_ms_sf', 'legacy_meas_sf', 'summary', 'Summary', 'Body', 'https://example.com');
    INSERT INTO measure_results (id, measure_id, jurisdiction_id, area_id, area_name, yes_votes, no_votes, status, source, source_url, fetched_at) VALUES ('legacy_mr_sf', 'legacy_meas_sf', 'sf_county', 'sf', 'SF', 1, 1, 'unofficial', 'legacy', 'https://example.com', '2025-01-01T00:00:00Z');
    INSERT INTO civic_filings (id, jurisdiction_id, filing_type, title, official_url) VALUES ('legacy_fil_al', 'alameda_county', 'clerk', 'Legacy Filing', 'https://example.com');
    INSERT INTO saved_jurisdictions (user_id, jurisdiction_id) VALUES ('u_legacy', 'mv'), ('u_dup', 'mv');
    INSERT INTO incident_notes (id, user_id, jurisdiction_id, category, title, description) VALUES ('inc_legacy', 'u_legacy', 'sc_county', 'Other', 'Legacy Note', 'Desc');
    INSERT INTO user_bookmarks (user_id, item_type, item_id, jurisdiction_id, title) VALUES ('u_legacy', 'measure', 'm1', 'sf_county', 'Bookmark');
    INSERT INTO user_chat_history (id, user_id, jurisdiction_id, workspace_title, messages_json) VALUES ('chat_legacy', 'u_legacy', 'alameda_county', 'Title', '[]');
    INSERT INTO user_petitions (id, user_id, jurisdiction_id, title, petition_type, draft_json) VALUES ('pet_legacy', 'u_legacy', 'sac_county', 'Petition', 'GENERAL', '{}');
  `);

  const cleanupChunks = chunkStatements(buildLegacyAliasCleanupStatements());
  // Run cleanup once before seeding (canonical rows don't exist yet -> must not fail FK or drop user rows)
  for (const chunk of cleanupChunks) {
    db.exec(chunk);
  }

  let totalChunks = 0;
  for (const fileName of ["seed.sql", "seed_events.sql", "seed_votes.sql"]) {
    const sqlText = fs.readFileSync(path.join(WORKER_DIR, fileName), "utf8");
    const stmts = splitSqlStatements(sqlText);
    const chunks = chunkStatements(stmts);
    for (const chunk of chunks) {
      if (Buffer.byteLength(chunk, "utf8") >= 450 * 1024) {
        throw new Error(`Chunk exceeded 450 KB in ${fileName}`);
      }
      db.exec(chunk);
      totalChunks += 1;
    }
    if (fileName === "seed.sql") {
      // Simulate duplicate canonical row for u_dup before cleanup remaps 'mv' -> 'mountain-view'
      db.exec(`INSERT OR IGNORE INTO saved_jurisdictions (user_id, jurisdiction_id) VALUES ('u_dup', 'mountain-view');`);
      // Run cleanup twice to verify idempotency
      for (let pass = 0; pass < 2; pass += 1) {
        for (const chunk of cleanupChunks) {
          db.exec(chunk);
        }
      }
    }
  }
  const summary = db.prepare("SELECT COUNT(1) AS j FROM jurisdictions").get();
  const legacyCount = db.prepare("SELECT COUNT(1) AS c FROM jurisdictions WHERE id IN ('mv','sc_county','sf_county','alameda_county','sac_county')").get();
  const remappedSaved = db.prepare("SELECT COUNT(1) AS c FROM saved_jurisdictions WHERE jurisdiction_id = 'mountain-view'").get();
  const remappedIncident = db.prepare("SELECT jurisdiction_id FROM incident_notes WHERE id = 'inc_legacy'").get();
  const remappedBookmark = db.prepare("SELECT jurisdiction_id FROM user_bookmarks WHERE item_id = 'm1'").get();
  const remappedChat = db.prepare("SELECT jurisdiction_id FROM user_chat_history WHERE id = 'chat_legacy'").get();
  const remappedPetition = db.prepare("SELECT jurisdiction_id FROM user_petitions WHERE id = 'pet_legacy'").get();
  if (
    legacyCount.c !== 0 ||
    remappedSaved.c !== 2 ||
    remappedIncident?.jurisdiction_id !== "ca-county-06085" ||
    remappedBookmark?.jurisdiction_id !== "ca-county-06075" ||
    remappedChat?.jurisdiction_id !== "ca-county-06001" ||
    remappedPetition?.jurisdiction_id !== "ca-county-06067"
  ) {
    throw new Error("Legacy alias cleanup verification failed in verifyLocal()");
  }
  console.log(JSON.stringify({ ok: true, mode: "verify-local", totalChunks, jurisdictions: summary.j }));
}

async function main() {
  const args = new Set(process.argv.slice(2));
  if (args.has("--verify-local")) {
    await verifyLocal();
    return;
  }

  const doMigrate = args.has("--migrate");
  const doSeed = args.has("--seed");
  const dryRun = args.has("--dry-run");

  if (!doMigrate && !doSeed) {
    console.error("Usage: node scripts/apply_d1.mjs [--migrate] [--seed] [--dry-run] [--verify-local]");
    process.exit(1);
  }

  if (doMigrate) {
    const alterStatements = [];
    for (const [table, cols] of Object.entries(COLUMN_MIGRATIONS)) {
      const existing = dryRun ? new Set() : queryRemoteTableColumns(table);
      for (const [colName, colDef] of cols) {
        if (!existing.has(colName)) {
          alterStatements.push(`ALTER TABLE ${table} ADD COLUMN ${colName} ${colDef};`);
        }
      }
    }
    if (alterStatements.length > 0) {
      for (const chunk of chunkStatements(alterStatements)) {
        executeRemoteSqlChunk(chunk, "alter", dryRun);
      }
    }

    const ddlSql = fs.readFileSync(path.join(WORKER_DIR, "migrations/0002_stage3_civicbrief.sql"), "utf8");
    const ddlChunks = chunkStatements(splitSqlStatements(ddlSql));
    for (let i = 0; i < ddlChunks.length; i += 1) {
      executeRemoteSqlChunk(ddlChunks[i], `ddl-${i}`, dryRun);
    }

    const cleanupChunks = chunkStatements(buildLegacyAliasCleanupStatements());
    for (let i = 0; i < cleanupChunks.length; i += 1) {
      executeRemoteSqlChunk(cleanupChunks[i], `cleanup-legacy-${i}`, dryRun);
    }
    console.log(JSON.stringify({ ok: true, step: "migrate", alterCount: alterStatements.length, ddlChunks: ddlChunks.length, cleanupChunks: cleanupChunks.length, dryRun }));
  }

  if (doSeed) {
    const cleanupChunks = chunkStatements(buildLegacyAliasCleanupStatements());
    if (!doMigrate) {
      for (let i = 0; i < cleanupChunks.length; i += 1) {
        executeRemoteSqlChunk(cleanupChunks[i], `pre-seed-cleanup-${i}`, dryRun);
      }
    }

    const seedStats = {};
    for (const fileName of ["seed.sql", "seed_events.sql", "seed_votes.sql"]) {
      const fullPath = path.join(WORKER_DIR, fileName);
      const stmts = splitSqlStatements(fs.readFileSync(fullPath, "utf8"));
      const chunks = chunkStatements(stmts);
      for (let i = 0; i < chunks.length; i += 1) {
        executeRemoteSqlChunk(chunks[i], `${fileName.replace(".sql", "")}-${i}`, dryRun);
      }
      if (fileName === "seed.sql") {
        for (let i = 0; i < cleanupChunks.length; i += 1) {
          executeRemoteSqlChunk(cleanupChunks[i], `post-seed-cleanup-${i}`, dryRun);
        }
      }
      seedStats[fileName] = { statements: stmts.length, chunks: chunks.length };
    }
    console.log(JSON.stringify({ ok: true, step: "seed", seedStats, cleanupChunks: cleanupChunks.length, dryRun }));
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
