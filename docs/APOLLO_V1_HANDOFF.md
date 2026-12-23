# Apollo v1.0.0 Master Handoff & Operations Guide

> **Repository**: `c:\dev\apollo` | **Branch**: `main` | **Baseline HEAD**: `f47a492` (`2026-12-23`) | **Publisher**: LikuLabs
> **Purpose**: Single-file onboarding for a fresh chat to **(a)** design and build the permanent `likulabs.com` company hub and **(b)** ship Apollo `v1.0.1` / `v1.1` without regressions.
> **Hygiene**: Non-secret operational IDs only. All secrets live exclusively in Cloudflare Wrangler secrets, local env vars, Stripe Dashboard, or gitignored local files (`packaging/azure_signing_metadata.json`).

---

## 1. Executive Summary & v1.0.0 Launch Status

Apollo v1.0.0 (**Holiday Launch Release**) is live in production on custom `.com` domains with Authenticode-signed Windows binaries, private R2 release distribution, and a live-tested Stripe commercial licensing pipeline.

- **Current Commit**: `f47a492` (`domains: wire apollo.likulabs.com and api.likulabs.com custom domains`), following post-23G launch commits `789868d` (Azure Artifact Signing + manifest stamp) -> `9be465c` (sponsor feed 12.7 GB fix) -> `e46fe1f` (Stripe live catalog) -> `beed28c` (Manage Billing CTA) -> `5a869ad` (`SITE_ORIGIN`) -> `f47a492`.
- **Production E2E Proven**: Real-money `$1.00` Stripe live checkout -> webhook key mint -> desktop activation -> `12.7 GB` R2 Model Pack resumable download -> Stripe Customer Portal (`Manage Billing`) -> `charge.refunded` -> automatic license revocation.

### Verified v1.0.0 Release Artifacts (`web/site/manifest.json`)

| Artifact | Bundle / Scope | Exact Size | SHA-256 | Notes |
|---|---|---|---|---|
| `ApolloSetup-v1.0.0.exe` | Bundle 1 — Apollo Core (`2026-12-21T15:11:32Z`) | `169,975,168` B (`162 MB`); installed `366,540,982` B (`350 MB`, `3,126` files) | `a7fb0cd0ce3199525e9c38d1c3cd98a4a117213126f990074948178ce85bfd7d` | Inno Setup 6 (`PrivilegesRequired=lowest`, Python `3.13.3` embeddable + FluidSynth + `FluidR3_GM.sf2`). `Apollo.exe` (`15,824,656` B) & installer Authenticode `Valid` (Azure Artifact Signing, publisher `Eshetie Liku`). |
| `Apollo-Offline-Models-v1.0.0.zip` | Bundle 2 — Offline AI Model Pack (`2026-12-18T22:04:54Z`) | `13,597,961,601` B (`12.7 GB`; `20 GB` free SSD recommended) | `34b8b7194941b99654728a200b326923db29736c46bf3827ec626b2d30ba7348` | ZIP64 store-only archive (`15` files, `13,611,088,291` B uncompressed): `ace-step-v1` (14 files, `8,275,795,939` B) + `gemma-4-E4B-it.Q4_K_M.gguf` (`5,335,292,352` B, SHA-256 `66f17c1203919697fa7a41ae769ab93d5447efd7ea720dec3f5f7f52b3329481`). Extracts to `~/.apollo/models`. |

### v1.0.0 Engineering Milestones (Slices 16–23G)

