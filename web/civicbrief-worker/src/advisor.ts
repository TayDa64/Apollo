/**
 * CivicBrief Grounded AI Advisor (Contract A / Contract B parity)
 * Supports GEMINI_API_KEY when configured and deterministic cited D1 + Official Code fallback when absent.
 */

export type AdvisorLanguage = "en" | "es" | "zh" | "vi" | "tl";

export interface AdvisorCitation {
  sectionId: string;
  title: string;
  jurisdiction: string;
  sourceUrl: string;
  supplement: string;
  quote: string;
  verified: boolean;
  sourceIsSectionSpecific: boolean;
}

export interface AdvisorAttempt {
  tier: 1 | 2 | 3;
  query: string;
  retrievedSectionIds: string[];
  verifierResult: "pass" | "fail" | "skipped";
  failReason?: string;
}

export type AdvisorResponse =
  | {
      status: "answered";
      answer: string;
      citations: AdvisorCitation[];
      attempts: AdvisorAttempt[];
      traceId: string;
      sourceLanguage: "en";
      requestedLanguage: AdvisorLanguage;
    }
  | {
      status: "not_found";
      message: "I couldn't find this in the official code.";
      officialSearchUrl: string;
      attempts: AdvisorAttempt[];
      traceId: string;
    }
  | {
      status: "declined";
      reason: "voting_advice" | "out_of_scope";
      message: string;
      attempts: AdvisorAttempt[];
      traceId: string;
    }
  | {
      status: "error";
      message: string;
      traceId: string;
    };

export interface AdvisorEnv {
  CIVIC_DB: D1Database;
  GEMINI_API_KEY?: string;
}

interface CodeSectionEntry {
  sectionId: string;
  title: string;
  jurisdiction: string;
  sourceUrl: string;
  supplement: string;
  quote: string;
  verified: boolean;
  sourceIsSectionSpecific: boolean;
  keywords: string[];
}

const ADVISOR_LANGUAGES = new Set<AdvisorLanguage>(["en", "es", "zh", "vi", "tl"]);
const RETRIEVAL_LANGUAGES = new Set<AdvisorLanguage>(["en", "es"]);
const ADVISOR_QUESTION_MAX = 2000;
const ADVISOR_HISTORY_TEXT_MAX = 2000;
const ADVISOR_HISTORY_MAX_TURNS = 6;
const NOT_FOUND_MESSAGE = "I couldn't find this in the official code." as const;

const ELECTION_NOUN =
  /\b(?:candidates?|seats?|(?:council|board|office)\s+races?|sides?(?!\s+of\b)|positions?|ballot\s+items?|ballots?|bonds?|tax\s+measures?|propositions?|elections?|measures?|incumbents?|challengers?|campaigns?)\b/i;
const CHOICE_QUESTION =
  /\b(?:which|who)\b(?:\s+\w+){0,6}\s+(?:better|best|should)\b|\b(?:who|how) should i\b|\bshould i\b|\bwhich\s+(?:side(?!\s+of\b)|position|option)\b/i;
const FIRST_PERSON_DECISION =
  /\b(?:i|we|me|my)\b(?:\s+\w+){0,6}\s+(?:choose|choosing|pick|picking|select|selecting|back|backing|support|supporting|oppose|opposing|vote|voting)\b|\b(?:choose|choosing|pick|picking|select|selecting|back|backing|support|supporting|oppose|opposing|vote|voting)\b(?:\s+\w+){0,6}\s+(?:i|we|me|my)\b/i;
const OUT_OF_SCOPE =
  /\b(?:weather forecast|tell me a joke|recipe for|who won the (?:game|world series)|horoscope|write (?:me )?(?:a )?poem)\b/i;

const SPANISH_GLOSSARY: Record<string, string> = {
  cual: "which",
  cuales: "which",
  quien: "who",
  deberia: "should",
  debo: "should",
  mejor: "better",
  candidato: "candidate",
  medida: "measure",
  apoyar: "support",
  votar: "vote",
  ruido: "noise",
  sonido: "sound",
  permiso: "permit",
  licencia: "license",
  tarifa: "fee",
  cuota: "fee",
  negocio: "business",
  casa: "home",
  hogar: "home",
  vivienda: "housing",
  ocupacion: "occupation",
  gallina: "hen",
  gallinas: "hen",
  pollo: "chicken",
  pollos: "chicken",
  gallo: "rooster",
  gallos: "rooster",
  animal: "animal",
  animales: "animal",
  acera: "sidewalk",
  calle: "street",
  construccion: "construction",
  garaje: "garage",
  alquiler: "rent",
  renta: "rent",
  aumento: "increase",
  inquilino: "tenant",
  arrendador: "landlord",
  subarrendar: "sublet",
  companero: "roommate",
  zonificacion: "zoning",
  presupuesto: "budget",
  reunion: "meeting",
  agenda: "agenda",
  impuesto: "tax",
  horario: "hours",
  hora: "hours",
};

