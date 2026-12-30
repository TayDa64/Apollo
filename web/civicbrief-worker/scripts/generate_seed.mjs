#!/usr/bin/env node
import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { createRequire } from "node:module";
import { DatabaseSync } from "node:sqlite";
import { fileURLToPath, pathToFileURL } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WORKER_DIR = path.resolve(__dirname, "..");
const CIVICPULSE_DIR = process.env.CIVICPULSE_DIR || "C:\\dev\\CivicPulse";

const require = createRequire(import.meta.url);
const ts = require(path.join(WORKER_DIR, "node_modules", "typescript"));

// In-memory TS/JSON module loader for reading CivicPulse config & data modules directly
const moduleCache = new Map();

function resolveModuleFile(baseDir, specifier) {
  const candidate = path.resolve(baseDir, specifier);
  const attempts = [
    candidate,
    `${candidate}.ts`,
    `${candidate}.tsx`,
    `${candidate}.js`,
    `${candidate}.mjs`,
    `${candidate}.json`,
    path.join(candidate, "index.ts"),
    path.join(candidate, "index.js"),
  ];
  for (const p of attempts) {
    if (fs.existsSync(p) && fs.statSync(p).isFile()) {
      return p;
    }
  }
  throw new Error(`Cannot resolve '${specifier}' from '${baseDir}'`);
}

function loadTsModule(filePath) {
  const resolved = path.resolve(filePath);
  if (moduleCache.has(resolved)) {
    return moduleCache.get(resolved).exports;
  }

  if (resolved.endsWith(".json")) {
    const parsed = JSON.parse(fs.readFileSync(resolved, "utf8"));
    const mod = { exports: parsed };
    moduleCache.set(resolved, mod);
    return parsed;
  }

  const mod = { exports: {} };
  moduleCache.set(resolved, mod);

  const source = fs
    .readFileSync(resolved, "utf8")
    .replace(/\bimport\.meta\.url\b/g, JSON.stringify(pathToFileURL(resolved).href));
  const { outputText } = ts.transpileModule(source, {
    fileName: resolved,
    compilerOptions: {
      module: ts.ModuleKind.CommonJS,
      target: ts.ScriptTarget.ES2022,
      esModuleInterop: true,
      allowSyntheticDefaultImports: true,
    },
  });

  const localDir = path.dirname(resolved);
  const localRequire = (specifier) => {
    if (specifier.startsWith("node:") || specifier === "fs" || specifier === "path") {
      return require(specifier);
    }
    if (specifier.startsWith(".")) {
      const target = resolveModuleFile(localDir, specifier);
      if (target.endsWith(`${path.sep}server${path.sep}db.ts`)) {
        return { query: {} };
      }
      return loadTsModule(target);
    }
    return require(specifier);
  };

  const fn = vm.runInThisContext(
    `(function(exports, require, module, __filename, __dirname) {\n${outputText}\n})`,
    { filename: resolved }
  );
  fn(mod.exports, localRequire, mod, resolved, localDir);
  return mod.exports;
}

function sqlVal(v) {
  if (v === null || v === undefined) return "NULL";
  if (typeof v === "number") {
    return Number.isFinite(v) ? String(v) : "NULL";
  }
  if (typeof v === "boolean") return v ? "1" : "0";
  const str = String(v).replace(/\r\n/g, "\n");
  return `'${str.replace(/'/g, "''")}'`;
}

function insertStmt(table, columns, values, mode = "INSERT OR REPLACE") {
  const cols = columns.join(", ");
  const vals = values.map(sqlVal).join(", ");
  return `${mode} INTO ${table} (${cols}) VALUES (${vals});`;
}

// Load CivicPulse data modules
const { COUNTY_REGISTRY } = loadTsModule(path.join(CIVICPULSE_DIR, "src/config/counties/index.ts"));
const {
  JURISDICTION_REGISTRY,
  resolveJurisdictionByZip,
} = loadTsModule(path.join(CIVICPULSE_DIR, "src/config/jurisdictions/index.ts"));
const { ZIP_CITY_NOTES } = loadTsModule(path.join(CIVICPULSE_DIR, "src/config/zipCity.ts"));
const {
  CITY_RECORD_LINKS,
  canonicalResidentId,
} = loadTsModule(path.join(CIVICPULSE_DIR, "src/services/jurisdictionIds.ts"));
const {
  CITY_BUDGET_POINTERS,
  STATE_BUDGET_POINTER,
} = loadTsModule(path.join(CIVICPULSE_DIR, "src/services/budgetPointers.ts"));
const {
  CANONICAL_BUDGET_ROWS,
  basisLabel,
  cityBudgetScreenNote,
  fiscalYearLabel,
  fundScopeLabel,
} = loadTsModule(path.join(CIVICPULSE_DIR, "src/data/canonicalBudget.ts"));
const stateCash = loadTsModule(path.join(CIVICPULSE_DIR, "src/services/stateCashStatement.ts"));
const { ALL_OFFICIAL_FILINGS } = loadTsModule(path.join(CIVICPULSE_DIR, "server/ingest/filingSources.ts"));
const caGeo = JSON.parse(fs.readFileSync(path.join(CIVICPULSE_DIR, "src/data/generated/ca-geo.v1.json"), "utf8"));

