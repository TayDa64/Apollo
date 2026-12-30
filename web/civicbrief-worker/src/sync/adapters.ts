/**
 * Pure Cloudflare Workers-runtime official civic feed & California State Controller
 * ingestion adapters with strict domain allowlists, Town/City Council gates,
 * municipal staff roll-call exclusions, and idempotent D1 upserts.
 */
import {
  CIVIC_SYNC_FEEDS,
  CURATED_SCC_BASELINE_CITIES,
  SCO_CITY_ALIASES,
  SCO_EXPENDITURES_ENDPOINT,
  SCO_REVENUES_ENDPOINT,
  syncTransportForFeed,
  type SyncFeed,
} from "./catalog.ts";

export interface SyncEventRow {
  id: string;
  jurisdictionId: string;
  bodyName: string;
  title: string;
  startsAt: string;
  location: string | null;
  agendaUrl: string | null;
  packetUrl: string | null;
  commentDeadline: string | null;
  source: string;
  sourceEventId: string;
  rawJson: string | null;
}

export interface SyncAgendaItemRow {
  id: string;
  eventId: string;
  matterId: string | null;
  title: string;
  itemType: string | null;
  summaryMd: string | null;
  sourceUrl: string | null;
}

export interface SyncVoteRow {
  id: string;
  jurisdictionId: string;
  source: string;
  sourceEventId: string;
  matterId: string;
  personName: string;
  officeTitle: string;
  voteValue: string;
  eventDate: string;
  matterTitle: string;
  sourceUrl: string;
  rollCallKey: string;
  rawJson: string;
}

export interface SyncBundle {
  events: SyncEventRow[];
  items: SyncAgendaItemRow[];
  votes: SyncVoteRow[];
}

export interface BatchSyncSummary {
  attempted: number;
  succeeded: number;
  failedIds: string[];
  eventsUpserted: number;
  agendaItemsUpserted: number;
  votesUpserted: number;
  notes: string[];
}

export interface ScoSyncSummary {
  fiscalYearsChecked: number[];
  citiesMatched: number;
  rowsUpserted: number;
  notes: string[];
}

export type FetchLike = (input: string | URL | Request, init?: RequestInit) => Promise<Response>;

const OFFICIAL_HOSTS = [
  ".gov",
  ".ca.us",
  ".legistar.com",
  ".primegov.com",
  ".civicclerk.com",
  ".civicplus.com",
  "campbellca.gov",
];

const USER_AGENT_HEADERS: Record<string, string> = {
  Accept: "application/json",
  "User-Agent": "CivicBrief/1.0",
};

const LEGISTAR_IN_SCOPE_BODY =
  /\b((?:city|town) councils?|subcommittees?|committees?|commissions?|boards?)\b/i;

export function getTodayPt(now: Date = new Date()): string {
  const parts = new Intl.DateTimeFormat("en-CA", {
    timeZone: "America/Los_Angeles",
    year: "numeric",
    month: "2-digit",
    day: "2-digit",
  }).formatToParts(now);
  const map: Record<string, string> = {};
  for (const p of parts) map[p.type] = p.value;
  return `${map.year}-${map.month}-${map.day}`;
}