| Slices | Key Commits | Shipped Capabilities |
|---|---|---|
| **16–16.2** | `067fc31`, `8f41110`, `077e0bc` | Auto GPU stem server lifecycle (`stem_server_manager.py`, 420s idle VRAM offload), `AudioStemInspector`, Live-13 FX rack, `ApolloSynthInspector`, pop-out Stem Studio, Windows PID/port guards. |
| **17** | `50cef4a` | Crash hardening, zero-copy stem-to-16-pads with zero-pop loops, ACE-Step role adherence (`ROLE_ADHERENCE_VERSION = "17C"`). |
| **18–18.2** | `5c4a66e`, `e3882e3`, `c85b2ad` | Per-track 16-pad kits, Arranger R/OVR + keyboard/10-key capture, 2-line Piano Roll hold-keys, YouTube loopback capture, single-clock BPM unification, varispeed ruler lock, 1-based bars. |
| **19–20** | `4bb7b15`, `f823106` | Arrange MIDI Clip regions, smart `/analyze` + Error `600` (`OPTIONAL_DEPENDENCY_MISSING`), Demucs `htdemucs_6s` bleed strip, Pro Studio Mixer (dB faders, Aux Sends), `ScorePlanV1` 6-genre authenticity. |
| **21–21.3** | `841db6e`, `82eb46d`, `0094fc3`, `af50095` | `FluidR3_GM` Live Mix realism, Timpani GM47 parity, click-free EOS/stop, Loop Stem Arrange sync, `CREATE_NO_WINDOW` subprocesses, exact `ChatMessageCard` layout, Regen Revert, acoustic brass. |
| **22–22.4** | `e6cec43`, `ddca4a6`, `bd335a4`, `5e8ad60`, `87e6790` | 3x3 Apollo icon, Agentic Refine Stem, `sponsor_feed_v1` & `entitlement_v1`, zero-pop Live Mix SSOT smoothers, `prompt_only` stem default, 40x faster post-render audit, GM acoustic drum preservation, GPU tree-stop, 1 GB gateway RAM trim. |
| **23–23G + P4** | `958646c`, `077622e`, `9a7fb51`, `2813791`, `f314c96`, `48e17b8` | Windows Core installer (`162 MB`) & Model Pack (`12.7 GB`), Cloudflare Stripe/License Worker + private R2 + SHA-256 auto-updater, 8-chapter visual docs hub (7 high-DPI screenshots), laptop nav shortcuts, trademark-safe 16-pad naming (`Sample Pad Track`, `16-Pad Live Sampler`), Azure Artifact Signing hooks. |

---

## 2. Live Domains, Routing & Cloud/VPS Separation (`likulabs.com` vs `likulabs.cloud`)

| Host / Origin | Role | Hosting / Routing | Status & Compatibility Rule |
|---|---|---|---|
| `likulabs.com`, `www.likulabs.com` | **Temporary** holiday redirect -> permanent company hub target | Cloudflare Redirect Rule (`302 Found`) -> `https://apollo.likulabs.com/` | Verified `302`. Replace redirect rule with the permanent `likulabs.com` hub once ready. |
| `apollo.likulabs.com` | Primary Apollo marketing, docs, support & post-checkout portal | Cloudflare Pages project `likulabs-apollo` | Verified `200 OK`. Canonical `SITE_ORIGIN` in `web/worker/wrangler.jsonc`. |
| `api.likulabs.com` | Primary production licensing, Stripe & R2 download API | Cloudflare Worker `apollo-license-api` (`custom_domain: true`) | Verified `200 OK` (`/health`, `/v1/manifest`, `HEAD /v1/downloads/core`). |
| `apollo.likulabs.cloud`, `likulabs-apollo.pages.dev` | Backward-compatible web origins | Cloudflare Pages `likulabs-apollo` | Verified `200 OK`. Listed in `ALLOWED_ORIGINS` and `web/worker/src/stripe.ts` `isSafeReturnUrl`. |
| `apollo-license-api.liku408.workers.dev` | Backward-compatible API origin | Cloudflare Worker `apollo-license-api` | Verified `200 OK`. **Must stay live** — baked as default fallback in v1.0.0 `LicenseManager.h`, `UpdateManager.h`, `manifest.json`, and `web/site/app.js`. |
| `likulabs.cloud` | Self-hosted VPS / Dokploy infrastructure | Independent VPS (`179.236.253.63`, Cloudflare-proxied A records) | **Strictly isolated** from Apollo. Apollo's web, licensing, Stripe, and R2 distribution run 100% on serverless Cloudflare with zero VPS dependency. |

> **Architectural Boundary**: Keep `likulabs.com` (public brand hub + product subdomains like `apollo.likulabs.com`, `api.likulabs.com`) on serverless Cloudflare Pages/Workers/R2. Keep `likulabs.cloud` reserved for independent self-hosted VPS/Dokploy workloads.