// Canonical ID normalizer ensuring single-row-per-jurisdiction foreign key consistency
const LEGACY_COUNTY_MAP = new Map([
  ["sc_county", "ca-county-06085"],
  ["santa-clara-county", "ca-county-06085"],
  ["sf_county", "ca-county-06075"],
  ["san-francisco-county", "ca-county-06075"],
  ["alameda_county", "ca-county-06001"],
  ["sac_county", "ca-county-06067"],
  ["ca-county-06037", "la_county"],
  ["los-angeles-county", "la_county"],
]);

function normalizeJurId(rawId) {
  if (!rawId) return "";
  const trimmed = String(rawId).trim();
  const lower = trimmed.toLowerCase();
  if (lower === "us" || lower === "us_nation" || lower === "united-states") return "us_nation";
  if (lower === "ca_state" || lower === "ca-state" || lower === "california" || lower === "ca") return "ca_state";
  if (lower === "ba_region" || lower === "bay-area") return "ba_region";
  if (LEGACY_COUNTY_MAP.has(lower)) return LEGACY_COUNTY_MAP.get(lower);
  if (COUNTY_REGISTRY[lower]) return lower;
  const cityCanon = canonicalResidentId(lower);
  if (JURISDICTION_REGISTRY[cityCanon]) return cityCanon;
  return lower;
}

// Compute bounds & center from county ring JSON
function countyGeometryMeta(countyId) {
  const ringPath = path.join(CIVICPULSE_DIR, "src/data/generated/rings", `${countyId}.json`);
  if (!fs.existsSync(ringPath)) {
    return { centerLat: null, centerLng: null, boundsJson: null };
  }
  const data = JSON.parse(fs.readFileSync(ringPath, "utf8"));
  let minLat = Infinity;
  let maxLat = -Infinity;
  let minLng = Infinity;
  let maxLng = -Infinity;
  for (const poly of data.polygons || []) {
    for (const pt of poly.exterior || []) {
      if (pt.lat < minLat) minLat = pt.lat;
      if (pt.lat > maxLat) maxLat = pt.lat;
      if (pt.lng < minLng) minLng = pt.lng;
      if (pt.lng > maxLng) maxLng = pt.lng;
    }
  }
  if (!Number.isFinite(minLat)) {
    return { centerLat: null, centerLng: null, boundsJson: null };
  }
  const round6 = (n) => Math.round(n * 1_000_000) / 1_000_000;
  return {
    centerLat: round6((minLat + maxLat) / 2),
    centerLng: round6((minLng + maxLng) / 2),
    boundsJson: JSON.stringify({
      minLat: round6(minLat),
      maxLat: round6(maxLat),
      minLng: round6(minLng),
      maxLng: round6(maxLng),
    }),
  };
}

// Metadata preserved for flagship Stage 2 counties
const COUNTY_OVERRIDES = {
  "ca-county-06085": {
    clerkUrl: "https://clerk.santaclaracounty.gov/",
    budgetUrl: "https://countyexecutive.santaclaracounty.gov/budget",
    commentDeadline: "17:00 PT day prior",
    rentProgram: "SCC Homelessness Prevention & EAN 56-ZIP",
    aliases: ["sc_county", "santa-clara-county"],
  },
  "ca-county-06075": {
    clerkUrl: "https://sfbos.org/",
    budgetUrl: "https://www.sf.gov/departments/mayors-office-public-policy-and-finance",
    commentDeadline: "17:00 PT",
    rentProgram: "SF Rent Ordinance & HSA Benefits",
    aliases: ["sf_county", "san-francisco-county"],
  },
  "ca-county-06001": {
    clerkUrl: "https://bos.acgov.org/",
    budgetUrl: "https://budget.acgov.org/",
    commentDeadline: null,
    rentProgram: "Countywide Housing & Oakland/Berkeley RAP",
    aliases: ["alameda_county"],
  },
  "ca-county-06067": {
    clerkUrl: "https://agendanet.saccounty.gov/",
    budgetUrl: "https://finance.saccounty.gov/",
    commentDeadline: null,
    rentProgram: "AB 1482 & Sacramento Tenant Protection",
    aliases: ["sac_county"],
  },
};