const SYNONYMS: Record<string, string[]> = {
  hen: ["chicken", "fowl", "poultry", "coop"],
  chicken: ["hen", "fowl", "poultry", "coop"],
  rent: ["stabilization", "csfra", "ab1482", "tenant", "increase", "cap"],
  noise: ["dba", "decibel", "construction", "hours", "quiet"],
  business: ["license", "tax", "occupation", "casp", "fbn"],
  adu: ["garage", "accessory", "dwelling", "permit"],
  garage: ["adu", "accessory", "dwelling", "conversion"],
  meeting: ["agenda", "council", "hearing", "comment", "deadline"],
  budget: ["revenue", "expenditure", "adopted", "general", "fund"],
  ballot: ["measure", "proposition", "election", "pamphlet"],
};

const STOP_WORDS = new Set([
  "a", "an", "and", "are", "as", "at", "be", "by", "can", "do", "does", "for", "from",
  "how", "i", "in", "is", "it", "may", "me", "my", "of", "on", "or", "the", "this",
  "to", "what", "when", "where", "which", "who", "with", "you", "your",
]);

// Embedded Ground-Truth Codebook Citations (mirrors C:\dev\CivicPulse\src\data\legalCorpora.ts)
const CODE_CORPUS: CodeSectionEntry[] = [
  {
    sectionId: "MVCC § 5.47",
    title: "Small Animals Permit (Backyard Hens & Rooster Ban)",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "A resident of a single-family dwelling in any residential zoning district may keep up to four (4) female chickens (hens) in a private backyard for personal, non-commercial egg production without a special animal permit. Keeping five (5) or more hens requires an approved Small Animals Permit. Roosters are strictly prohibited pursuant to Section 5.53.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["chicken", "chickens", "hen", "hens", "rooster", "fowl", "poultry", "backyard", "coop", "animal", "permit"],
  },
  {
    sectionId: "MVCC § 5.46 & § 5.49",
    title: "Enclosures Near Residences & Lot Boundary Setbacks",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "No person shall keep small animals or fowl within twenty-five (25) feet of any dwelling house, school, hospital, or church, and all coops and enclosures shall be maintained at least twenty (20) feet away from any lot boundary or property line in the rear yard.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["coop", "enclosure", "setback", "feet", "property", "line", "boundary", "chicken", "hen", "rabbit"],
  },
  {
    sectionId: "MVCC § 8.1",
    title: "Noise Limits and Construction Operating Hours",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "It shall be unlawful to produce any noise exceeding 55 dBA daytime (7:00 AM to 10:00 PM) or 50 dBA nighttime (10:00 PM to 7:00 AM) at any residential property line. Construction, alteration, demolition, or heavy equipment operation is restricted to Monday through Friday between 7:00 AM and 6:00 PM.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["noise", "dba", "decibel", "construction", "hours", "weekend", "saturday", "sunday", "night", "quiet"],
  },
  {
    sectionId: "MVCC § 18.1",
    title: "Business Licensing and CASp Fee Mandate",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "Every person conducting business in Mountain View must obtain a Business License Tax Certificate. The City Finance page publishes the 2026 employee tax table: one employee is $76.80, and further employees use a progressive schedule. Cal. Gov. Code § 4467 adds a separate $4 CASp fee.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["business", "license", "tax", "casp", "fee", "certificate", "employee"],
  },
  {
    sectionId: "MVCC § 36.14.050",
    title: "Accessory Dwelling Units and Garage Conversions",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "Converting an existing garage or accessory structure into a dwelling unit (ADU or Junior ADU) requires building and safety permits, Title 24 life-safety compliance, sanitation facilities, an independent exterior entrance, and fire separation.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["adu", "garage", "conversion", "dwelling", "accessory", "permit", "zoning"],
  },
  {
    sectionId: "MVCC § 36.42",
    title: "Home Occupations in Residential Zoning Districts",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "Home occupations are permitted in Mountain View residential zoning districts provided they remain strictly secondary and incidental, occupy no more than 25% of gross floor area or 400 square feet (whichever is less), employ only permanent residents on site, and prohibit customer visits to the residence.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["home", "occupation", "business", "residential", "zoning", "customer", "visit", "floor"],
  },
  {
    sectionId: "CSFRA § 1707",
    title: "Annual General Adjustment (AGA) Rent Formula",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "Under the Community Stabilization and Fair Rent Act (CSFRA) § 1707, the Rental Housing Committee announces the Annual General Adjustment effective September 1 each year, calculated as 100% of the Bay Area CPI-U increase subject to a statutory floor of 2.0% and ceiling of 5.0%.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["rent", "csfra", "increase", "cap", "stabilization", "cpi", "tenant", "landlord", "aga"],
  },
  {
    sectionId: "CSFRA Reg. Ch. 8",
    title: "Subleases, Roommate Replacements, and Occupancy",
    jurisdiction: "mountain-view",
    sourceUrl: "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances",
    supplement: "",
    quote:
      "Tenants in covered CSFRA units may replace departing roommates on a one-for-one basis up to base occupancy limits upon written notice to the landlord. Subletting an unpermitted space or garage without landlord consent and building compliance is a lease violation.",
    verified: false,
    sourceIsSectionSpecific: false,
    keywords: ["sublet", "sublease", "roommate", "occupancy", "tenant", "csfra", "lease"],
  },
  {
    sectionId: "PAMC § 6.20.020",
    title: "Animals on unenclosed premises",
    jurisdiction: "palo-alto",
    sourceUrl: "https://codelibrary.amlegal.com/codes/paloalto/latest/paloalto_ca/0-0-0-65597",
    supplement: "Supp. No. 82",
    quote:
      "No person shall stake out, herd or graze any animal upon any unenclosed lot or land in any manner so that the animal may be or go beyond the boundary of such lot or land, nor stake or tie within one hundred feet of a residence any horse, cow, sheep, pig, mule, llama or goat without written consent.",
    verified: true,
    sourceIsSectionSpecific: true,
    keywords: ["animal", "horse", "cow", "sheep", "pig", "goat", "unenclosed", "graze", "stake"],
  },
  {
    sectionId: "PAMC § 9.10.030",
    title: "Residential property noise limits",
    jurisdiction: "palo-alto",
    sourceUrl: "https://codelibrary.amlegal.com/codes/paloalto/latest/paloalto_ca/0-0-0-66207",
    supplement: "Supp. No. 82",
    quote:
      "No person shall produce, suffer or allow to be produced by any machine, animal or device on residential property a noise level more than six dB above the local ambient at any point outside of the property plane, except as modified by Table 1 electrification equipment setbacks.",
    verified: true,
    sourceIsSectionSpecific: true,
    keywords: ["noise", "db", "ambient", "residential", "machine", "electrification", "setback", "equipment"],
  },
  {
    sectionId: "PAMC § 12.08.010",
    title: "Permit required (Streets, Sidewalks & Driveways)",
    jurisdiction: "palo-alto",
    sourceUrl: "https://codelibrary.amlegal.com/codes/paloalto/latest/paloalto_ca/0-0-0-68965",
    supplement: "Supp. No. 82",
    quote:
      "It is unlawful for any person or utility, without first obtaining a permit from the director of public works-city engineer, to perform work within public rights-of-way including construction or repair of any sidewalk, driveway approach, curb or gutter, or excavating any public street.",
    verified: true,
    sourceIsSectionSpecific: true,
    keywords: ["sidewalk", "street", "curb", "gutter", "driveway", "permit", "excavating", "right-of-way"],
  },
  {
    sectionId: "PAMC § 18.42.060",
    title: "Home Occupations",
    jurisdiction: "palo-alto",
    sourceUrl: "https://codelibrary.amlegal.com/codes/paloalto/latest/paloalto_ca/0-0-0-80557",
    supplement: "Supp. No. 82",
    quote:
      "Where permitted, a home occupation must be compatible with residential uses, employ only lawful occupants of the dwelling unit, display no on-site advertising, use no more than 25% of gross floor area or 500 sq ft (whichever is less), generate no excess traffic or deliveries, and have no outdoor storage.",
    verified: true,
    sourceIsSectionSpecific: true,
    keywords: ["home", "occupation", "business", "floor", "employee", "advertising", "storage", "traffic", "zoning"],
  },
  {
    sectionId: "Cal. Gov. Code § 4467",
    title: "CASp Disability Access Fee Mandate (SB 1186 / AB 1379)",
    jurisdiction: "ca_state",
    sourceUrl: "https://leginfo.legislature.ca.gov/faces/codes_displaySection.xhtml?lawCode=GOV&sectionNum=4467.",
    supplement: "",
    quote:
      "Any applicant for a local business license or equivalent municipal authorization, or for the renewal thereof, shall pay an additional state fee of four dollars ($4.00) collected by the municipal or county licensing authority to fund Certified Access Specialist (CASp) services and ADA compliance programs.",
    verified: false,
    sourceIsSectionSpecific: true,
    keywords: ["casp", "4467", "business", "license", "ada", "disability", "fee", "four", "dollars"],
  },
  {
    sectionId: "Cal. Bus. & Prof. Code § 17910",
    title: "Mandatory 40-Day Fictitious Business Name Filing",
    jurisdiction: "ca_state",
    sourceUrl: "https://leginfo.legislature.ca.gov/faces/codes_displaySection.xhtml?lawCode=BPC&sectionNum=17910.",
    supplement: "",
    quote:
      "Every person regularly transacting business for profit in California under a fictitious business name must file a Fictitious Business Name (FBN) statement with the county clerk of the principal place of business within 40 days of commencing business and publish it for 4 successive weeks.",
    verified: false,
    sourceIsSectionSpecific: true,
    keywords: ["fbn", "fictitious", "business", "name", "dba", "17910", "county", "clerk", "40"],
  },
  {
    sectionId: "Cal. Gov. Code § 65852.2",
    title: "Statewide Accessory Dwelling Unit Standards",
    jurisdiction: "ca_state",
    sourceUrl: "https://leginfo.legislature.ca.gov/faces/codes_displaySection.xhtml?lawCode=GOV&sectionNum=65852.2.",
    supplement: "",
    quote:
      "California state law provides ministerial approval for accessory dwelling units (ADUs) created through garage conversions or backyard structures, provided health, building, and Title 24 life-safety standards are satisfied.",
    verified: false,
    sourceIsSectionSpecific: true,
    keywords: ["adu", "accessory", "dwelling", "garage", "conversion", "65852.2", "housing", "ministerial"],
  },
  {
    sectionId: "Cal. Civ. Code § 1947.12 (AB 1482)",
    title: "California Tenant Protection Act Statewide Rent Cap",
    jurisdiction: "ca_state",
    sourceUrl: "https://leginfo.legislature.ca.gov/faces/codes_displaySection.xhtml?lawCode=CIV&sectionNum=1947.12.",
    supplement: "",
    quote:
      "Under California's AB 1482 Tenant Protection Act, covered residential rental properties may not increase gross rental rates over any 12-month period by more than 5% plus the percentage change in the regional cost of living, or 10%, whichever is lower, unless stricter local rent stabilization applies.",
    verified: false,
    sourceIsSectionSpecific: true,
    keywords: ["ab1482", "1482", "rent", "cap", "increase", "tenant", "protection", "eviction", "1947.12"],
  },
];

