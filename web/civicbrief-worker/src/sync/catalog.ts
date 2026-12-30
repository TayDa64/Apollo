/**
 * Canonical California Official Feed Catalog for Autonomous Cloudflare Workflow Sync.
 * Mirrors verified municipal endpoints in CivicPulse (Legistar, PrimeGov, CivicClerk, CivicPlus)
 * and official California State Controller Socrata fiscal actuals APIs.
 */

export type SyncTransport = "cloudflare-workflow" | "push-ingest";

export type SyncFeed =
  | {
      vendor: "legistar";
      jurisdictionId: string;
      legistarClient: string;
      fallbackClient?: string;
      commentDeadlineLocal?: string;
    }
  | {
      vendor: "primegov";
      jurisdictionId: string;
      origin: string;
    }
  | {
      vendor: "civicclerk";
      jurisdictionId: string;
      tenant: string;
    }
  | {
      vendor: "civicplus";
      jurisdictionId: string;
      agendaRssUrl: string;
      calendarRssUrl: string;
    };

/**
 * PrimeGov and CivicPlus portals + CA State Controller Socrata API accept direct
 * Cloudflare Worker egress cleanly. Legistar (Akamai) and CivicClerk (WAF) block
 * datacenter egress from AS13335, so they sync cleanly via authorized push-ingest
 * (`POST /v1/admin/sync/ingest`) from non-CF runners directly into D1.
 */
export function syncTransportForFeed(feed: SyncFeed): SyncTransport {
  return feed.vendor === "primegov" || feed.vendor === "civicplus"
    ? "cloudflare-workflow"
    : "push-ingest";
}

export const SCO_EXPENDITURES_ENDPOINT =
  "https://bythenumbers.sco.ca.gov/resource/ju3w-4gxp.json";
export const SCO_REVENUES_ENDPOINT =
  "https://bythenumbers.sco.ca.gov/resource/rrtv-rsj9.json";

/** Official SCO Socrata entity_name overrides where SCO uses abbreviated municipal names. */
export const SCO_CITY_ALIASES: Readonly<Record<string, string>> = {
  "mount-shasta": "Mt. Shasta",
  "amador-city": "Amador",
  "angels-camp": "Angels",
};

/**
 * 11 Santa Clara County cities whose canonical FY 2022-24 SCO + FY 2025-27 adopted PDF rows
 * are curated in verifiedCityBudgets.ts so automated SCO sync only appends newer fiscal years
 * (e.g., FY 2025+) without duplicating curated baseline IDs.
 */
export const CURATED_SCC_BASELINE_CITIES: ReadonlySet<string> = new Set([
  "campbell",
  "cupertino",
  "gilroy",
  "los-altos",
  "milpitas",
  "morgan-hill",
  "mountain-view",
  "palo-alto",
  "san-jose",
  "santa-clara",
  "sunnyvale",
]);