const CITY_CLERK_DEADLINES = {
  "mountain-view": "16:30 PT",
  sunnyvale: "17:00 PT",
  "los-altos": "16:00 PT",
  "palo-alto": "13:00 PT",
  "san-jose": "17:00 PT",
};

const CITY_ALIASES = {
  "mountain-view": ["mv", "mountainview"],
  "palo-alto": ["pa", "paloalto"],
  "san-jose": ["sanjose", "sj"],
  "santa-clara": ["santaclara"],
  "los-altos": ["losaltos"],
  "morgan-hill": ["morganhill"],
  "los-gatos": ["losgatos"],
  "los-altos-hills": ["losaltoshills"],
  "monte-sereno": ["montesereno"],
  "daly-city": ["dalycity"],
  "san-mateo": ["sanmateo"],
  "redwood-city": ["redwoodcity"],
  "south-san-francisco": ["southsanfrancisco"],
  "san-bruno": ["sanbruno"],
  "east-palo-alto": ["eastpaloalto"],
  "foster-city": ["fostercity"],
  "half-moon-bay": ["halfmoonbay"],
  "menlo-park": ["menlopark"],
  "portola-valley": ["portolavalley"],
  "san-carlos": ["sancarlos"],
  "san-francisco": ["sanfrancisco"],
};

const pointerByCity = new Map(CITY_BUDGET_POINTERS.map((p) => [p.jurisdictionId, p]));

const seedLines = [
  "-- Generated by scripts/generate_seed.mjs (Stage 3: 176 CA cities, 35 live counties, PR #192 Legistar sync)",
  "-- Strict topological parent-before-child order; no PRAGMA foreign_keys = OFF.",
];

const jurCols = [
  "id", "name", "tier", "state_code", "parent_id", "coverage_status",
  "clerk_url", "budget_url", "comment_deadline", "rent_program",
  "county_id", "fips", "center_lat", "center_lng", "bounds_json",
  "aliases_json", "crm_provider_json", "licensing_json", "rent_json",
  "safety_net_json", "budget_note", "sources_json",
];

// 1. National, State, Regional anchors
seedLines.push(insertStmt("jurisdictions", jurCols, [
  "us_nation", "United States", "National", "US", null, "live",
  "https://www.usa.gov/", "https://www.usaspending.gov/", null, "Federal HUD & SNAP baselines",
  null, null, 39.8283, -98.5795,
  JSON.stringify({ minLat: 24.3963, maxLat: 49.3844, minLng: -125.0, maxLng: -66.9346 }),
  JSON.stringify(["us"]), null, null, null, null, null, null,
]));

seedLines.push(insertStmt("jurisdictions", jurCols, [
  "ca_state", "California", "State", "CA", "us_nation", "live",
  "https://www.sos.ca.gov/", STATE_BUDGET_POINTER.official_url, null, "AB 1482 Tenant Protection Act",
  null, "06", 37.2719, -119.27,
  JSON.stringify({ minLat: 32.53, maxLat: 42.01, minLng: -124.48, maxLng: -114.13 }),
  JSON.stringify(["california", "ca", "ca-state"]), null, null, null, null,
  STATE_BUDGET_POINTER.note,
  JSON.stringify([{ url: STATE_BUDGET_POINTER.official_url }, { url: "https://ebudget.ca.gov/" }]),
]));

seedLines.push(insertStmt("jurisdictions", jurCols, [
  "ba_region", "Bay Area Region", "Regional", "CA", "ca_state", "live",
  "https://mtc.ca.gov/", "https://mtc.ca.gov/funding", null, "Regional transit & housing coordination",
  null, null, 37.8272, -122.2913,
  JSON.stringify({ minLat: 36.89, maxLat: 38.86, minLng: -123.53, maxLng: -121.2 }),
  JSON.stringify([]), null, null, null, null, null, null,
]));

// 2. 35 wired California counties (coverage_status = 'live') + la_county (coverage_status = 'beta')
const counties = Object.values(COUNTY_REGISTRY).sort((a, b) => a.id.localeCompare(b.id));
for (const county of counties) {
  const geo = countyGeometryMeta(county.id);
  const ov = COUNTY_OVERRIDES[county.id] || {};
  const slugAlias = county.name.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-|-$/g, "");
  const aliases = [...new Set([...(county.legacyIds || []), ...(ov.aliases || []), slugAlias])].filter(
    (a) => a && a !== county.id
  );
  const clerkUrl =
    ov.clerkUrl ||
    county.boardOfSupervisors?.districtsSourceUrl ||
    county.sources?.[0]?.url ||
    null;
  const budgetUrl = ov.budgetUrl || county.sources?.[0]?.url || null;

  seedLines.push(insertStmt("jurisdictions", jurCols, [
    county.id,
    county.name,
    "County",
    "CA",
    county.parentId || "ba_region",
    "live",
    clerkUrl,
    budgetUrl,
    ov.commentDeadline || null,
    ov.rentProgram || "AB 1482 & County Social Services",
    county.id,
    county.fips,
    geo.centerLat,
    geo.centerLng,
    geo.boundsJson,
    JSON.stringify(aliases),
    null,
    null,
    null,
    JSON.stringify(county.sharedServices || []),
    null,
    JSON.stringify(county.sources || []),
  ]));
}