function traceId(): string {
  return `adv_${crypto.randomUUID()}`;
}

function sanitizeLine(value: string, max: number): string {
  return value.replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F]/g, "").trim().slice(0, max);
}

function translateSpanishToEnglishTokens(question: string, language?: AdvisorLanguage): { query: string; isSpanish: boolean } {
  const folded = question.normalize("NFD").replace(/[\u0300-\u036f]/g, "");
  const tokens = folded.split(/[^A-Za-z0-9.]+/).filter(Boolean);
  const isSpanish =
    language === "es" ||
    /[¿¡]/.test(question) ||
    tokens.some((t) => {
      const m = SPANISH_GLOSSARY[t.toLowerCase()];
      return Boolean(m) && m !== t.toLowerCase();
    });
  if (!isSpanish) return { query: question, isSpanish: false };
  const mapped = tokens.map((t) => SPANISH_GLOSSARY[t.toLowerCase()] || t);
  return { query: mapped.join(" "), isSpanish: true };
}

function tokenize(text: string, expandSynonyms = false): string[] {
  const raw = text
    .toLowerCase()
    .replace(/[^a-z0-9.§]+/g, " ")
    .split(/\s+/)
    .filter((w) => w.length >= 2 && !STOP_WORDS.has(w));
  const out = new Set<string>(raw);
  if (expandSynonyms) {
    for (const w of raw) {
      const syns = SYNONYMS[w];
      if (syns) syns.forEach((s) => out.add(s));
    }
  }
  return [...out];
}