---

## 3. Codebase Architecture, Protected Monoliths & Contracts

| Subsystem | Key Paths | Responsibilities & Boundaries |
|---|---|---|
| **JUCE Desktop DAW** (C++17, `.mmg`) | `juce/CMakeLists.txt`, `juce/Source/{Application,Audio,Communication,Project,UI}/` | Target `MultimodalMusicGen` (`PRODUCT_NAME "Apollo"`). `AudioEngine` (Live Mix SSOT, `FluidR3_GM` SF2, SFZ, VST3 host, `ApolloAnalogSynth` 5-engine DSP, `MpcPadSampler` 16-pad sampler, Live-13 FX, WASAPI loopback). `DawToolExecutor` (atomic `UndoManager` batches, `<=16` Tier 1/Safe Tier 2 ops). `LicenseManager.h`, `UpdateManager.h`, `SponsorFeedTypes.h` (`entitlement_v1`, `sponsor_feed_v1`). `StudioBrowserComponent` (WebView2 + COOP/COEP `ApolloSandboxBridge`). 12 standalone `Apollo*Tests` console targets. |
| **Python Engine & Server** | `multimodal_gen/server/`, `multimodal_gen/agent_runtime/`, `configs/genre_packs/` | `gateway.py` bridges OSC (`9000/9001`) + HTTP JSON-RPC 2.0 (`8765`) with task-origin isolation (`config.py` error codes `100`–`902`). Synchronized with `PROTOCOL.md` (`SCHEMA_VERSION = 1`) & `juce/Source/Communication/Messages.h`. `agent_runtime/` provides universal ACP stdio, BYOK HTTP, OS Credential Manager (`secrets.py`), `vocal_orchestrator.py`, `rsi_fast_loop.py`, `gepa_evolver.py`, `frontier_harvester.py`. `configs/genre_packs/` holds 30 genre YAMLs + 7 base + 4 mixins (+ `~/.apollo/genre_packs/` drop-ins). |
| **Neural Runtime (Gemma 4 + ACE-Step)** | `multimodal_gen/synthesizers/{neural_runtime,neural_stem,stem_server_manager}.py`, `multimodal_gen/server/neural_planner.py`, `notebooks/apollo_slice12_ace_step_colab.py` | **Gemma 4**: frozen Pydantic v2 `neural_io_v1` (`extra="forbid"`), lazy `llama-server.exe` over `gemma-4-E4B-it.Q4_K_M.gguf` with deterministic fallback. **ACE-Step v1**: `neural_stem_v1` (zero heavy deps; backends `disabled`, `local_gpu_http`, `colab_tunnel`, `byok_cloud_api`, `callback`) + stdlib `stem_server_manager.py` (`127.0.0.1:8790`, reuse-first `/health`, lockfile, `CREATE_NO_WINDOW`, 420s idle VRAM offload, process-tree stop). |
| **Pure-Python Training Kit** | `packages/apollo_colab_kit/` (`pyproject.toml`, `tests/test_zero_heavy_deps.py`) | Standalone `apollo-colab-kit` v0.1.0 (`pydantic>=2`, `mido>=1.3`, `PyYAML>=6` **only**). **Never** imports `multimodal_gen` at import time; zero JUCE/FluidSynth/`pygame`/`librosa`/`numba`/`llvmlite`/`scipy`/`numpy`/`soundfile`/`torch` in `schemas`, `verifiers`, or `prompt_sweep`. Supplies GRPO verifiers, `prompt_sweep`, `dataset_export`, `distill_export` (Gerstgrasser 3-source ratios + zero golden leakage), `eval_gate`. |
| **Web, Licensing & Packaging** | `web/site/`, `web/worker/`, `packaging/`, `scripts/` | Static Pages site (`index.html`, `app.js`, `docs.html` [8 chapters, 7 PNGs in `web/site/assets/docs/`], `manifest.json`, `assets/sponsor_feed_v1.json`). Zero-dep TypeScript Worker (`web/worker/src/{index,stripe,license,crypto}.ts`). Inno Setup `packaging/apollo_core.iss`, Azure signing template `packaging/azure_signing_metadata.example.json`, build/upload/capture scripts in `scripts/`. |