seedLines.push(insertStmt("jurisdictions", jurCols, [
  "la_county", "Los Angeles County, CA", "County", "CA", "ca_state", "beta",
  "https://bos.lacounty.gov/", "https://ceo.lacounty.gov/budget/", null, "LA County RSO & DPSS Benefits",
  "ca-county-06037", "06037", 34.0522, -118.2437,
  JSON.stringify({ minLat: 32.8, maxLat: 34.82, minLng: -118.95, maxLng: -117.65 }),
  JSON.stringify(["ca-county-06037", "los-angeles-county"]),
  null, null, null, null, null, null,
]));

// 3. All 176 California cities
const cities = Object.values(JURISDICTION_REGISTRY).sort((a, b) => a.id.localeCompare(b.id));
for (const city of cities) {
  const recLink = CITY_RECORD_LINKS[city.id];
  const pointer = pointerByCity.get(city.id);
  const centerLat = city.center?.[0] ?? (city.bounds ? (city.bounds.minLat + city.bounds.maxLat) / 2 : null);
  const centerLng = city.center?.[1] ?? (city.bounds ? (city.bounds.minLng + city.bounds.maxLng) / 2 : null);
  const clerkUrl = recLink?.calendarUrl || city.licensing?.taxScheduleUrl || null;
  const budgetUrl = pointer?.official_url || city.licensing?.taxScheduleUrl || null;
  const rentProgram = city.rentStabilizationOrdinance?.hasRentControl
    ? city.rentStabilizationOrdinance.programName
    : "AB 1482 California Tenant Protection";
  const compactAlias = city.id.replace(/-/g, "");
  const aliases = [...new Set([...(CITY_ALIASES[city.id] || []), ...(compactAlias !== city.id ? [compactAlias] : [])])];

  seedLines.push(insertStmt("jurisdictions", jurCols, [
    city.id,
    city.name,
    "Municipal",
    "CA",
    city.countyId,
    "live",
    clerkUrl,
    budgetUrl,
    CITY_CLERK_DEADLINES[city.id] || null,
    rentProgram,
    city.countyId,
    null,
    centerLat !== null ? Math.round(centerLat * 1_000_000) / 1_000_000 : null,
    centerLng !== null ? Math.round(centerLng * 1_000_000) / 1_000_000 : null,
    city.bounds ? JSON.stringify(city.bounds) : null,
    JSON.stringify(aliases),
    city.crmProvider ? JSON.stringify(city.crmProvider) : null,
    city.licensing ? JSON.stringify(city.licensing) : null,
    city.rentStabilizationOrdinance ? JSON.stringify(city.rentStabilizationOrdinance) : null,
    JSON.stringify(city.safetyNetPartners || []),
    pointer?.note || cityBudgetScreenNote(city.id) || null,
    null,
  ]));
}

// 4. Open source SQLite DB (post-PR #192 merge)
const seedDb = new DatabaseSync(path.join(CIVICPULSE_DIR, "data/civicbrief.seed.sqlite"), { readOnly: true });

// 4a. Entities & metrics_ledger
const seenEntities = new Set();
const entityCols = ["id", "jurisdiction_id", "name", "type"];
const metricCols = [
  "id", "entity_id", "fiscal_year", "type", "category", "fund_type", "positions",
  "amount", "description", "amount_usd", "unit", "basis", "fund_scope",
  "fiscal_year_label", "line_item", "source_url", "retrieved_at", "source_id",
  "notes", "sums_with_group", "source_page",
];

// Canonical city budget rows (replaces retired MV/SV unverified placeholders)
for (const row of CANONICAL_BUDGET_ROWS) {
  const jid = normalizeJurId(row.jurisdiction_id);
  const entityId = `budget_${row.id}`;
  if (!seenEntities.has(entityId)) {
    seenEntities.add(entityId);
    seedLines.push(insertStmt("entities", entityCols, [
      entityId,
      jid,
      row.line_item,
      row.record_type === "Revenue" ? "Revenue Source" : "Department",
    ]));
  }
  const desc = `${basisLabel(row.basis)} · ${fundScopeLabel(row.fund_scope)} · ${row.fiscal_year_label}. ${row.line_item}.${row.source_page ? ` Source page: ${row.source_page}.` : ""}`;
  seedLines.push(insertStmt("metrics_ledger", metricCols, [
    row.id,
    entityId,
    row.fiscal_year,
    row.record_type,
    row.category,
    fundScopeLabel(row.fund_scope),
    row.positions ?? 0,
    row.amount_usd / 1_000_000,
    desc,
    row.amount_usd,
    row.unit,
    row.basis,
    row.fund_scope,
    row.fiscal_year_label,
    row.line_item,
    row.source_url,
    row.retrieved_at,
    row.source_id,
    row.notes,
    row.sums_with_group,
    row.source_page,
  ]));
}