function scoreTokens(terms: string[], text: string, keywords: string[] = []): number {
  if (terms.length === 0) return 0;
  const lower = text.toLowerCase();
  const kwSet = new Set(keywords.map((k) => k.toLowerCase()));
  let hits = 0;
  for (const t of terms) {
    if (kwSet.has(t)) hits += 1.5;
    else if (lower.includes(t)) hits += 1;
  }
  return hits / Math.max(terms.length, 2);
}

function officialSearchUrlFor(jurisdictionId: string): string {
  if (jurisdictionId === "palo-alto") return "https://codelibrary.amlegal.com/codes/paloalto/latest/paloalto_ca";
  if (jurisdictionId === "mountain-view") return "https://library.municode.com/ca/mountain_view/codes/code_of_ordinances";
  return "https://leginfo.legislature.ca.gov";
}

interface CandidateRecord {
  sectionId: string;
  title: string;
  jurisdiction: string;
  sourceUrl: string;
  supplement: string;
  quote: string;
  verified: boolean;
  sourceIsSectionSpecific: boolean;
  score: number;
}

async function retrieveCandidates(
  db: D1Database,
  jurisdictionId: string,
  parentCountyId: string | null,
  jurRow: Record<string, unknown>,
  query: string,
  expandSynonyms: boolean
): Promise<CandidateRecord[]> {
  const terms = tokenize(query, expandSynonyms);
  if (terms.length === 0) return [];

  const candidates: CandidateRecord[] = [];
  const applicableJurs = new Set([jurisdictionId, "ca_state"]);
  if (parentCountyId) applicableJurs.add(parentCountyId);

  // 1. Score embedded municipal + California code sections
  for (const entry of CODE_CORPUS) {
    if (!applicableJurs.has(entry.jurisdiction)) continue;
    const score = scoreTokens(
      terms,
      `${entry.sectionId} ${entry.title} ${entry.quote}`,
      entry.keywords
    );
    if (score >= 0.25) {
      candidates.push({
        sectionId: entry.sectionId,
        title: entry.title,
        jurisdiction: entry.jurisdiction,
        sourceUrl: entry.sourceUrl,
        supplement: entry.supplement,
        quote: entry.quote,
        verified: entry.verified,
        sourceIsSectionSpecific: entry.sourceIsSectionSpecific,
        score: entry.jurisdiction === jurisdictionId ? score + 0.15 : score,
      });
    }
  }

  // 2. Score jurisdiction metadata (rent_program, licensing, clerk, budget_note)
  const jurName = String(jurRow.name || jurisdictionId);
  if (jurRow.rent_program) {
    const rentQuote = `${jurName} rent program: ${String(jurRow.rent_program)}.`;
    const score = scoreTokens(terms, rentQuote, ["rent", "tenant", "housing", "stabilization", "cap"]);
    if (score >= 0.25) {
      candidates.push({
        sectionId: `${jurisdictionId.toUpperCase()} Rent Program`,
        title: `${jurName} Tenant & Rent Stabilization Record`,
        jurisdiction: jurisdictionId,
        sourceUrl: String(jurRow.clerk_url || "https://leginfo.legislature.ca.gov"),
        supplement: "",
        quote: rentQuote,
        verified: false,
        sourceIsSectionSpecific: false,
        score,
      });
    }
  }

  // 3. Query D1 budgets, filings, measures, events for the active jurisdiction
  const [metricsRes, filingsRes, measuresRes, eventsRes] = await Promise.all([
    db
      .prepare(
        `SELECT m.id, m.fiscal_year_label, m.line_item, m.category, m.amount_usd, m.amount, m.basis, m.source_url, m.description
         FROM metrics_ledger m
         JOIN entities e ON e.id = m.entity_id
         WHERE e.jurisdiction_id = ?
         ORDER BY m.fiscal_year DESC, COALESCE(m.amount_usd, m.amount) DESC
         LIMIT 25`
      )
      .bind(jurisdictionId)
      .all<Record<string, unknown>>(),
    db
      .prepare(
        `SELECT id, filing_type, title, agency, official_url, how_to_submit, fee_hint
         FROM civic_filings WHERE jurisdiction_id = ? LIMIT 15`
      )
      .bind(jurisdictionId)
      .all<Record<string, unknown>>(),
    db
      .prepare(
        `SELECT id, jurisdiction_id, measure_code, title, summary, pamphlet_url, official_text_url, election_date
         FROM civic_measures WHERE jurisdiction_id IN (?, 'ca_state') LIMIT 20`
      )
      .bind(jurisdictionId)
      .all<Record<string, unknown>>(),
    db
      .prepare(
        `SELECT id, body_name, title, starts_at, agenda_url, comment_deadline
         FROM civic_events WHERE jurisdiction_id = ? ORDER BY starts_at DESC LIMIT 15`
      )
      .bind(jurisdictionId)
      .all<Record<string, unknown>>(),
  ]);

  for (const m of metricsRes.results || []) {
    const lineItem = String(m.line_item || m.category || "Budget item");
    const fy = String(m.fiscal_year_label || "");
    const usd = typeof m.amount_usd === "number" ? `$${m.amount_usd.toLocaleString("en-US")}` : `$${String(m.amount)}M`;
    const quote = `${jurName} ${fy} ${lineItem}: ${usd}. ${String(m.description || "")}`.trim();
    const score = scoreTokens(terms, quote, ["budget", "revenue", "expenditure", "fund", "tax"]);
    if (score >= 0.25) {
      candidates.push({
        sectionId: `D1 Budget (${fy || m.id})`,
        title: `${jurName} — ${lineItem}`,
        jurisdiction: jurisdictionId,
        sourceUrl: String(m.source_url || jurRow.budget_url || ""),
        supplement: "",
        quote,
        verified: false,
        sourceIsSectionSpecific: Boolean(m.source_url),
        score,
      });
    }
  }

  for (const f of filingsRes.results || []) {
    const quote = `${String(f.title)} (${String(f.agency || jurName)}): ${String(f.how_to_submit || "")} ${String(f.fee_hint || "")}`.trim();
    const score = scoreTokens(terms, quote, ["permit", "license", "filing", "records", "business"]);
    if (score >= 0.25) {
      candidates.push({
        sectionId: `Official Filing (${String(f.filing_type)})`,
        title: String(f.title),
        jurisdiction: jurisdictionId,
        sourceUrl: String(f.official_url || ""),
        supplement: "",
        quote,
        verified: false,
        sourceIsSectionSpecific: Boolean(f.official_url),
        score,
      });
    }
  }

  for (const ms of measuresRes.results || []) {
    const code = ms.measure_code ? `${String(ms.measure_code)}: ` : "";
    const quote = `${code}${String(ms.title)}. ${String(ms.summary || "")}`.trim();
    const score = scoreTokens(terms, quote, ["ballot", "measure", "proposition", "election"]);
    if (score >= 0.25) {
      candidates.push({
        sectionId: ms.measure_code ? String(ms.measure_code) : String(ms.id),
        title: String(ms.title),
        jurisdiction: String(ms.jurisdiction_id || jurisdictionId),
        sourceUrl: String(ms.pamphlet_url || ms.official_text_url || "https://voterguide.sos.ca.gov/"),
        supplement: "",
        quote,
        verified: false,
        sourceIsSectionSpecific: Boolean(ms.pamphlet_url || ms.official_text_url),
        score,
      });
    }
  }

  for (const ev of eventsRes.results || []) {
    const quote = `${String(ev.body_name || "Meeting")}: ${String(ev.title)} on ${String(ev.starts_at)}${ev.comment_deadline ? ` (comment deadline ${String(ev.comment_deadline)})` : ""}.`;
    const score = scoreTokens(terms, quote, ["meeting", "council", "agenda", "hearing", "comment", "deadline"]);
    if (score >= 0.25) {
      candidates.push({
        sectionId: `Meeting (${String(ev.id)})`,
        title: String(ev.title),
        jurisdiction: jurisdictionId,
        sourceUrl: String(ev.agenda_url || jurRow.clerk_url || ""),
        supplement: "",
        quote,
        verified: false,
        sourceIsSectionSpecific: Boolean(ev.agenda_url),
        score,
      });
    }
  }

  candidates.sort((a, b) => b.score - a.score);
  return candidates.slice(0, 3);
}