### Protected Monoliths (Gate Clearance Required)

Do **not** refactor or broadly edit these five files unless baseline pytest + `packages/apollo_colab_kit/tests` are green and the task explicitly authorizes it (per `AGENTS.md`):
1. `multimodal_gen/midi_generator.py`
2. `multimodal_gen/audio_renderer.py`
3. `multimodal_gen/assets_gen.py`
4. `main.py`
5. `juce/Source/MainComponent.cpp`

### Frozen Schemas & Repository Hygiene

- **Frozen v1 Schemas (`docs/muse-specs/schemas/`)**: `score_plan.v1.schema.json`, `neural_runtime.v1.schema.json`, `neural_stem.v1.schema.json`, `genre_pack.v1.schema.json`, `custom_motifs.v1.schema.json`, `synth_macros.v1.schema.json`. Evolve via `v2`, never break `v1`.
- **Protected Fixtures**: `tests/fixtures/golden_prompts.json` stays Git-tracked and must **never** leak into synthetic training shards.
- **Gitignored Local State**: `.github/state/*.json`, `output/`, and `packaging/azure_signing_metadata.json`.

---

## 4. Live Infrastructure & Commercial Stack (Non-Secret IDs Only)

### Cloudflare Resources (`web/worker/wrangler.jsonc`)

| Resource | Binding / Name | Non-Secret ID / Config |
|---|---|---|
| Account | Cloudflare Account | `0432c91c8a84c15d48ae6cecb37b00ca` |
| Pages Project | `likulabs-apollo` | Serves `web/site/` on `apollo.likulabs.com`, `apollo.likulabs.cloud`, `likulabs-apollo.pages.dev` |
| Worker | `apollo-license-api` | `web/worker/src/index.ts`, custom domain `api.likulabs.com` + `workers.dev` fallback |
| Private R2 Bucket | `APOLLO_DOWNLOADS` -> `apollo-downloads` | No public URL. Keys: `ApolloSetup-v1.0.0.exe`, `Apollo-Offline-Models-v1.0.0.zip`, `manifest.json`, `model_pack_manifest.json`, `sponsor_feed_v1.json`. Core via `/v1/downloads/core`; Bundle 2 license-gated with RFC 9110 `Range` 206 streaming via `/v1/downloads/model-pack`. |
| KV Namespace | `APOLLO_LICENSES` | `bf057c854c194d1897bdf0eb9c9d2713` (prefixes: `lic:`, `sess:`, `sub:`, `pi:`, `cust:`, `evt:` [90d TTL], `waitlist:<tier>:<email>`) |
| Worker Routes | `web/worker/src/index.ts` | `GET/HEAD /health`, `POST /v1/checkout/session`, `GET /v1/checkout/result`, `POST /webhooks/stripe`, `POST /v1/billing/portal`, `POST /v1/license/{activate,verify,deactivate}`, `POST /v1/waitlist` (`studio`\|`developer`), `GET/HEAD /v1/manifest`, `GET/HEAD /v1/downloads/{core,model-pack}`, `GET /v1/sponsor-feed` |
| Worker Secrets | Configured via `wrangler secret put` | `STRIPE_SECRET_KEY`, `STRIPE_WEBHOOK_SECRET`, `LICENSE_SIGNING_SECRET` *(never committed)* |

### Live Stripe Production Catalog & Licensing (`web/worker/src/{stripe,license}.ts`)