// Non-city (County / Federal) entities & metrics from civicbrief.seed.sqlite
const seedEntities = seedDb.prepare("SELECT id, jurisdiction_id, name, type FROM entities ORDER BY id").all();
for (const ent of seedEntities) {
  const jid = normalizeJurId(ent.jurisdiction_id);
  if (jid === "mountain-view" || jid === "sunnyvale") continue;
  if (!seenEntities.has(ent.id)) {
    seenEntities.add(ent.id);
    seedLines.push(insertStmt("entities", entityCols, [ent.id, jid, ent.name, ent.type]));
  }
}

// Ensure ent_la_county exists for beta LA County compatibility
if (!seenEntities.has("ent_la_county")) {
  seenEntities.add("ent_la_county");
  seedLines.push(insertStmt("entities", entityCols, ["ent_la_county", "la_county", "County of Los Angeles", "County Government"]));
}

const seedMetrics = seedDb.prepare(
  `SELECT ml.*, e.jurisdiction_id
   FROM metrics_ledger ml
   JOIN entities e ON e.id = ml.entity_id
   ORDER BY ml.id`
).all();
for (const row of seedMetrics) {
  if (row.id.startsWith("ml_mv_") || row.id.startsWith("ml_sv_") || row.id.startsWith("cb_")) continue;
  const prefix = row.id.startsWith("ml_scc_") ? "sc_county" : row.id.startsWith("ml_us_") ? "us_nation" : "legacy";
  const fundScope = row.fund_type === "Enterprise Funds"
    ? "enterprise"
    : row.fund_type === "General Operating Fund"
      ? "general_fund"
      : "all_funds";
  const sourceUrl = prefix === "sc_county"
    ? "https://data.sccgov.org/stories/s/Fiscal-Year-2025-26-Recommended-Budget/qaba-qf4c/"
    : "";
  seedLines.push(insertStmt("metrics_ledger", metricCols, [
    row.id,
    row.entity_id,
    row.fiscal_year,
    row.type,
    row.category,
    row.fund_type,
    row.positions ?? 0,
    row.amount,
    row.description,
    Math.round(row.amount * 1_000_000),
    "usd",
    "unverified",
    fundScope,
    fiscalYearLabel(row.fiscal_year),
    row.category,
    sourceUrl,
    "",
    "legacy-seed",
    "Pre-existing seed figure. Not confirmed against an official document in this change. Not an adopted budget.",
    `${prefix}-${row.fiscal_year}-${row.type}`,
    null,
  ]));
}

// 5. Unambiguous 5-digit California ZIPs (excluding split/ambiguous ZCTAs like 94303, 95030, etc.)
const zipCols = ["zip", "jurisdiction_id", "city_label", "county_name", "state_code", "service_tags_json"];
const seenZips = new Set();

function serviceTagsForCity(city) {
  const tags = new Set();
  if (city.rentStabilizationOrdinance?.hasRentControl) {
    if (city.id === "mountain-view") tags.add("csfra");
    else if (city.id === "san-jose") tags.add("sj_aro");
    else if (city.id === "san-francisco") tags.add("sf_rso");
    else tags.add("rent_control");
  } else {
    tags.add("ab1482");
  }
  const partnerNames = (city.safetyNetPartners || []).map((p) => p.name.toLowerCase()).join(" ");
  if (partnerNames.includes("community services agency") || city.id === "mountain-view" || city.id === "los-altos") tags.add("csa");
  if (partnerNames.includes("sunnyvale community services") || city.id === "sunnyvale") tags.add("scs");
  if (partnerNames.includes("sacred heart")) tags.add("sacred_heart");
  if (partnerNames.includes("west valley")) tags.add("wvcs");
  if (city.countyId === "ca-county-06085") tags.add("scc_ean");
  if (city.id === "san-francisco") tags.add("sf_hsa");
  return [...tags];
}