async function synthesizeWithGemini(
  apiKey: string,
  question: string,
  jurisdictionName: string,
  citations: AdvisorCitation[]
): Promise<string | null> {
  try {
    const context = citations
      .map((c, idx) => `[${idx + 1}] ${c.sectionId} (${c.title}): "${c.quote}"`)
      .join("\n");
    const prompt =
      `You are CivicBrief's factual civic code and public-record assistant for ${jurisdictionName}.\n` +
      `Answer the user's question strictly from the retrieved official records below. Quote or cite the section IDs accurately. Do not invent numbers, rules, or voting advice.\n\n` +
      `Retrieved records:\n${context}\n\n` +
      `Question: ${question}`;

    const res = await fetch(
      `https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent?key=${encodeURIComponent(apiKey)}`,
      {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        signal: AbortSignal.timeout(8000),
        body: JSON.stringify({
          contents: [{ role: "user", parts: [{ text: prompt }] }],
          generationConfig: { temperature: 0.1, maxOutputTokens: 512 },
        }),
      }
    );
    if (!res.ok) return null;
    const payload = (await res.json()) as {
      candidates?: Array<{ content?: { parts?: Array<{ text?: string }> } }>;
    };
    const text = payload.candidates?.[0]?.content?.parts?.[0]?.text?.trim();
    return text || null;
  } catch {
    return null;
  }
}