| Setting / Plan | Type / Price | Non-Secret ID / Value |
|---|---|---|
| `ENVIRONMENT` / `ENABLE_AUTOMATIC_TAX` | Production mode / Tax toggle | `"production"` / `"false"` |
| `STRIPE_PRODUCT_ID` | Apollo Pro / Founder Product | `prod_VqwLghwO6BIqIe` |
| `STRIPE_PRICE_PRO_MONTHLY` | `$9/mo` subscription (`APOLLO-PRO-...`) | `price_1UpESiRi1Ut8a9igTmhvv52C` |
| `STRIPE_PRICE_PRO_ANNUAL` | `$79/yr` subscription (`APOLLO-PRO-...`) | `price_1UpETHRi1Ut8a9igHKKd4a7x` |
| `STRIPE_PRICE_FOUNDER_LIFETIME` | `$99` one-time (`APOLLO-FND-...`, `lifetime_v1`, `excludes_api_credits: true`, `customer_creation=always`) | `price_1UpETVRi1Ut8a9igxjkITnhX` |
| Webhook & Portal | `https://api.likulabs.com/webhooks/stripe` & `POST /v1/billing/portal` | HMAC-SHA256 `<=300s` replay guard + 90d KV `evt:` dedup. Events: `checkout.session.completed`, `customer.subscription.updated`, `invoice.paid`, `customer.subscription.deleted`, `charge.refunded`. Dashboard webhook/portal IDs stay in Stripe Dashboard. |
| License Mechanics | 60-bit Crockford Base32 (`APOLLO-{PRO\|FND\|STD}-XXXX-XXXX-XXXX`) | Max `3` Windows PCs (`409 device_limit_reached`), `30`-day HMAC-SHA256 offline `entitlement_v1` token (`~/.apollo/license_token.json`). |

### Microsoft Azure Artifact Signing (`packaging/azure_signing_metadata.example.json`)

| Parameter | Value |
|---|---|
| Resource Group / Region | `rg-apollo-signing` / `westus2` |
| Signing Endpoint | `https://wus2.codesigning.azure.net/` |
| Code Signing Account / Profile | `likulabs-apollo-sign` / `apollo-windows-public` *(public profile; zero street address)* |
| RFC 3161 Timestamp Server | `http://timestamp.acs.microsoft.com` (SHA-256) |
| Local Config & Automation | Gitignored `packaging/azure_signing_metadata.json`; `scripts/build_windows_installer.ps1` auto-discovers Windows Kits 10 x64 `signtool.exe` + `Azure.CodeSigning.Dlib.dll`, signs `Apollo.exe` + `ApolloSetup-v<ver>.exe`, and asserts `Get-AuthenticodeSignature` `Status == Valid`. |

### Brand, Email Routing & Socials

- **Brand Identity**: **LikuLabs** — Option-B 3x3 outlined equalizer mark (`web/site/assets/apollo-logo.svg`, `juce/Resources/Apollo.ico`).
- **Email Routing**: Cloudflare Email Routing active on both `likulabs.com` and `likulabs.cloud` (`route1/2/3.mx.cloudflare.net`), forwarding to `likulabs.hq@gmail.com`. Current public site/EULA support address is `support@likulabs.cloud` (alias/migrate to `support@likulabs.com` with the hub launch).
- **Social Handles**: YouTube & X `@likulabs`.

---

## 5. Canonical Dev, Test, Build, Sign & Release Runbook

### Daily Dev, Test & Preflight Commands (Always Use Repo `.venv`, Python 3.13)

```powershell
# Python full suite (151 tests/ + 10 apollo_colab_kit/tests/)
.venv/Scripts/python.exe -m pytest tests packages/apollo_colab_kit/tests --tb=short -q

# Pyright typecheck (pyrightconfig.json, Python 3.13)
.venv/Scripts/pyright.exe

# FluidSynth preflight
.venv/Scripts/python.exe scripts/fluidsynth_env_proof.py --check-only

# Web site, Worker, and Packaging verification gates
node --test web/site/test_site.mjs
node --experimental-strip-types --no-warnings=ExperimentalWarning --test web/worker/test/worker.test.mjs
npm --prefix web/worker run typecheck  # requires `npm --prefix web/worker install` first on a clean clone
.venv/Scripts/python.exe -m pytest tests/test_slice23a_packaging.py -q

# JUCE CMake configure & Release build (12 Apollo*Tests.exe targets run directly from juce/build/)
node scripts/cmake.js -S juce -B juce/build
node scripts/cmake.js --build juce/build --config Release
```

### Copy-Pasteable `v1.0.x` Build -> Sign -> R2 -> Deploy Release Runbook