export function sanitizeText(value: unknown): string | null {
  if (typeof value !== "string") return null;
  const cleaned = value
    .replace(/<[^>]+>/g, " ")
    .replace(/&amp;/g, "&")
    .replace(/&quot;/g, '"')
    .replace(/&#39;/g, "'")
    .replace(/&lt;/g, "<")
    .replace(/&gt;/g, ">")
    .replace(/\s+/g, " ")
    .trim();
  return cleaned.length > 0 ? cleaned.slice(0, 600) : null;
}

export function officialRecordUrl(raw: unknown): string | null {
  if (typeof raw !== "string") return null;
  const trimmed = raw.trim();
  if (!trimmed) return null;
  try {
    const parsed = new URL(trimmed);
    if (parsed.protocol !== "https:") return null;
    const host = parsed.hostname.toLowerCase();
    if (OFFICIAL_HOSTS.some((suffix) => host === suffix.replace(/^\./, "") || host.endsWith(suffix))) {
      return parsed.toString();
    }
    return null;
  } catch {
    return null;
  }
}

export function isElectedCouncilBody(name: string | null | undefined, packScoped = false): boolean {
  if (!name || typeof name !== "string") return false;
  const trimmed = name.trim();
  if (!trimmed) return false;
  if (/\b(test|testing|draft|hidden|placeholder|staff)\b/i.test(trimmed)) return false;
  if (packScoped) {
    return LEGISTAR_IN_SCOPE_BODY.test(trimmed);
  }
  if (/\b(commission|board of library trustees|advisory)\b/i.test(trimmed)) return false;
  return /\b(city|town) council/i.test(trimmed);
}

export function isFullCityCouncil(name: string | null | undefined): boolean {
  if (!name || /\b(?:sub)?committees?\b/i.test(name)) return false;
  return isElectedCouncilBody(name, false);
}

export function isBlockedMeetingTitle(title: string): boolean {
  return (
    /\b(testing|test|draft status|hidden status|notes field)\b/i.test(title) ||
    /cancell?ed|cancellation/i.test(title)
  );
}

export function isStaffName(name: string): boolean {
  return /^(?:staff|(?:city|town)\s+(?:staff|manager|clerk)|clerk|assistant|director)\b/i.test(
    name.trim()
  );
}

function personKey(name: string): string {
  return (
    name
      .toLowerCase()
      .replace(/[^a-z0-9]+/g, "_")
      .replace(/^_|_$/g, "") || "member"
  );
}

function asRecord(v: unknown): Record<string, unknown> | null {
  if (!v || typeof v !== "object" || Array.isArray(v)) return null;
  return v as Record<string, unknown>;
}

function asArray(v: unknown): unknown[] {
  return Array.isArray(v) ? v : [];
}

function windowRows<T>(rows: T[], today: string, dateOf: (r: T) => string | null): { upcoming: T[]; past: T[] } {
  const upcoming = rows
    .filter((r) => {
      const d = dateOf(r);
      return d !== null && d >= today;
    })
    .sort((a, b) => (dateOf(a) || "").localeCompare(dateOf(b) || ""))
    .slice(0, 8);
  const past = rows
    .filter((r) => {
      const d = dateOf(r);
      return d !== null && d < today;
    })
    .sort((a, b) => (dateOf(b) || "").localeCompare(dateOf(a) || ""))
    .slice(0, 2);
  return { upcoming, past };
}

interface FetchJsonResult {
  ok: boolean;
  status: number;
  data: unknown | null;
  error?: string;
}

async function fetchJsonDetailed(
  url: string,
  fetchImpl: FetchLike,
  timeoutMs = 8000
): Promise<FetchJsonResult> {
  try {
    const res = await fetchImpl(url, {
      headers: USER_AGENT_HEADERS,
      signal: AbortSignal.timeout(timeoutMs),
    });
    if (!res.ok) {
      const bodyPreview = await res.text().catch(() => "");
      return {
        ok: false,
        status: res.status,
        data: null,
        error: `HTTP ${res.status}${bodyPreview ? `: ${bodyPreview.replace(/\s+/g, " ").slice(0, 70)}` : ""}`,
      };
    }
    return { ok: true, status: res.status, data: await res.json() };
  } catch (err) {
    return {
      ok: false,
      status: 0,
      data: null,
      error: err instanceof Error ? err.message : String(err),
    };
  }
}

async function fetchJson(
  url: string,
  fetchImpl: FetchLike,
  timeoutMs = 8000
): Promise<unknown | null> {
  const res = await fetchJsonDetailed(url, fetchImpl, timeoutMs);
  return res.ok ? res.data : null;
}

async function fetchText(
  url: string,
  fetchImpl: FetchLike,
  timeoutMs = 8000
): Promise<string | null> {
  try {
    const res = await fetchImpl(url, {
      headers: { Accept: "application/rss+xml, application/xml, text/xml", "User-Agent": USER_AGENT_HEADERS["User-Agent"] },
      signal: AbortSignal.timeout(timeoutMs),
    });
    if (!res.ok) return null;
    return await res.text();
  } catch {
    return null;
  }
}

/* ---------- 1. Legistar Adapter ---------- */

function formatLegistarStartsAt(dateRaw: unknown, timeRaw: unknown): { date: string; startsAt: string } | null {
  if (typeof dateRaw !== "string") return null;
  const dateMatch = dateRaw.match(/^(\d{4}-\d{2}-\d{2})/);
  if (!dateMatch) return null;
  const date = dateMatch[1];
  const time = typeof timeRaw === "string" && timeRaw.trim() ? timeRaw.trim() : "";
  return { date, startsAt: time ? `${date} ${time}` : date };
}

function normalizeVoteValue(raw: unknown): string | null {
  if (typeof raw !== "string") return null;
  const v = raw.trim().toLowerCase();
  if (v === "aye" || v === "yes" || v === "for") return "Yes";
  if (v === "no" || v === "nay" || v === "against") return "No";
  if (v === "abstain" || v === "recused") return "Abstain";
  if (v === "absent" || v === "excused") return "Absent";
  return null;
}

export async function fetchLegistarFeed(
  feed: Extract<SyncFeed, { vendor: "legistar" }>,
  today: string,
  fetchImpl: FetchLike = fetch,
  diagOut?: { error?: string }
): Promise<SyncBundle | null> {
  let client = feed.legistarClient;
  let upRes = await fetchJsonDetailed(
    `https://webapi.legistar.com/v1/${client}/events?$filter=EventDate%20ge%20datetime'${today}'&$orderby=EventDate%20asc&$top=20`,
    fetchImpl
  );
  if (!upRes.ok && feed.fallbackClient) {
    client = feed.fallbackClient;
    upRes = await fetchJsonDetailed(
      `https://webapi.legistar.com/v1/${client}/events?$filter=EventDate%20ge%20datetime'${today}'&$orderby=EventDate%20asc&$top=20`,
      fetchImpl
    );
  }
  const pastRes = await fetchJsonDetailed(
    `https://webapi.legistar.com/v1/${client}/events?$filter=EventDate%20lt%20datetime'${today}'&$orderby=EventDate%20desc&$top=12`,
    fetchImpl
  );
  const upcomingRaw = upRes.ok ? upRes.data : null;
  const pastRaw = pastRes.ok ? pastRes.data : null;

  if (upcomingRaw === null && pastRaw === null) {
    if (diagOut) diagOut.error = upRes.error || pastRes.error || "null";
    return null;
  }

  const combined = [...asArray(upcomingRaw), ...asArray(pastRaw)]
    .map(asRecord)
    .filter((r): r is Record<string, unknown> => r !== null);

  const filtered: Array<{ raw: Record<string, unknown>; date: string; startsAt: string; bodyName: string; title: string; eventId: string }> = [];
  const seen = new Set<string>();
  for (const row of combined) {
    const eid = row.EventId;
    if ((typeof eid !== "number" && typeof eid !== "string") || !String(eid).trim()) continue;
    const eventIdStr = String(eid);
    if (seen.has(eventIdStr)) continue;
    const bodyName = sanitizeText(row.EventBodyName);
    if (!bodyName || !isElectedCouncilBody(bodyName, true)) continue;
    const title = sanitizeText(row.EventComment) || bodyName;
    if (!title || isBlockedMeetingTitle(title)) continue;
    const when = formatLegistarStartsAt(row.EventDate, row.EventTime);
    if (!when) continue;
    seen.add(eventIdStr);
    filtered.push({ raw: row, date: when.date, startsAt: when.startsAt, bodyName, title, eventId: eventIdStr });
  }

  const windowed = windowRows(filtered, today, (r) => r.date);
  const chosen = [...windowed.upcoming, ...windowed.past];

  const events: SyncEventRow[] = [];
  const items: SyncAgendaItemRow[] = [];
  const votes: SyncVoteRow[] = [];

  for (const entry of chosen) {
    const row = entry.raw;
    const sourceEventId = `${feed.jurisdictionId}_${entry.eventId}`;
    const eventId = `legistar_${feed.jurisdictionId}_${entry.eventId}`;
    const agendaUrl = officialRecordUrl(row.EventAgendaFile) || officialRecordUrl(row.EventInSiteURL);
    const inSiteUrl = officialRecordUrl(row.EventInSiteURL);

    events.push({
      id: eventId,
      jurisdictionId: feed.jurisdictionId,
      bodyName: entry.bodyName,
      title: entry.title,
      startsAt: entry.startsAt,
      location: sanitizeText(row.EventLocation),
      agendaUrl,
      packetUrl: null,
      commentDeadline: feed.commentDeadlineLocal
        ? `${entry.date} ${feed.commentDeadlineLocal}`
        : null,
      source: "legistar",
      sourceEventId,
      rawJson: JSON.stringify({ EventId: row.EventId, EventInSiteURL: inSiteUrl || agendaUrl }),
    });
  }

  // Fetch agenda items for up to 3 upcoming meetings + roll-call votes for up to 2 past meetings
  const itemTargets = [...windowed.upcoming.slice(0, 3), ...windowed.past.slice(0, 2)];
  for (const entry of itemTargets) {
    const eventId = `legistar_${feed.jurisdictionId}_${entry.eventId}`;
    const sourceEventId = `${feed.jurisdictionId}_${entry.eventId}`;
    const isPast = entry.date < today;
    const rawItems = await fetchJson(
      `https://webapi.legistar.com/v1/${client}/events/${entry.eventId}/eventitems?$top=30`,
      fetchImpl
    );
    const itemRecords = asArray(rawItems)
      .map(asRecord)
      .filter((r): r is Record<string, unknown> => r !== null);

    let storedItems = 0;
    let rollCallChecks = 0;
    for (const item of itemRecords) {
      const itemId = item.EventItemId;
      const title = sanitizeText(item.EventItemTitle);
      if (!title || (typeof itemId !== "number" && typeof itemId !== "string")) continue;

      if (storedItems < 20) {
        storedItems += 1;
        items.push({
          id: `legistar_item_${eventId}_${itemId}`,
          eventId,
          matterId: item.EventItemMatterId ? String(item.EventItemMatterId) : null,
          title,
          itemType: sanitizeText(item.EventItemMatterType),
          summaryMd: sanitizeText(item.EventItemActionText),
          sourceUrl: officialRecordUrl(entry.raw.EventInSiteURL) || officialRecordUrl(entry.raw.EventAgendaFile),
        });
      }

      if (isPast && item.EventItemRollCallFlag === 1 && rollCallChecks < 5) {
        rollCallChecks += 1;
        const ballotsRaw = await fetchJson(
          `https://webapi.legistar.com/v1/${client}/eventitems/${itemId}/votes`,
          fetchImpl
        );
        for (const ballot of asArray(ballotsRaw).map(asRecord)) {
          if (!ballot) continue;
          const personName = sanitizeText(ballot.VotePersonName);
          const voteValue = normalizeVoteValue(ballot.VoteValueName);
          if (!personName || !voteValue || isStaffName(personName)) continue;
          const rollCallKey = `${feed.jurisdictionId}_${entry.eventId}_${itemId}_${personKey(personName)}`;
          votes.push({
            id: `vote_${feed.jurisdictionId}_legistar_${itemId}_${personKey(personName)}`,
            jurisdictionId: feed.jurisdictionId,
            source: "legistar",
            sourceEventId,
            matterId: String(item.EventItemMatterId || itemId),
            personName,
            officeTitle: "Councilmember",
            voteValue,
            eventDate: entry.startsAt,
            matterTitle: title,
            sourceUrl:
              officialRecordUrl(entry.raw.EventInSiteURL) ||
              `https://${client}.legistar.com/Calendar.aspx`,
            rollCallKey,
            rawJson: JSON.stringify(ballot),
          });
        }
      }
    }
  }

  return { events, items, votes };
}

/* ---------- 2. PrimeGov Adapter ---------- */

export async function fetchPrimeGovFeed(
  feed: Extract<SyncFeed, { vendor: "primegov" }>,
  today: string,
  fetchImpl: FetchLike = fetch
): Promise<SyncBundle | null> {
  const origin = feed.origin.replace(/\/$/, "");
  const committeesRaw = await fetchJson(
    `${origin}/api/committee/GetCommitteeesListByShowInPublicPortal`,
    fetchImpl
  );
  if (committeesRaw === null) return null;

  const councilNames = new Map<number, string>();
  const committeesList = Array.isArray(committeesRaw)
    ? committeesRaw
    : asArray(asRecord(committeesRaw)?.value);
  for (const row of committeesList.map(asRecord)) {
    if (!row || typeof row.id !== "number" || typeof row.name !== "string") continue;
    if (isFullCityCouncil(row.name)) councilNames.set(row.id, row.name);
  }
  if (councilNames.size === 0) return { events: [], items: [], votes: [] };

  const year = Number(today.slice(0, 4));
  const [upcomingRaw, archivedRaw] = await Promise.all([
    fetchJson(`${origin}/api/v2/PublicPortal/ListUpcomingMeetings`, fetchImpl),
    Number.isInteger(year)
      ? fetchJson(`${origin}/api/v2/PublicPortal/ListArchivedMeetings?year=${year}`, fetchImpl)
      : Promise.resolve(null),
  ]);
  if (upcomingRaw === null && archivedRaw === null) return null;

  const rows: SyncEventRow[] = [];
  const seen = new Set<string>();
  const combined = [...asArray(upcomingRaw), ...asArray(archivedRaw)].map(asRecord);
  for (const m of combined) {
    if (!m || typeof m.id !== "number" || !Number.isInteger(m.id)) continue;
    if (typeof m.committeeId !== "number" || !councilNames.has(m.committeeId)) continue;
    const title = sanitizeText(m.title);
    if (!title || !isFullCityCouncil(title) || isBlockedMeetingTitle(title)) continue;
    const when =
      typeof m.dateTime === "string"
        ? m.dateTime.match(/^(\d{4}-\d{2}-\d{2})[T ](\d{2}:\d{2})/)
        : null;
    if (!when) continue;
    const rawId = String(m.id);
    if (seen.has(rawId)) continue;
    seen.add(rawId);

    const committeeName = councilNames.get(m.committeeId) ?? "";
    const bodyName =
      /\btown council/i.test(committeeName) || /\btown council/i.test(title)
        ? "Town Council"
        : "City Council";

    const docUrl = (templateName: string): string | null => {
      const docs = asArray(m.documentList)
        .map(asRecord)
        .filter((d): d is Record<string, unknown> => d !== null && d.publishStatus === 1 && d.templateName === templateName);
      const doc = docs.find((d) => d.compileOutputType !== 3) || docs[0];
      if (!doc) return null;
      if (typeof doc.link === "string" && doc.link) {
        try {
          return officialRecordUrl(new URL(doc.link, origin).toString());
        } catch {
          return null;
        }
      }
      const tid = typeof doc.templateId === "number" ? doc.templateId : 0;
      const cid = typeof doc.id === "number" ? doc.id : 0;
      const param = tid > 0 ? `meetingTemplateId=${tid}` : `compiledMeetingDocumentFileId=${cid}`;
      const rel =
        doc.compileOutputType === 3
          ? `/Portal/Meeting?${param}`
          : `/Public/CompiledDocument?${param}&compileOutputType=${doc.compileOutputType}`;
      return officialRecordUrl(`${origin}${rel}`);
    };

    rows.push({
      id: `primegov_${feed.jurisdictionId}_${rawId}`,
      jurisdictionId: feed.jurisdictionId,
      bodyName,
      title,
      startsAt: `${when[1]} ${when[2]}`,
      location: sanitizeText(m.location),
      agendaUrl: docUrl("Agenda") || docUrl("HTML Agenda"),
      packetUrl: docUrl("Packet"),
      commentDeadline: null,
      source: "primegov",
      sourceEventId: `${feed.jurisdictionId}_${rawId}`,
      rawJson: JSON.stringify(m),
    });
  }

  const windowed = windowRows(rows, today, (r) => r.startsAt.slice(0, 10));
  return { events: [...windowed.upcoming, ...windowed.past], items: [], votes: [] };
}

/* ---------- 3. CivicClerk OData Adapter ---------- */

function civicClerkWallClock(value: unknown): { date: string; startsAt: string } | null {
  if (typeof value !== "string") return null;
  const m = value.match(/^(\d{4}-\d{2}-\d{2})(?:[T ](\d{2}:\d{2}))?/);
  if (!m) return null;
  return { date: m[1], startsAt: m[2] ? `${m[1]} ${m[2]}` : m[1] };
}

function flattenCivicClerkItems(meeting: unknown): Record<string, unknown>[] {
  const out: Record<string, unknown>[] = [];
  const seen = new Set<number>();
  const walk = (arr: unknown): void => {
    for (const raw of asArray(arr)) {
      const rec = asRecord(raw);
      if (!rec) continue;
      if (typeof rec.id === "number") {
        if (seen.has(rec.id)) continue;
        seen.add(rec.id);
      }
      if (rec.isDeleted === true) continue;
      out.push(rec);
      walk(rec.childItems);
    }
  };
  walk(asRecord(meeting)?.items);
  return out;
}

export async function fetchCivicClerkFeed(
  feed: Extract<SyncFeed, { vendor: "civicclerk" }>,
  today: string,
  fetchImpl: FetchLike = fetch,
  diagOut?: { error?: string }
): Promise<SyncBundle | null> {
  const base = `https://${feed.tenant}.api.civicclerk.com/v1`;
  const catRes = await fetchJsonDetailed(`${base}/EventCategories`, fetchImpl);
  if (!catRes.ok) {
    if (diagOut) diagOut.error = `EventCategories ${catRes.error || "failed"}`;
    return null;
  }
  const categoriesRaw = catRes.data;

  const catList = asArray(asRecord(categoriesRaw)?.value ?? categoriesRaw);
  const categoryIds: number[] = [];
  for (const row of catList.map(asRecord)) {
    if (!row || row.isPublic === 0) continue;
    if (typeof row.categoryDesc === "string" && isFullCityCouncil(row.categoryDesc) && typeof row.id === "number") {
      categoryIds.push(row.id);
    }
  }
  if (categoryIds.length === 0) return { events: [], items: [], votes: [] };

  const catParam = `[${categoryIds.join(",")}]`;
  const [upcomingRaw, pastRaw] = await Promise.all([
    fetchJson(
      `${base}/Events/GetEventsList(fromDate='${today}',toDate='',categoryIds=${catParam},skip=0,sortDescending=false,cursorId=0)`,
      fetchImpl
    ),
    fetchJson(
      `${base}/Events/GetEventsList(fromDate='',toDate='${today}',categoryIds=${catParam},skip=0,sortDescending=true,cursorId=0)`,
      fetchImpl
    ),
  ]);
  if (upcomingRaw === null && pastRaw === null) return null;

  const combined = [...asArray(asRecord(upcomingRaw)?.items), ...asArray(asRecord(pastRaw)?.items)].map(asRecord);
  const byId = new Map<number, { event: SyncEventRow; agendaId: number; date: string }>();
  for (const rec of combined) {
    if (!rec || typeof rec.id !== "number" || !Number.isInteger(rec.id)) continue;
    const categoryName = typeof rec.categoryName === "string" ? rec.categoryName : "";
    if (!isFullCityCouncil(categoryName)) continue;
    const title = sanitizeText(rec.eventName) || sanitizeText(categoryName);
    if (!title || isBlockedMeetingTitle(title)) continue;
    const when = civicClerkWallClock(rec.startDateTime) || civicClerkWallClock(rec.eventDate);
    if (!when) continue;

    const findFile = (typeName: string): string | null => {
      for (const f of asArray(rec.publishedFiles).map(asRecord)) {
        if (!f || f.type !== typeName || typeof f.fileId !== "number" || f.fileId <= 0) continue;
        return officialRecordUrl(
          `https://${feed.tenant}.api.civicclerk.com/v1/Meetings/GetMeetingFileStream(fileId=${f.fileId},plainText=false)`
        );
      }
      return null;
    };
    const portal = officialRecordUrl(`https://${feed.tenant}.portal.civicclerk.com/event/${rec.id}/files`);
    const locObj = asRecord(rec.eventLocation);
    const location = locObj
      ? sanitizeText(
          [
            locObj.address1,
            locObj.address2,
            [locObj.city, locObj.state].filter((s) => typeof s === "string" && s.trim()).join(", "),
            locObj.zipCode,
          ]
            .filter((s) => typeof s === "string" && s.trim())
            .join(", ")
        )
      : null;

    byId.set(rec.id, {
      agendaId: typeof rec.agendaId === "number" ? rec.agendaId : 0,
      date: when.date,
      event: {
        id: `civicclerk_${feed.jurisdictionId}_${rec.id}`,
        jurisdictionId: feed.jurisdictionId,
        bodyName: categoryName,
        title,
        startsAt: when.startsAt,
        location,
        agendaUrl: findFile("Agenda") || portal,
        packetUrl: findFile("Agenda Packet"),
        commentDeadline: null,
        source: "civicclerk",
        sourceEventId: `${feed.jurisdictionId}_${rec.id}`,
        rawJson: JSON.stringify(rec),
      },
    });
  }

  const windowed = windowRows([...byId.values()], today, (r) => r.date);
  const chosen = [...windowed.upcoming, ...windowed.past];
  const events = chosen.map((c) => c.event);
  const items: SyncAgendaItemRow[] = [];
  const votes: SyncVoteRow[] = [];

  // Pull agenda items & roll-call votes for up to 3 meetings per portal to stay crisp within Worker subrequest budgets
  const detailTargets = [...windowed.upcoming.slice(0, 2), ...windowed.past.slice(0, 1)];
  for (const entry of detailTargets) {
    if (entry.agendaId <= 0) continue;
    const meeting = await fetchJson(`${base}/Meetings/${entry.agendaId}`, fetchImpl);
    if (!meeting) continue;
    const sourceUrl = entry.event.agendaUrl || `https://${feed.tenant}.portal.civicclerk.com/`;
    let storedItems = 0;
    for (const item of flattenCivicClerkItems(meeting)) {
      const title = sanitizeText(item.agendaObjectItemName);
      if (title && storedItems < 25) {
        storedItems += 1;
        items.push({
          id: `civicclerk_item_${entry.event.id}_${typeof item.id === "number" ? item.id : storedItems}`,
          eventId: entry.event.id,
          matterId: typeof item.id === "number" ? String(item.id) : null,
          title,
          itemType: sanitizeText(item.agendaObjItemStatusName),
          summaryMd: sanitizeText(item.agendaObjectItemDescription),
          sourceUrl,
        });
      }
      const motions = asArray(item.minutesItemVotes).map(asRecord);
      for (let mIdx = 0; mIdx < motions.length && mIdx < 10; mIdx += 1) {
        const motion = motions[mIdx];
        if (!motion) continue;
        const groups: Array<[string, unknown]> = [
          ["Yes", motion.yesVotes],
          ["No", motion.noVotes],
          ["Abstain", motion.abstainVotes],
        ];
        for (const [voteValue, names] of groups) {
          for (const rawName of asArray(names)) {
            if (typeof rawName !== "string") continue;
            const personName = sanitizeText(rawName);
            if (!personName || isStaffName(personName)) continue;
            const itemKey = typeof item.id === "number" ? item.id : "item";
            const rollCallKey = `${feed.jurisdictionId}_civicclerk_${itemKey}_${mIdx}_${voteValue}_${personKey(personName)}`;
            votes.push({
              id: `vote_${feed.jurisdictionId}_civicclerk_${itemKey}_${mIdx}_${voteValue}_${personKey(personName)}`,
              jurisdictionId: feed.jurisdictionId,
              source: "civicclerk",
              sourceEventId: entry.event.sourceEventId,
              matterId: String(itemKey),
              personName,
              officeTitle: "Councilmember",
              voteValue,
              eventDate: entry.event.startsAt,
              matterTitle: title || "Agenda item",
              sourceUrl,
              rollCallKey,
              rawJson: JSON.stringify(motion),
            });
          }
        }
      }
    }
  }

  return { events, items, votes };
}

/* ---------- 4. CivicPlus RSS Adapter (Campbell) ---------- */

function parseRssTag(block: string, tag: string): string | null {
  const m = block.match(new RegExp(`<${tag}[^>]*>([\\s\\S]*?)<\\/${tag}>`, "i"));
  if (!m) return null;
  return m[1].replace(/^<!\[CDATA\[([\s\S]*?)\]\]>$/, "$1").trim();
}

export async function fetchCivicPlusFeed(
  feed: Extract<SyncFeed, { vendor: "civicplus" }>,
  today: string,
  fetchImpl: FetchLike = fetch
): Promise<SyncBundle | null> {
  const [agendaXml, calXml] = await Promise.all([
    fetchText(feed.agendaRssUrl, fetchImpl),
    fetchText(feed.calendarRssUrl, fetchImpl),
  ]);
  if (agendaXml === null && calXml === null) return null;

  const events: SyncEventRow[] = [];
  const seen = new Set<string>();
  const processXml = (xml: string | null, source: "agendacenter" | "civicplus") => {
    if (!xml) return;
    const blocks = xml.match(/<item[\s\S]*?<\/item>/gi) || [];
    for (const block of blocks) {
      const title = sanitizeText(parseRssTag(block, "title"));
      const link = officialRecordUrl(parseRssTag(block, "link"));
      const pubDate = parseRssTag(block, "pubDate") || parseRssTag(block, "calendarEvent:EventDates");
      if (!title || !isFullCityCouncil(title) || isBlockedMeetingTitle(title) || !link) continue;
      const d = pubDate ? new Date(pubDate) : null;
      if (!d || Number.isNaN(d.getTime())) continue;
      const dateStr = d.toISOString().slice(0, 10);
      const idSlug = `${dateStr}_${personKey(title).slice(0, 32)}`;
      if (seen.has(idSlug)) continue;
      seen.add(idSlug);
      const bodyName = /\btown council/i.test(title) ? "Town Council" : "City Council";
      events.push({
        id: `${source}_${feed.jurisdictionId}_${idSlug}`,
        jurisdictionId: feed.jurisdictionId,
        bodyName,
        title,
        startsAt: dateStr,
        location: sanitizeText(parseRssTag(block, "calendarEvent:Location")),
        agendaUrl: link,
        packetUrl: null,
        commentDeadline: null,
        source,
        sourceEventId: `${feed.jurisdictionId}_${idSlug}`,
        rawJson: JSON.stringify({ title, link, pubDate }),
      });
    }
  };

  processXml(agendaXml, "agendacenter");
  processXml(calXml, "civicplus");
  const windowed = windowRows(events, today, (r) => r.startsAt.slice(0, 10));
  return { events: [...windowed.upcoming, ...windowed.past], items: [], votes: [] };
}

/* ---------- Unified Dispatcher & Idempotent D1 Upsert ---------- */

export async function fetchFeedBundle(
  feed: SyncFeed,
  today: string,
  fetchImpl: FetchLike = fetch,
  diagOut?: { error?: string }
): Promise<SyncBundle | null> {
  switch (feed.vendor) {
    case "legistar":
      return fetchLegistarFeed(feed, today, fetchImpl, diagOut);
    case "primegov":
      return fetchPrimeGovFeed(feed, today, fetchImpl);
    case "civicclerk":
      return fetchCivicClerkFeed(feed, today, fetchImpl, diagOut);
    case "civicplus":
      return fetchCivicPlusFeed(feed, today, fetchImpl);
  }
}

async function execBatch(db: D1Database, statements: D1PreparedStatement[]): Promise<void> {
  if (statements.length === 0) return;
  const CHUNK_SIZE = 40;
  for (let i = 0; i < statements.length; i += CHUNK_SIZE) {
    const chunk = statements.slice(i, i + CHUNK_SIZE);
    if (typeof db.batch === "function") {
      await db.batch(chunk);
    } else {
      for (const stmt of chunk) {
        await stmt.run();
      }
    }
  }
}

export async function upsertBundleToD1(
  db: D1Database,
  bundle: SyncBundle
): Promise<{ events: number; items: number; votes: number }> {
  const statements: D1PreparedStatement[] = [];

  for (const e of bundle.events) {
    statements.push(
      db
        .prepare(
          `INSERT OR REPLACE INTO civic_events
            (id, jurisdiction_id, body_name, title, starts_at, location, agenda_url, comment_deadline, source, source_event_id, packet_url, raw_json)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`
        )
        .bind(
          e.id,
          e.jurisdictionId,
          e.bodyName,
          e.title,
          e.startsAt,
          e.location,
          e.agendaUrl,
          e.commentDeadline,
          e.source,
          e.sourceEventId,
          e.packetUrl,
          e.rawJson
        )
    );
  }

  for (const it of bundle.items) {
    statements.push(
      db
        .prepare(
          `INSERT OR REPLACE INTO civic_agenda_items
            (id, event_id, matter_id, title, item_type, summary_md, source_url)
           VALUES (?, ?, ?, ?, ?, ?, ?)`
        )
        .bind(it.id, it.eventId, it.matterId, it.title, it.itemType, it.summaryMd, it.sourceUrl)
    );
  }

  for (const v of bundle.votes) {
    statements.push(
      db
        .prepare(
          `INSERT OR REPLACE INTO official_votes
            (id, jurisdiction_id, source, source_event_id, matter_id, person_name, office_title, vote_value, event_date, matter_title, source_url, elected, roll_call_key, raw_json)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 1, ?, ?)`
        )
        .bind(
          v.id,
          v.jurisdictionId,
          v.source,
          v.sourceEventId,
          v.matterId,
          v.personName,
          v.officeTitle,
          v.voteValue,
          v.eventDate,
          v.matterTitle,
          v.sourceUrl,
          v.rollCallKey,
          v.rawJson
        )
    );
  }

  await execBatch(db, statements);
  return { events: bundle.events.length, items: bundle.items.length, votes: bundle.votes.length };
}

export async function syncFeedBatch(
  db: D1Database,
  feeds: readonly SyncFeed[],
  today: string = getTodayPt(),
  fetchImpl: FetchLike = fetch
): Promise<BatchSyncSummary> {
  const results = await Promise.allSettled(
    feeds.map(async (feed) => {
      const diag: { error?: string } = {};
      const bundle = await fetchFeedBundle(feed, today, fetchImpl, diag);
      return { feed, bundle, diagError: diag.error };
    })
  );

  const summary: BatchSyncSummary = {
    attempted: feeds.length,
    succeeded: 0,
    failedIds: [],
    eventsUpserted: 0,
    agendaItemsUpserted: 0,
    votesUpserted: 0,
    notes: [],
  };

  for (let i = 0; i < results.length; i += 1) {
    const res = results[i];
    const feed = feeds[i];
    if (res.status !== "fulfilled") {
      summary.failedIds.push(feed.jurisdictionId);
      const reason = res.reason instanceof Error ? res.reason.message : String(res.reason);
      summary.notes.push(`${feed.jurisdictionId}: error (${reason.slice(0, 120)}); existing D1 rows preserved`);
      continue;
    }
    if (res.value.bundle === null) {
      summary.failedIds.push(feed.jurisdictionId);
      summary.notes.push(
        `${feed.jurisdictionId}: skipped (${feed.vendor} ${res.value.diagError || "null"}; existing D1 rows preserved)`
      );
      continue;
    }
    try {
      const counts = await upsertBundleToD1(db, res.value.bundle);
      summary.succeeded += 1;
      summary.eventsUpserted += counts.events;
      summary.agendaItemsUpserted += counts.items;
      summary.votesUpserted += counts.votes;
      if (counts.events > 0 || counts.votes > 0) {
        summary.notes.push(
          `${feed.jurisdictionId}: ${counts.events} meetings, ${counts.items} items, ${counts.votes} votes`
        );
      }
    } catch (err) {
      summary.failedIds.push(feed.jurisdictionId);
      const reason = err instanceof Error ? err.message : String(err);
      summary.notes.push(`${feed.jurisdictionId}: d1 upsert error (${reason.slice(0, 120)})`);
    }
  }

  return summary;
}

/* ---------- 5. California State Controller (SCO) Socrata Live Sync ---------- */

function formatYearList(years: number[]): string {
  const sorted = [...new Set(years.filter((y) => Number.isInteger(y)))].sort((a, b) => a - b);
  if (sorted.length === 0) return "";
  if (sorted.length === 1) return `fiscal year ending ${sorted[0]}`;
  if (sorted.length === 2) return `fiscal years ending ${sorted[0]} and ${sorted[1]}`;
  return `fiscal years ending ${sorted.slice(0, -1).join(", ")}, and ${sorted[sorted.length - 1]}`;
}

function fiscalYearLabel(fy: number): string {
  return `FY ${fy - 1}-${String(fy).slice(-2)}`;
}

function normalizeCityNameKey(name: string): string {
  return name
    .replace(/^(City and County of|City of|Town of)\s+/i, "")
    .normalize("NFD")
    .replace(/[\u0300-\u036f]/g, "")
    .toLowerCase()
    .replace(/[^a-z0-9]+/g, " ")
    .trim();
}

export async function syncScoFiscalUpdates(
  db: D1Database,
  fiscalYears: number[] = [2024, 2025, 2026],
  fetchImpl: FetchLike = fetch
): Promise<ScoSyncSummary> {
  const jurRes = await db
    .prepare("SELECT id, name FROM jurisdictions WHERE tier = 'Municipal'")
    .all<{ id: string; name: string }>();

  const cityByScoKey = new Map<string, string>();
  for (const row of jurRes.results || []) {
    const alias = SCO_CITY_ALIASES[row.id];
    cityByScoKey.set(normalizeCityNameKey(alias || row.name), row.id);
  }

  const fyClause = fiscalYears.map((y) => `'${y}'`).join(",");
  const query = `$select=entity_name,fiscal_year,sum(value) as total&$where=fiscal_year in(${fyClause})&$group=entity_name,fiscal_year&$limit=5000`;
  const [expRaw, revRaw] = await Promise.all([
    fetchJson(`${SCO_EXPENDITURES_ENDPOINT}?${query}`, fetchImpl, 12000),
    fetchJson(`${SCO_REVENUES_ENDPOINT}?${query}`, fetchImpl, 12000),
  ]);

  if (expRaw === null && revRaw === null) {
    return {
      fiscalYearsChecked: fiscalYears,
      citiesMatched: 0,
      rowsUpserted: 0,
      notes: ["SCO Socrata endpoints unreachable; existing D1 ledger preserved."],
    };
  }

  const retrievedAt = new Date().toISOString().slice(0, 10);
  const statements: D1PreparedStatement[] = [];
  const matchedCities = new Set<string>();
  const seenEntities = new Set<string>();

  const ingestDataset = (
    rows: unknown,
    recordType: "Expenditure" | "Revenue",
    sourceUrl: string,
    idSuffix: string
  ) => {
    for (const r of asArray(rows).map(asRecord)) {
      if (!r || typeof r.entity_name !== "string") continue;
      const fy = Number(r.fiscal_year);
      const total = Math.round(Number(r.total));
      if (!Number.isInteger(fy) || !Number.isFinite(total) || total <= 0) continue;
      const cityId = cityByScoKey.get(normalizeCityNameKey(r.entity_name));
      if (!cityId) continue;
      // Preserve curated FY <= 2024 rows on the 11 Santa Clara County baseline cities
      if (CURATED_SCC_BASELINE_CITIES.has(cityId) && fy <= 2024) continue;

      matchedCities.add(cityId);
      const rowId = `cb_${cityId.replace(/-/g, "_")}_fy${fy}_sco_${idSuffix}`;
      const entityId = `budget_${rowId}`;
      const lineItem =
        recordType === "Expenditure"
          ? "Total Reported Expenditures (All Funds, Cities Annual Report)"
          : "Total Reported Revenues (All Funds, Cities Annual Report)";
      const label = fiscalYearLabel(fy);
      const desc = `Reported actual · All funds · ${label}. ${lineItem}.`;

      if (!seenEntities.has(entityId)) {
        seenEntities.add(entityId);
        statements.push(
          db
            .prepare("INSERT OR REPLACE INTO entities (id, jurisdiction_id, name, type) VALUES (?, ?, ?, ?)")
            .bind(entityId, cityId, lineItem, recordType === "Revenue" ? "Revenue Source" : "Department")
        );
      }

      statements.push(
        db
          .prepare(
            `INSERT OR REPLACE INTO metrics_ledger
              (id, entity_id, fiscal_year, type, category, fund_type, positions, amount, description,
               amount_usd, unit, basis, fund_scope, fiscal_year_label, line_item, source_url,
               retrieved_at, source_id, notes, sums_with_group, source_page)
             VALUES (?, ?, ?, ?, ?, 'All Funds', 0, ?, ?, ?, 'usd', 'actual_reported', 'all_funds', ?, ?, ?, ?, ?, ?, ?, NULL)`
          )
          .bind(
            rowId,
            entityId,
            fy,
            recordType,
            recordType === "Expenditure" ? "Total Citywide Expenditures" : "Total Citywide Revenues",
            total / 1_000_000,
            desc,
            total,
            label,
            lineItem,
            sourceUrl,
            retrievedAt,
            `ca-sco-cities-fy${fy}`,
            "California State Controller Cities Annual Report sum across all funds. Transfers not netted. Not an adopted budget.",
            `${cityId}-fy${fy}-sco-${idSuffix}`
          )
      );
    }
  };

  ingestDataset(expRaw, "Expenditure", SCO_EXPENDITURES_ENDPOINT, "exp");
  ingestDataset(revRaw, "Revenue", SCO_REVENUES_ENDPOINT, "rev");

  await execBatch(db, statements);

  return {
    fiscalYearsChecked: fiscalYears,
    citiesMatched: matchedCities.size,
    rowsUpserted: statements.length - seenEntities.size,
    notes: [
      `SCO Socrata synced ${matchedCities.size} cities (${statements.length - seenEntities.size} rows) for ${formatYearList(fiscalYears)}.`,
    ],
  };
}

/* ---------- 6. Public Sync Telemetry Reader ---------- */

export async function getSyncStatus(db: D1Database): Promise<Record<string, unknown>> {
  const [counts, recentRuns] = await Promise.all([
    db
      .prepare(
        `SELECT
          (SELECT COUNT(*) FROM jurisdictions WHERE tier = 'Municipal') AS municipal_cities,
          (SELECT COUNT(DISTINCT jurisdiction_id) FROM civic_events) AS jurisdictions_with_events,
          (SELECT COUNT(*) FROM civic_events) AS total_events,
          (SELECT COUNT(*) FROM civic_agenda_items) AS total_agenda_items,
          (SELECT COUNT(*) FROM official_votes) AS total_votes,
          (SELECT COUNT(DISTINCT e.jurisdiction_id) FROM metrics_ledger m JOIN entities e ON e.id = m.entity_id) AS jurisdictions_with_budgets,
          (SELECT COUNT(*) FROM jurisdictions WHERE tier = 'Municipal' AND rent_json IS NOT NULL) AS cities_with_local_rso`
      )
      .first<Record<string, unknown>>(),
    db
      .prepare(
        `SELECT id, trigger_source, scope, status, started_at, finished_at,
                feeds_attempted, feeds_succeeded, events_upserted, agenda_items_upserted,
                votes_upserted, sco_rows_upserted
         FROM civic_sync_runs
         ORDER BY started_at DESC
         LIMIT 5`
      )
      .all<Record<string, unknown>>()
      .catch(() => ({ results: [] as Record<string, unknown>[] })),
  ]);

  const runs = recentRuns.results || [];
  const latest = runs[0] || null;
  const edgeWorkflowFeeds = CIVIC_SYNC_FEEDS.filter((f) => syncTransportForFeed(f) === "cloudflare-workflow").length;
  return {
    ok: true,
    engine: "cloudflare-workflows",
    configuredFeeds: CIVIC_SYNC_FEEDS.length,
    edgeWorkflowFeeds,
    pushIngestFeeds: CIVIC_SYNC_FEEDS.length - edgeWorkflowFeeds,
    scheduleCrons: ["0 17 * * MON-FRI", "0 1 * * TUE-SAT", "0 13 * * SUN"],
    coverage: counts || {},
    latestRun: latest,
    recentRuns: runs,
  };
}