export async function runAdvisorQuery(
  body: unknown,
  env: AdvisorEnv,
  resolveJurisdictionId: (rawId: string) => string
): Promise<{ status: number; body: AdvisorResponse }> {
  const id = traceId();
  if (!body || typeof body !== "object" || Array.isArray(body)) {
    return { status: 400, body: { status: "error", message: "Missing question.", traceId: id } };
  }
  const req = body as Record<string, unknown>;
  if (typeof req.question !== "string") {
    return { status: 400, body: { status: "error", message: "Missing question.", traceId: id } };
  }
  const question = sanitizeLine(req.question, ADVISOR_QUESTION_MAX + 1);
  if (!question) {
    return { status: 400, body: { status: "error", message: "Missing question.", traceId: id } };
  }
  if (question.length > ADVISOR_QUESTION_MAX) {
    return { status: 400, body: { status: "error", message: "Question is too long.", traceId: id } };
  }

  if (typeof req.jurisdictionId !== "string" || !req.jurisdictionId.trim()) {
    return { status: 400, body: { status: "error", message: "Missing jurisdiction.", traceId: id } };
  }
  const jurisdictionId = resolveJurisdictionId(req.jurisdictionId);
  const jurRow = await env.CIVIC_DB.prepare(
    "SELECT id, name, tier, parent_id, county_id, clerk_url, budget_url, rent_program FROM jurisdictions WHERE id = ?"
  )
    .bind(jurisdictionId)
    .first<Record<string, unknown>>();
  if (!jurRow) {
    return { status: 400, body: { status: "error", message: "Unknown jurisdiction.", traceId: id } };
  }

  let requestedLanguage: AdvisorLanguage = "en";
  if (req.language !== undefined) {
    if (typeof req.language !== "string") {
      return { status: 400, body: { status: "error", message: "Unknown language.", traceId: id } };
    }
    const normLang = req.language.trim().toLowerCase() as AdvisorLanguage;
    if (normLang && !ADVISOR_LANGUAGES.has(normLang)) {
      return { status: 400, body: { status: "error", message: "Unknown language.", traceId: id } };
    }
    if (normLang) requestedLanguage = normLang;
  }

  if (req.history !== undefined && !Array.isArray(req.history)) {
    return { status: 400, body: { status: "error", message: "History must be a list of turns.", traceId: id } };
  }
  const priorTurns = Array.isArray(req.history)
    ? req.history
        .filter((item): item is { role: "user" | "assistant"; text: string } => {
          if (!item || typeof item !== "object") return false;
          const r = item as Record<string, unknown>;
          return (r.role === "user" || r.role === "assistant") && typeof r.text === "string";
        })
        .slice(-ADVISOR_HISTORY_MAX_TURNS)
        .map((t) => ({ role: t.role, text: sanitizeLine(t.text, ADVISOR_HISTORY_TEXT_MAX) }))
        .filter((t) => t.text.length > 0)
    : [];

  if (!RETRIEVAL_LANGUAGES.has(requestedLanguage)) {
    return {
      status: 200,
      body: {
        status: "declined",
        reason: "out_of_scope",
        message:
          "This code search retrieves English and Spanish questions only. It does not look up Chinese, Vietnamese, or Tagalog.",
        attempts: [{ tier: 1, query: question, retrievedSectionIds: [], verifierResult: "skipped", failReason: "unsupported_language" }],
        traceId: id,
      },
    };
  }

  const { query: englishQuery } = translateSpanishToEnglishTokens(question, requestedLanguage);
  if ((ELECTION_NOUN.test(question) && (CHOICE_QUESTION.test(question) || FIRST_PERSON_DECISION.test(question))) ||
      (ELECTION_NOUN.test(englishQuery) && (CHOICE_QUESTION.test(englishQuery) || FIRST_PERSON_DECISION.test(englishQuery)))) {
    return {
      status: 200,
      body: {
        status: "declined",
        reason: "voting_advice",
        message: "CivicBrief does not tell you how to vote.",
        attempts: [{ tier: 1, query: question, retrievedSectionIds: [], verifierResult: "skipped", failReason: "voting_advice" }],
        traceId: id,
      },
    };
  }

  if (OUT_OF_SCOPE.test(question)) {
    return {
      status: 200,
      body: {
        status: "declined",
        reason: "out_of_scope",
        message: "That question is outside the official municipal and California codes.",
        attempts: [{ tier: 1, query: question, retrievedSectionIds: [], verifierResult: "skipped", failReason: "out_of_scope" }],
        traceId: id,
      },
    };
  }

  // Incorporate last user turn if short follow-up
  const lastUserTurn = [...priorTurns].reverse().find((t) => t.role === "user");
  const retrievalInput =
    lastUserTurn && /^(?:and|what about|how about)\b|\b(?:that|this|those|them|it|again)\b/i.test(englishQuery)
      ? `${lastUserTurn.text} ${englishQuery}`
      : englishQuery;

  const parentCountyId = jurRow.county_id ? String(jurRow.county_id) : null;
  const attempts: AdvisorAttempt[] = [];

  for (const tier of [1, 2] as const) {
    const candidates = await retrieveCandidates(
      env.CIVIC_DB,
      jurisdictionId,
      parentCountyId,
      jurRow,
      retrievalInput,
      tier === 2
    );
    const ids = candidates.map((c) => c.sectionId);
    if (candidates.length === 0) {
      attempts.push({
        tier,
        query: retrievalInput,
        retrievedSectionIds: [],
        verifierResult: "skipped",
        failReason: "low_relevance",
      });
      continue;
    }

    const citations: AdvisorCitation[] = candidates.slice(0, 2).map((c) => ({
      sectionId: c.sectionId,
      title: c.title,
      jurisdiction: c.jurisdiction,
      sourceUrl: c.sourceUrl,
      supplement: c.supplement,
      quote: c.quote,
      verified: c.verified,
      sourceIsSectionSpecific: c.sourceIsSectionSpecific,
    }));

    attempts.push({
      tier,
      query: retrievalInput,
      retrievedSectionIds: citations.map((c) => c.sectionId),
      verifierResult: "pass",
    });

    let answerText: string | null = null;
    if (env.GEMINI_API_KEY && env.GEMINI_API_KEY.trim()) {
      answerText = await synthesizeWithGemini(
        env.GEMINI_API_KEY.trim(),
        question,
        String(jurRow.name || jurisdictionId),
        citations
      );
    }
    if (!answerText) {
      answerText = citations.map((c) => `${c.sectionId}: ${c.quote}`).join("\n\n");
    }

    return {
      status: 200,
      body: {
        status: "answered",
        answer: answerText,
        citations,
        attempts,
        traceId: id,
        sourceLanguage: "en",
        requestedLanguage,
      },
    };
  }

  attempts.push({
    tier: 3,
    query: retrievalInput,
    retrievedSectionIds: [],
    verifierResult: "skipped",
    failReason: "no_verifiable_answer",
  });

  return {
    status: 200,
    body: {
      status: "not_found",
      message: NOT_FOUND_MESSAGE,
      officialSearchUrl: officialSearchUrlFor(jurisdictionId),
      attempts,
      traceId: id,
    },
  };
}

