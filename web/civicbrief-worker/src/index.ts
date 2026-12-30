/**
 * LikuLabs CivicBrief API — Cloudflare Worker Entrypoint
 * Exports:
 *  - default { fetch, scheduled } HTTP + Cron Trigger handler
 *  - CivicSyncWorkflow durable multi-step California official data sync Workflow
 */
import apiWorker, { handleScheduledSync, resolveJurisdictionId, type Env } from "./api.ts";
export { CivicSyncWorkflow } from "./workflow.ts";
export { resolveJurisdictionId };
export type { AuthSessionResponse, AuthUser, CivicSyncParams, Env } from "./api.ts";

export default {
  fetch(request: Request, env: Env, ctx?: ExecutionContext): Promise<Response> {
    return apiWorker.fetch(request, env);
  },

  scheduled(controller: ScheduledController, env: Env, ctx: ExecutionContext): void {
    ctx.waitUntil(handleScheduledSync(controller, env));
  },
};