```powershell
# 1. Build Release JUCE desktop binary
node scripts/cmake.js -S juce -B juce/build && node scripts/cmake.js --build juce/build --config Release

# 2. Authenticate Azure & build + Authenticode-sign ApolloSetup-v1.0.x.exe (requires gitignored packaging/azure_signing_metadata.json)
az login
pwsh -File scripts/build_windows_installer.ps1 -Version 1.0.x

# 3. (Only if offline models changed) Rebuild Bundle 2 ZIP64 archive
# pwsh -File scripts/build_model_pack.ps1 -Version 1.0.x

# 4. Update web/site/manifest.json (version, latest_version, released_at, size_bytes, installed_size_bytes, sha256
#    from dist/release/release_manifest.json) plus web/site/test_site.mjs & web/site/docs.html.
#    (Optional if UI changed) Refresh all 7 high-DPI docs screenshots:
# .venv/Scripts/python.exe scripts/capture_docs_screenshots.py --capture-all

# 5. Re-run release gates
node --test web/site/test_site.mjs
node --experimental-strip-types --no-warnings=ExperimentalWarning --test web/worker/test/worker.test.mjs
npm --prefix web/worker run typecheck  # requires `npm --prefix web/worker install` first on a clean clone
.venv/Scripts/python.exe -m pytest tests/test_slice23a_packaging.py -q

# 6. Upload artifacts to private R2 bucket `apollo-downloads` (set R2_ACCESS_KEY_ID & R2_SECRET_ACCESS_KEY in shell env first)
.venv/Scripts/python.exe scripts/upload_r2_release.py dist/release/ApolloSetup-v1.0.x.exe web/site/manifest.json=manifest.json
# Add `dist/release/Apollo-Offline-Models-v1.0.x.zip dist/release/model_pack_manifest.json=model_pack_manifest.json` if Bundle 2 changed,
# or `web/site/assets/sponsor_feed_v1.json=sponsor_feed_v1.json` if the sponsor feed changed.

# 7. Deploy Cloudflare Worker (if web/worker/ changed) and Cloudflare Pages (`likulabs-apollo`)
cd web/worker && npx wrangler deploy && cd ../..
npx wrangler pages deploy web/site --project-name=likulabs-apollo

# 8. Live production smoke checks
curl.exe -s https://api.likulabs.com/health
curl.exe -sI https://api.likulabs.com/v1/manifest
curl.exe -sI https://api.likulabs.com/v1/downloads/core
curl.exe -sI https://apollo.likulabs.com/
```

---

## 6. Post-Launch Roadmap

### Track A — Permanent `likulabs.com` Company Hub
1. **Replace Temporary Holiday Redirect**: Remove the Cloudflare `302` redirect on `likulabs.com` / `www.likulabs.com` -> `apollo.likulabs.com` and deploy the permanent **LikuLabs** company hub on Cloudflare Pages (strictly isolated from `likulabs.cloud` VPS).
2. **Brand & Portfolio Architecture**: Showcase LikuLabs studio identity (3x3 equalizer mark), Apollo flagship card linking to `https://apollo.likulabs.com`, upcoming tools/SDK roadmap, press/contact links (`@likulabs` YouTube/X), and legal hub.
3. **Domain & Email Cutover**: Alias/migrate public support contact from `support@likulabs.cloud` to `support@likulabs.com`; cut over default URLs in `web/site/app.js`, `web/site/manifest.json`, and `packaging/apollo_core.iss` from `workers.dev`/`likulabs.cloud`/`pages.dev` to `api.likulabs.com` & `apollo.likulabs.com` while keeping legacy hosts live for v1.0.0 desktop clients.

### Track B — Apollo `v1.0.1` Patch Backlog
- **Docs Byte-Count Sync**: Update `web/site/docs.html` lines 168–169 / 190 prose from pre-signing `169,947,640` / `366,525,350` B to signed `169,975,168` / `366,540,982` B.
- **Live Mix vs Master WAV Drum-Kit Parity**: Extend `shouldPreserveGmSoundFontOverAutoExpansion` in `juce/Source/Audio/AudioEngine.cpp` so beat genres (`trap`, `hip_hop`, `boom_bap`, `lofi`) have deterministic Live Mix vs offline WAV parity instead of unpinned auto-expansion routing.
- **Web & Test Hygiene**: Remove stale sandbox fallback IDs in `web/site/app.js` once custom domain cutover is complete; register the 12 `Apollo*Tests` executables with CTest (`add_test()`) in `juce/CMakeLists.txt`.