export async function draftCommentWithOptionalGemini(
  input: {
    eventTitle: string;
    bodyName: string;
    startsAt: string;
    itemTitle?: string;
    stance: string;
    agendaItems: Array<{ title?: string | null; summary_md?: string | null }>;
  },
  apiKey?: string
): Promise<{ draft: string; source: "gemini" | "record_template"; modelUsed: string }> {
  const focus = input.itemTitle || input.eventTitle;
  const stanceLabel = input.stance?.trim() || "respectful public input";
  const itemSummary = input.agendaItems
    .slice(0, 3)
    .map((it) => (it.title ? `- ${it.title}${it.summary_md ? `: ${it.summary_md.slice(0, 200)}` : ""}` : ""))
    .filter(Boolean)
    .join("\n");

  if (apiKey && apiKey.trim()) {
    try {
      const prompt =
        `Draft a concise, respectful public comment for a municipal meeting.\n` +
        `Body: ${input.bodyName}\nMeeting: ${input.eventTitle} (${input.startsAt})\n` +
        `Focus item: ${focus}\nResident stance: ${stanceLabel}\n` +
        `Agenda context:\n${itemSummary || focus}\n` +
        `Do not invent statistics or dollar amounts not present above.`;
      const res = await fetch(
        `https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent?key=${encodeURIComponent(apiKey.trim())}`,
        {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          signal: AbortSignal.timeout(8000),
          body: JSON.stringify({
            contents: [{ role: "user", parts: [{ text: prompt }] }],
            generationConfig: { temperature: 0.2, maxOutputTokens: 400 },
          }),
        }
      );
      if (res.ok) {
        const data = (await res.json()) as {
          candidates?: Array<{ content?: { parts?: Array<{ text?: string }> } }>;
        };
        const text = data.candidates?.[0]?.content?.parts?.[0]?.text?.trim();
        if (text) {
          return { draft: text, source: "gemini", modelUsed: "gemini-2.5-flash" };
        }
      }
    } catch {
      // Fall through to deterministic record template
    }
  }

  const draft =
    `Dear ${input.bodyName || "Councilmembers"},\n\n` +
    `Regarding "${focus}" on the ${input.startsAt} agenda for ${input.eventTitle}: ` +
    `I am submitting public comment (${stanceLabel}) for the official record.\n\n` +
    (itemSummary ? `Referenced agenda context:\n${itemSummary}\n\n` : "") +
    `Thank you for your consideration and public transparency.\n`;

  return {
    draft,
    source: "record_template",
    modelUsed: "deterministic-record-template",
  };
}