// Preserve 94022 / 94024 CSA-tagged ZIPs explicitly required by SPEC §3.2 & CIVIC-API-03
const EXPLICIT_ZIPS = [
  { zip: "94022", jurisdictionId: "los-altos", cityLabel: "Los Altos / Los Altos Hills", countyName: "Santa Clara County", tags: ["csa", "ab1482", "scc_ean"] },
  { zip: "94024", jurisdictionId: "los-altos", cityLabel: "Los Altos", countyName: "Santa Clara County", tags: ["csa", "ab1482", "scc_ean"] },
];

for (const ez of EXPLICIT_ZIPS) {
  seenZips.add(ez.zip);
  seedLines.push(insertStmt("zip_jurisdictions", zipCols, [
    ez.zip, ez.jurisdictionId, ez.cityLabel, ez.countyName, "CA", JSON.stringify(ez.tags),
  ]));
}

for (let n = 90000; n <= 96699; n += 1) {
  const zip = String(n).padStart(5, "0");
  if (seenZips.has(zip)) continue;
  const note = ZIP_CITY_NOTES[zip];
  if (note && note.jurisdictionId === null) {
    // Explicitly unresolved / split ZCTA (e.g. 94303, 95030, 95032, etc.)
    continue;
  }
  const city = resolveJurisdictionByZip(zip);
  if (!city) continue;
  const countyObj = COUNTY_REGISTRY[city.countyId];
  const countyName = countyObj ? countyObj.name : `${city.county} County`;
  const shortName = city.name.replace(/^(City|Town|City and County)\s+of\s+/i, "");
  seenZips.add(zip);
  seedLines.push(insertStmt("zip_jurisdictions", zipCols, [
    zip, city.id, shortName, countyName, "CA", JSON.stringify(serviceTagsForCity(city)),
  ]));
}

// Also preserve single-place ZCTAs from ca-geo.v1.json if unambiguous (overlapShare >= 0.999) and not blocked
for (const [zip, entry] of Object.entries(caGeo.zips || {})) {
  if (seenZips.has(zip) || ZIP_CITY_NOTES[zip]) continue;
  const places = entry.places || [];
  if (places.length !== 1) continue;
  const p = places[0];
  if (!p.jurisdictionId || p.overlapShare < 0.999) continue;
  const city = JURISDICTION_REGISTRY[p.jurisdictionId];
  if (!city) continue;
  const countyObj = COUNTY_REGISTRY[city.countyId];
  const countyName = countyObj ? countyObj.name : `${city.county} County`;
  const shortName = city.name.replace(/^(City|Town|City and County)\s+of\s+/i, "");
  seenZips.add(zip);
  seedLines.push(insertStmt("zip_jurisdictions", zipCols, [
    zip, city.id, shortName, countyName, "CA", JSON.stringify(serviceTagsForCity(city)),
  ]));
}

// 6. Policy proposals
const propCols = [
  "id", "jurisdiction_id", "title", "description", "cost_impact", "type",
  "category", "status", "citizen_sentiment", "equity_score", "agent_analysis",
];
const proposals = seedDb.prepare("SELECT * FROM policy_proposals ORDER BY id").all();
for (const p of proposals) {
  seedLines.push(insertStmt("policy_proposals", propCols, [
    p.id, normalizeJurId(p.jurisdiction_id), p.title, p.description, p.cost_impact,
    p.type, p.category, p.status, p.citizen_sentiment, p.equity_score, p.agent_analysis,
  ]));
}
seedLines.push(insertStmt("policy_proposals", propCols, [
  "prop_la_safe_routes", "los-altos",
  "Los Altos Complete Streets & School Corridor Safety",
  "Protected crosswalks and cycling corridors connecting residential neighborhoods and downtown Los Altos.",
  4.2, "Expenditure", "Transit & Safety", "Pending", 0.82, 0.77,
  "Awaiting Multi-Agent Board evaluation.",
]));

// 7. Civic filings
const filingCols = [
  "id", "jurisdiction_id", "filing_type", "title", "agency", "official_url",
  "how_to_submit", "fee_hint", "contact", "source", "source_note",
];
const filingIds = new Set();
for (const f of ALL_OFFICIAL_FILINGS) {
  const jid = normalizeJurId(f.jurisdiction_id);
  filingIds.add(f.id);
  seedLines.push(insertStmt("civic_filings", filingCols, [
    f.id, jid, f.filing_type, f.title, f.agency, f.official_url,
    f.how_to_submit, f.fee_hint, f.contact, f.source, f.source_note || null,
  ]));
}