### Track C — Apollo `v1.1` / `v2` Expansion Backlog
- **Single-Instrument Neural Stem Purity**: Improve solo-stem isolation beyond `prompt_only` + `htdemucs_6s` bleed stripping (`notebooks/apollo_slice12_ace_step_colab.py`) via cleaner solo-stem conditioning/LoRA or dedicated separation.
- **Apollo Studio (`$24/mo` — Pooled Cloud API Credits)**: Implement metered credit ledger & multi-provider proxy gateway (OpenAI, Anthropic, xAI, Google) backing existing `SponsorFeedTypes.h` (`PlanTier::Studio`, `creditsBalanceMicroUsd`, `monthlyGrantMicroUsd`) and waitlist.
- **Bundle 3 — Apollo Developer / Pro SDK**: Package `apollo-colab-kit` SFT/GRPO verifiers, headless JSON-RPC/OSC/ACP/MCP automation CLI/SDK, and `.xpm`/SoundFont toolkit.
- **v2 Neural Roadmap (`docs/APOLLO_V2_HANDOFF_PLAN.md`)**: Deeper `ScorePlanV1` binding (`chord_map`, `tracks`, `cue_points`, `InstrumentPatchV1`) and optional Gemma 4 12B / 26B-A4B MoE training via `apollo-colab-kit` + Gerstgrasser 3-source distillation.

---

## 7. Ready-to-Paste New Chat Kickoff Prompt

```markdown
You are continuing work on **LikuLabs / Apollo** in `c:\dev\apollo` (branch `main`, post-v1.0.0 launch baseline `f47a492`).

Before planning or editing anything:
1. Read `AGENTS.md` and `docs/APOLLO_V1_HANDOFF.md` in full.
2. Follow all repository guardrails strictly:
   - Never refactor the 5 Protected Monoliths (`multimodal_gen/midi_generator.py`, `multimodal_gen/audio_renderer.py`, `multimodal_gen/assets_gen.py`, `main.py`, `juce/Source/MainComponent.cpp`) without baseline tests green and explicit approval.
   - Preserve `packages/apollo_colab_kit/` pure-Python zero-heavy-dep boundary, frozen `v1` schemas in `docs/muse-specs/schemas/`, and `PROTOCOL.md` (`SCHEMA_VERSION = 1`).
   - Keep Apollo + `likulabs.com` 100% on serverless Cloudflare (Pages/Workers/R2/KV) — never couple them to the separate `likulabs.cloud` VPS/Dokploy host.
   - Keep `apollo-license-api.liku408.workers.dev` and `apollo.likulabs.cloud` backward-compatible for v1.0.0 installs.
   - Use `.venv/Scripts/python.exe` (Python 3.13) for pytest/pyright and never commit secrets or personal addresses.

Live production context:
- `likulabs.com` currently 302-redirects to `https://apollo.likulabs.com` (temporary holiday launch rule).
- `https://apollo.likulabs.com` (Cloudflare Pages `likulabs-apollo`) and `https://api.likulabs.com` (Cloudflare Worker `apollo-license-api` + private R2 `apollo-downloads` + Stripe live catalog) are live and verified end-to-end.

My goal for this session is:
- [ ] **Track A**: Design & build the permanent `likulabs.com` company hub (and replace the temporary holiday 302 redirect)
- [ ] **Track B**: Ship Apollo `v1.0.1` patch (docs byte-count sync, beat-genre drum parity, custom-domain URL cutover, CTest registration)
- [ ] **Track C**: Build Apollo `v1.1` features (solo-stem purity, Apollo Studio pooled credits, or Bundle 3 Developer SDK)

Confirm you have read both files, summarize the exact scope and verification commands for my selected track, and propose the first surgical step.
```
