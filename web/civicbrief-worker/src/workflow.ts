/**
 * Durable Cloudflare Workflow for Autonomous California Civic Data Sync.
 *
 * Triggered automatically via Wrangler Cron Triggers (weekdays 9 AM & 5 PM PST
 * for official municipal council feeds; Sunday mornings for full council + SCO
 * State Controller fiscal actuals), or on demand via `wrangler workflows trigger`
 * / `POST /v1/admin/sync/trigger`.
 *
 * Every batch of 6 municipal portals runs in its own durable, auto-retried step
 * writing idempotently to Cloudflare D1 (`this.env.CIVIC_DB`), so one slow or
 * unavailable city portal never blocks the rest of the state.
 */
import { WorkflowEntrypoint, type WorkflowEvent, type WorkflowStep } from "cloudflare:workers";
import type { CivicSyncParams, Env } from "./api.ts";
import { CIVIC_SYNC_FEEDS, syncTransportForFeed, type SyncFeed } from "./sync/catalog.ts";
import {
  getTodayPt,
  syncFeedBatch,
  syncScoFiscalUpdates,
  type BatchSyncSummary,
  type ScoSyncSummary,
} from "./sync/adapters.ts";

const BATCH_SIZE = 6;

function chunkFeeds(feeds: readonly SyncFeed[], size: number): SyncFeed[][] {
  const chunks: SyncFeed[][] = [];
  for (let i = 0; i < feeds.length; i += size) {
    chunks.push(feeds.slice(i, i + size));
  }
  return chunks;
}

export class CivicSyncWorkflow extends WorkflowEntrypoint<Env, CivicSyncParams> {
  async run(event: WorkflowEvent<CivicSyncParams>, step: WorkflowStep) {
    const rawParams = (event.payload || {}) as Partial<CivicSyncParams>;
    const triggerSource: "cron" | "manual" =
      rawParams.triggerSource === "manual" ? "manual" : "cron";
    const scope: "meetings" | "sco" | "all" =
      rawParams.scope === "sco" || rawParams.scope === "all" ? rawParams.scope : "meetings";
    const cityFilter =
      Array.isArray(rawParams.cities) && rawParams.cities.length > 0
        ? new Set(rawParams.cities.map((c) => String(c).trim().toLowerCase()).filter(Boolean))
        : null;
    const fiscalYears =
      Array.isArray(rawParams.fiscalYears) && rawParams.fiscalYears.length > 0
        ? rawParams.fiscalYears.map((y) => Number(y)).filter((y) => Number.isInteger(y))
        : [2024, 2025, 2026];

    const runId = event.instanceId || `sync_${Date.now()}`;
    const todayPt = await step.do("init-sync-run", async () => {
      const today = getTodayPt();
      await this.env.CIVIC_DB.prepare(
        `INSERT OR REPLACE INTO civic_sync_runs
          (id, trigger_source, scope, status, started_at, summary_json)
         VALUES (?, ?, ?, 'running', strftime('%Y-%m-%dT%H:%M:%SZ','now'), ?)`
      )
        .bind(
          runId,
          triggerSource,
          scope,
          JSON.stringify({ cron: rawParams.cron || null, todayPt: today, cities: rawParams.cities || null })
        )
        .run();
      return today;
    });

    let feedsAttempted = 0;
    let feedsSucceeded = 0;
    let eventsUpserted = 0;
    let agendaItemsUpserted = 0;
    let votesUpserted = 0;
    let scoRowsUpserted = 0;
    const failedIds: string[] = [];
    const notes: string[] = [];

    if (scope === "meetings" || scope === "all") {
      // By default, autonomous Cloudflare Workflow runs target edge-compatible portals
      // (PrimeGov + CivicPlus) without hammering upstream WAFs on AS13335.
      // Explicit city lists still run on demand if requested.
      const selectedFeeds = cityFilter
        ? CIVIC_SYNC_FEEDS.filter((f) => cityFilter.has(f.jurisdictionId))
        : CIVIC_SYNC_FEEDS.filter((f) => syncTransportForFeed(f) === "cloudflare-workflow");
      const batches = chunkFeeds(selectedFeeds, BATCH_SIZE);

      for (let i = 0; i < batches.length; i += 1) {
        const batch = batches[i];
        const batchResult: BatchSyncSummary = await step.do(
          `sync-feeds-batch-${i}`,
          {
            retries: { limit: 2, delay: "5 seconds", backoff: "exponential" },
            timeout: "2 minutes",
          },
          async () => syncFeedBatch(this.env.CIVIC_DB, batch, todayPt)
        );

        feedsAttempted += batchResult.attempted;
        feedsSucceeded += batchResult.succeeded;
        eventsUpserted += batchResult.eventsUpserted;
        agendaItemsUpserted += batchResult.agendaItemsUpserted;
        votesUpserted += batchResult.votesUpserted;
        failedIds.push(...batchResult.failedIds);
        notes.push(...batchResult.notes.slice(0, 8));
      }
    }

    if (scope === "sco" || scope === "all") {
      const scoResult: ScoSyncSummary = await step.do(
        "sync-sco-fiscal",
        {
          retries: { limit: 2, delay: "10 seconds", backoff: "exponential" },
          timeout: "2 minutes",
        },
        async () => syncScoFiscalUpdates(this.env.CIVIC_DB, fiscalYears)
      );
      scoRowsUpserted += scoResult.rowsUpserted;
      notes.push(...scoResult.notes);
    }

    const finalStatus: "completed" | "partial" | "failed" =
      feedsAttempted > 0 && feedsSucceeded === 0 && scoRowsUpserted === 0
        ? "failed"
        : failedIds.length > 0
          ? "partial"
          : "completed";

    const summary = {
      runId,
      triggerSource,
      scope,
      status: finalStatus,
      todayPt,
      feedsAttempted,
      feedsSucceeded,
      failedIds,
      eventsUpserted,
      agendaItemsUpserted,
      votesUpserted,
      scoRowsUpserted,
      notes: notes.slice(0, 40),
    };

    await step.do("finalize-sync-run", async () => {
      await this.env.CIVIC_DB.prepare(
        `UPDATE civic_sync_runs
         SET status = ?,
             finished_at = strftime('%Y-%m-%dT%H:%M:%SZ','now'),
             feeds_attempted = ?,
             feeds_succeeded = ?,
             events_upserted = ?,
             agenda_items_upserted = ?,
             votes_upserted = ?,
             sco_rows_upserted = ?,
             summary_json = ?
         WHERE id = ?`
      )
        .bind(
          finalStatus,
          feedsAttempted,
          feedsSucceeded,
          eventsUpserted,
          agendaItemsUpserted,
          votesUpserted,
          scoRowsUpserted,
          JSON.stringify(summary),
          runId
        )
        .run();
    });

    return summary;
  }
}