// Preserved Stage 2 filings
const extraFilings = [
  ["fil_mv_rent", "mountain-view", "tenant_petition", "Mountain View CSFRA Rent Stabilization Help Desk", "City of Mountain View Housing Dept", "https://www.mountainview.gov/our-city/departments/housing/rent-stabilization", "Submit official tenant/landlord petition or schedule clinic appointment via City Housing portal.", "Free public clinic", "City Housing Dept via mountainview.gov", "city_housing", "Mountain View Rental Housing Committee"],
  ["fil_sv_budget", "sunnyvale", "budget_portal", "Sunnyvale Adopted Budget & Capital Projects", "City of Sunnyvale Finance", "https://www.sunnyvale.ca.gov/your-government/governance/city-budget", "Review official FY 2025-26 operating and 20-year capital plan PDFs.", "Public access", "City of Sunnyvale Finance", "city_finance", "Official budget documents"],
  ["fil_la_csa", "los-altos", "emergency_aid", "CSA Emergency & Rent Assistance Intake", "Community Services Agency (MV / Los Altos / LAH)", "https://www.csacares.org/", "Contact CSA intake directly with ID and household lease/income verification.", "No application fee", "(650) 968-0836", "safety_net", "Community Services Agency"],
  ["fil_sj_aro", "san-jose", "tenant_petition", "San José Apartment Rent Ordinance (ARO) Portal", "City of San José Housing Dept", "https://www.sanjoseca.gov/your-government/departments-offices/housing/tenants", "Verify ARO unit coverage and file official petitions directly with City Housing.", "See official City schedule", "City of San José Housing Dept", "city_housing", "San José ARO Portal"],
];
for (const ef of extraFilings) {
  filingIds.add(ef[0]);
  seedLines.push(insertStmt("civic_filings", filingCols, ef));
}

// Add business license & public records pointers from CITY_RECORD_LINKS for remaining cities
const citiesWithExplicitFilings = new Set(ALL_OFFICIAL_FILINGS.map((f) => normalizeJurId(f.jurisdiction_id)));
for (const city of cities) {
  if (citiesWithExplicitFilings.has(city.id)) continue;
  const link = CITY_RECORD_LINKS[city.id];
  if (!link) continue;
  seedLines.push(insertStmt("civic_filings", filingCols, [
    `filing_${city.id}_business_license`,
    city.id,
    "business_license",
    `${link.label} Business License & Tax`,
    `${link.label} Finance`,
    link.businessUrl,
    `Follow business registration instructions on ${link.label}'s official licensing page.`,
    "See official city business license schedule.",
    null,
    "city_record_link",
    `${link.label} official business licensing page`,
  ]));
  seedLines.push(insertStmt("civic_filings", filingCols, [
    `filing_${city.id}_public_records`,
    city.id,
    "public_records",
    `${link.label} Public Meetings & Clerk Records`,
    `${link.label} City Clerk`,
    link.calendarUrl,
    `Review official agendas and records instructions via ${link.label}'s City Clerk portal.`,
    "See official PRA fee rules if applicable.",
    null,
    "city_record_link",
    `${link.label} official meeting & clerk portal`,
  ]));
}

// 8. Measures, sections, results
const measureCols = [
  "id", "jurisdiction_id", "election_date", "measure_code", "title", "summary",
  "status", "official_text_url", "fiscal_impact_url", "pamphlet_url", "source",
  "source_note", "created_at",
];
const measures = seedDb.prepare("SELECT * FROM civic_measures ORDER BY id").all();
for (const m of measures) {
  seedLines.push(insertStmt("civic_measures", measureCols, [
    m.id, normalizeJurId(m.jurisdiction_id), m.election_date, m.measure_code, m.title,
    m.summary, m.status, m.official_text_url, m.fiscal_impact_url, m.pamphlet_url,
    m.source, m.source_note, m.created_at,
  ]));
}

const secCols = ["id", "measure_id", "section", "heading", "body", "attribution", "source_url", "fetched_at"];
const sections = seedDb.prepare("SELECT * FROM civic_measure_sections ORDER BY id").all();
for (const s of sections) {
  seedLines.push(insertStmt("civic_measure_sections", secCols, [
    s.id, s.measure_id, s.section, s.heading, s.body, s.attribution, s.source_url, s.fetched_at,
  ]));
}

const resCols = [
  "id", "measure_id", "jurisdiction_id", "area_id", "area_name", "yes_votes", "no_votes",
  "yes_percent", "no_percent", "reporting", "reporting_time", "as_of", "status",
  "source", "source_url", "certified_source_url", "fetched_at",
];
const results = seedDb.prepare("SELECT * FROM measure_results ORDER BY id").all();
for (const r of results) {
  seedLines.push(insertStmt("measure_results", resCols, [
    r.id, r.measure_id, normalizeJurId(r.jurisdiction_id), r.area_id, r.area_name,
    r.yes_votes, r.no_votes, r.yes_percent, r.no_percent, r.reporting, r.reporting_time,
    r.as_of, r.status, r.source, r.source_url, r.certified_source_url, r.fetched_at,
  ]));
}