export const CIVIC_SYNC_FEEDS: readonly SyncFeed[] = [
  // ── 15 Verified Legistar WebAPI Municipalities ──────────────────────────────
  { vendor: "legistar", jurisdictionId: "mountain-view", legistarClient: "mountainview", commentDeadlineLocal: "16:30 PT" },
  { vendor: "legistar", jurisdictionId: "sunnyvale", legistarClient: "sunnyvaleca", fallbackClient: "sunnyvale", commentDeadlineLocal: "17:00 PT" },
  { vendor: "legistar", jurisdictionId: "san-jose", legistarClient: "sanjose" },
  { vendor: "legistar", jurisdictionId: "santa-clara", legistarClient: "santaclara" },
  { vendor: "legistar", jurisdictionId: "cupertino", legistarClient: "cupertino" },
  { vendor: "legistar", jurisdictionId: "oakland", legistarClient: "oakland" },
  { vendor: "legistar", jurisdictionId: "hayward", legistarClient: "hayward" },
  { vendor: "legistar", jurisdictionId: "alameda", legistarClient: "alameda" },
  { vendor: "legistar", jurisdictionId: "burlingame", legistarClient: "burlingameca" },
  { vendor: "legistar", jurisdictionId: "dublin", legistarClient: "dublin" },
  { vendor: "legistar", jurisdictionId: "hercules", legistarClient: "hercules" },
  { vendor: "legistar", jurisdictionId: "red-bluff", legistarClient: "cityofredbluff" },
  { vendor: "legistar", jurisdictionId: "sacramento", legistarClient: "sacramento" },
  { vendor: "legistar", jurisdictionId: "san-pablo", legistarClient: "sanpablo" },
  { vendor: "legistar", jurisdictionId: "santa-rosa", legistarClient: "santa-rosa" },

  // ── 10 Verified PrimeGov Public Portals ────────────────────────────────────
  { vendor: "primegov", jurisdictionId: "palo-alto", origin: "https://cityofpaloalto.primegov.com" },
  { vendor: "primegov", jurisdictionId: "albany", origin: "https://albanyca.primegov.com" },
  { vendor: "primegov", jurisdictionId: "atherton", origin: "https://atherton.primegov.com" },
  { vendor: "primegov", jurisdictionId: "foster-city", origin: "https://fostercity.primegov.com" },
  { vendor: "primegov", jurisdictionId: "fremont", origin: "https://fremont.primegov.com" },
  { vendor: "primegov", jurisdictionId: "petaluma", origin: "https://cityofpetaluma.primegov.com" },
  { vendor: "primegov", jurisdictionId: "san-bruno", origin: "https://sanbruno.primegov.com" },
  { vendor: "primegov", jurisdictionId: "san-carlos", origin: "https://cityofsancarlos.primegov.com" },
  { vendor: "primegov", jurisdictionId: "san-mateo", origin: "https://sanmateo.primegov.com" },
  { vendor: "primegov", jurisdictionId: "union-city", origin: "https://unioncity.primegov.com" },

  // ── 36 Verified CivicClerk OData Tenants (incl. Town of Paradise & Truckee)
  { vendor: "civicclerk", jurisdictionId: "los-altos", tenant: "losaltosca" },
  { vendor: "civicclerk", jurisdictionId: "gilroy", tenant: "gilroyca" },
  { vendor: "civicclerk", jurisdictionId: "milpitas", tenant: "milpitasca" },
  { vendor: "civicclerk", jurisdictionId: "morgan-hill", tenant: "morganhillca" },
  { vendor: "civicclerk", jurisdictionId: "angels-camp", tenant: "angelscampca" },
  { vendor: "civicclerk", jurisdictionId: "antioch", tenant: "antiochca" },
  { vendor: "civicclerk", jurisdictionId: "brisbane", tenant: "brisbaneca" },
  { vendor: "civicclerk", jurisdictionId: "clayton", tenant: "claytonca" },
  { vendor: "civicclerk", jurisdictionId: "colfax", tenant: "colfaxca" },
  { vendor: "civicclerk", jurisdictionId: "colma", tenant: "colmaca" },
  { vendor: "civicclerk", jurisdictionId: "colusa", tenant: "cityofcolusaca" },
  { vendor: "civicclerk", jurisdictionId: "daly-city", tenant: "dalycityca" },
  { vendor: "civicclerk", jurisdictionId: "el-cerrito", tenant: "elcerritoca" },
  { vendor: "civicclerk", jurisdictionId: "folsom", tenant: "folsomca" },
  { vendor: "civicclerk", jurisdictionId: "grass-valley", tenant: "grassvalleyca" },
  { vendor: "civicclerk", jurisdictionId: "los-altos-hills", tenant: "losaltoshillsca" },
  { vendor: "civicclerk", jurisdictionId: "orland", tenant: "cityoforlandca" },
  { vendor: "civicclerk", jurisdictionId: "oroville", tenant: "orovilleca" },
  { vendor: "civicclerk", jurisdictionId: "paradise", tenant: "paradiseca" },
  { vendor: "civicclerk", jurisdictionId: "pinole", tenant: "pinoleca" },
  { vendor: "civicclerk", jurisdictionId: "pittsburg", tenant: "pittsburgca" },
  { vendor: "civicclerk", jurisdictionId: "pleasanton", tenant: "pleasantonca" },
  { vendor: "civicclerk", jurisdictionId: "rancho-cordova", tenant: "ranchocordovaca" },
  { vendor: "civicclerk", jurisdictionId: "rio-dell", tenant: "riodellca" },
  { vendor: "civicclerk", jurisdictionId: "roseville", tenant: "rosevilleca" },
  { vendor: "civicclerk", jurisdictionId: "san-ramon", tenant: "sanramonca" },
  { vendor: "civicclerk", jurisdictionId: "st-helena", tenant: "sthelenaca" },
  { vendor: "civicclerk", jurisdictionId: "susanville", tenant: "susanvilleca" },
  { vendor: "civicclerk", jurisdictionId: "sutter-creek", tenant: "suttercreekca" },
  { vendor: "civicclerk", jurisdictionId: "truckee", tenant: "truckeeca" },
  { vendor: "civicclerk", jurisdictionId: "ukiah", tenant: "ukiahca" },
  { vendor: "civicclerk", jurisdictionId: "vallejo", tenant: "vallejoca" },
  { vendor: "civicclerk", jurisdictionId: "wheatland", tenant: "wheatlandca" },
  { vendor: "civicclerk", jurisdictionId: "winters", tenant: "wintersca" },
  { vendor: "civicclerk", jurisdictionId: "woodland", tenant: "woodlandca" },
  { vendor: "civicclerk", jurisdictionId: "yuba-city", tenant: "yubacityca" },

  // ── 1 Verified CivicPlus RSS Municipality ──────────────────────────────────
  {
    vendor: "civicplus",
    jurisdictionId: "campbell",
    agendaRssUrl: "https://www.campbellca.gov/RSSFeed.aspx?ModID=65&CID=City-Council-10",
    calendarRssUrl: "https://www.campbellca.gov/RSSFeed.aspx?ModID=58&CID=City-Council-22",
  },
];