// 9. State Cash Snapshot (CA SCO)
seedLines.push(insertStmt("state_cash_snapshots", [
  "id", "state_code", "period_label", "statement_date", "statement_url", "controller_name",
  "receipts_actual_thousands", "receipts_estimate_thousands",
  "disbursements_actual_thousands", "disbursements_estimate_thousands",
  "beginning_cash_label", "ending_cash_label", "unused_borrowable_label", "lines_json",
], [
  "ca_sco_2026_09",
  "CA",
  stateCash.CASH_STATEMENT_PERIOD,
  stateCash.CASH_STATEMENT_DATE,
  stateCash.CASH_STATEMENT_URL,
  "Malia M. Cohen, California State Controller",
  stateCash.CASH_RECEIPTS_ACTUAL_THOUSANDS,
  stateCash.CASH_RECEIPTS_ESTIMATE_THOUSANDS,
  stateCash.CASH_DISBURSEMENTS_ACTUAL_THOUSANDS,
  stateCash.CASH_DISBURSEMENTS_ESTIMATE_THOUSANDS,
  stateCash.CASH_LETTER.beginning,
  stateCash.CASH_LETTER.ending,
  stateCash.CASH_LETTER.unusedBorrowable,
  JSON.stringify({
    letter: stateCash.CASH_LETTER,
    beginningThousands: stateCash.CASH_BEGINNING_THOUSANDS,
    endingThousands: stateCash.CASH_ENDING_THOUSANDS,
    unusedBorrowableThousands: stateCash.CASH_UNUSED_BORROWABLE_THOUSANDS,
    disbursementLines: stateCash.CASH_DISBURSEMENT_LINES,
  }),
]));

fs.writeFileSync(path.join(WORKER_DIR, "seed.sql"), seedLines.join("\n") + "\n", "utf8");

// 10. seed_events.sql (civic_events + civic_agenda_items)
const eventLines = [
  "-- Generated by scripts/generate_seed.mjs (PR #192 Legistar & IQM2 events + agenda items)",
];
const eventCols = [
  "id", "jurisdiction_id", "body_name", "title", "starts_at", "location",
  "agenda_url", "comment_deadline", "source", "source_event_id", "packet_url", "raw_json",
];
const events = seedDb.prepare("SELECT * FROM civic_events ORDER BY id").all();
for (const ev of events) {
  eventLines.push(insertStmt("civic_events", eventCols, [
    ev.id, normalizeJurId(ev.jurisdiction_id), ev.body_name, ev.title || ev.body_name || "Meeting",
    ev.starts_at, ev.location, ev.agenda_url, ev.comment_deadline,
    ev.source, ev.source_event_id, ev.packet_url, ev.raw_json,
  ]));
}

const agendaCols = ["id", "event_id", "matter_id", "title", "item_type", "fiscal_hint_usd", "summary_md", "source_url"];
const agendaItems = seedDb.prepare("SELECT * FROM civic_agenda_items ORDER BY id").all();
for (const item of agendaItems) {
  eventLines.push(insertStmt("civic_agenda_items", agendaCols, [
    item.id, item.event_id, item.matter_id, item.title, item.item_type,
    item.fiscal_hint_usd, item.summary_md, item.source_url,
  ]));
}
fs.writeFileSync(path.join(WORKER_DIR, "seed_events.sql"), eventLines.join("\n") + "\n", "utf8");

// 11. seed_votes.sql (official_votes)
const voteLines = [
  "-- Generated by scripts/generate_seed.mjs (PR #192 official roll-call votes)",
];
const voteCols = [
  "id", "jurisdiction_id", "source", "source_event_id", "matter_id", "person_name",
  "office_title", "vote_value", "event_date", "matter_title", "source_url",
  "elected", "roll_call_key", "raw_json",
];
const votes = seedDb.prepare("SELECT * FROM official_votes ORDER BY id").all();
for (const v of votes) {
  voteLines.push(insertStmt("official_votes", voteCols, [
    v.id, normalizeJurId(v.jurisdiction_id), v.source, v.source_event_id, v.matter_id,
    v.person_name, v.office_title, v.vote_value, v.event_date, v.matter_title,
    v.source_url, v.elected, v.roll_call_key, v.raw_json,
  ]));
}
fs.writeFileSync(path.join(WORKER_DIR, "seed_votes.sql"), voteLines.join("\n") + "\n", "utf8");

console.log(JSON.stringify({
  ok: true,
  liveCounties: counties.length,
  cities: cities.length,
  zips: seenZips.size,
  canonicalBudgetRows: CANONICAL_BUDGET_ROWS.length,
  measures: measures.length,
  measureSections: sections.length,
  measureResults: results.length,
  events: events.length,
  agendaItems: agendaItems.length,
  votes: votes.length,
}, null, 2));
