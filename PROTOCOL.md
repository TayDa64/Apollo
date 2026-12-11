# MUSE Server Protocol Reference (OSC & JSON-RPC 2.0)

> **Version**: 1 (`SCHEMA_VERSION`)  
> **Last Updated**: Synchronized with `multimodal_gen/server/{config,osc_server,jsonrpc_server,gateway,worker}.py` and `juce/Source/Communication/Messages.h`

This document is the **canonical reference** for communication between the Python backend server (`multimodal_gen/server/`) and desktop/CLI clients (JUCE OSC client and JSON-RPC 2.0 HTTP clients).

---

## OSC Message Format

All OSC messages carry a JSON string payload (except chunked expansion instrument transfers). Each payload includes `schema_version` for compatibility checks.

```
/<address> <json_string>
```

### Schema Version Behavior

| Client Version | Server Version | Behavior |
|----------------|----------------|----------|
| Equal | Equal | ✅ Proceed normally |
| Older | Newer | ⚠️ Server warns, proceeds (backward compatible) |
| Newer | Older | ❌ Server rejects with error code `103` (`SCHEMA_VERSION_MISMATCH`) |

**Implementation**:
- Python: `multimodal_gen/server/osc_server.py` validates `schema_version` in `_validate_schema_version()` across `/generate`, `/analyze`, `/regenerate`, `/fx_chain`, `/controls/set`, and `/controls/clear`.
- JUCE: `juce/Source/Communication/Messages.h` defines `static constexpr int SCHEMA_VERSION = 1;` and `OSCBridge::Listener::onSchemaVersionWarning()`.

---

## OSC Client → Server Messages

### `/generate`
Start a music generation request.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "prompt": "Make a G-Funk beat at 92 BPM in A minor",
  "genre": "g_funk",
  "bpm": 92,
  "key": "A",
  "mode": "minor",
  "duration_bars": 8,
  "duration_seconds": 180.0,
  "explicit_duration": false,
  "vocal_pocket": false,
  "genre_mix": null,
  "num_takes": 1,
  "output_dir": "",
  "soundfont": "",
  "instruments": [],
  "reference_url": "",
  "reference_bpm": 0,
  "reference_key": "",
  "reference_genre": "",
  "score_plan": null,
  "render_audio": true,
  "export_stems": false,
  "export_mpc": false,
  "verbose": false,
  "options": {
    "tension_arc_shape": "linear_build",
    "tension_intensity": 0.8,
    "motif_mode": "auto",
    "num_motifs": 2,
    "preset": "legendary",
    "style_preset": "g_funk_90s",
    "production_preset": "wide_modern",
    "orchestral_stage_preset": "epic",
    "seed": 123
  }
}
```

**Notes:**
- `prompt` is required unless a valid `score_plan` (`score_plan_v1`) supplies the prompt/plan.
- `bars` is accepted as a backward-compatible alias for `duration_bars` (sent by JUCE `GenerationRequest::toJson()`).
- **Slice 5B Duration Precedence (additive on `SCHEMA_VERSION = 1`)**:
  - `duration_seconds` (optional float, top-level and/or in `options["duration_seconds"]`): explicit requested song length in seconds; converted via BPM & meter-aware bar math (`beats_per_bar = num * (4.0 / den)`, `bar_sec = beats_per_bar * (60.0 / bpm)`, phrase-snapped within `[4, 256]`).
  - `explicit_duration` (optional bool, top-level and/or in `options["explicit_duration"]`; alias `options["duration_override_explicit"]`): `true` when the user or prompt explicitly selected a duration/bar count. When `false` and the prompt states an explicit duration (e.g. `"3 min"`, `"2:30"`, `"180s"`), the default `duration_bars = 8` MUST NOT clobber the prompt's computed bar count. `duration_bars <= 0` also indicates `"Auto (Prompt)"`.
  - `vocal_pocket` (optional bool or `VocalPocketConfig` object, top-level and/or in `options["vocal_pocket"]`): when `true` / enabled, applies proactive vocal-ready pocket carving.
  - `genre_mix` (optional `GenreMixRecipeV1` object or JSON string, top-level and/or in `options["genre_mix"]`): `{schema_version: "genre_mix_v1", base_genre, slots?: {rhythm?, harmony?, bass?, lead?, form?, mix_targets?}, blend_weights?: {genre_id: float}, display_name?, mix_id?}` resolved dynamically via `genre_pack_adapter.resolve_genre_or_mix(...)` without mutating source YAML packs.
  - `duration_bars` / `bars`: unclamped to `[4, 256]` (`0` = auto/prompt).
- Server-persisted `/controls/set` overrides are merged beneath per-request `options` (explicit request fields take precedence).

### `/cancel`
Cancel an in-progress generation.

**Payload:**
```json
{
  "schema_version": 1,
  "task_id": "optional-task-id",
  "request_id": "uuid-to-cancel"
}
```

**Notes:**
- May also be sent with no JSON arguments to cancel the active task.
- Server responds with `/status` (`status: "cancelled"`).

### `/regenerate`
Regenerate a specific bar range of the current project (sectional regeneration).

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "start_bar": 4,
  "end_bar": 8,
  "tracks": ["drums", "bass"],
  "seed_strategy": "new",
  "prompt": "optional override prompt",
  "options": {
    "bpm": 92,
    "key": "A",
    "mode": "minor",
    "genre": "g_funk",
    "tension_arc_shape": "linear_build",
    "tension_intensity": 0.8,
    "motif_mode": "auto",
    "num_motifs": 2,
    "preset": "legendary",
    "style_preset": "g_funk_90s",
    "production_preset": "wide_modern",
    "orchestral_stage_preset": "epic",
    "seed": 123
  }
}
```

**Fields:**
| Field | Type | Required | Description |
|-------|------|----------|-------------|
| `start_bar` | int | ✅ | 0-indexed starting bar |
| `end_bar` | int | ✅ | 0-indexed ending bar (exclusive) |
| `tracks` | string[] | ⚪ | Empty = all tracks; otherwise specific track names |
| `seed_strategy` | string | ⚪ | `"new"` for fresh seed, `"derived"` to vary existing |
| `prompt` | string | ⚪ | Optional override prompt for this section |
| `options` | object | ⚪ | Generation context (`bpm`, `key`, `mode`, `genre`, Phase 5.2 controls) |

### `/controls/set`
Persist control overrides on the server. Merged into subsequent `/generate` and `/regenerate` requests.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "overrides": {
    "tension_arc_shape": "linear_build",
    "tension_intensity": 0.8,
    "motif_mode": "on",
    "num_motifs": 2,
    "preset": "legendary",
    "style_preset": "g_funk_90s",
    "production_preset": "wide_modern",
    "orchestral_stage_preset": "epic",
    "duration_bars": 8,
    "seed": 123
  }
}
```

**Response**: `/status` with `status: "controls_updated"`, `request_id`, and `overrides`.

### `/controls/clear`
Clear persisted control overrides.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "keys": ["tension_intensity", "motif_mode"]
}
```

**Notes:**
- If `keys` is omitted or empty, all persisted overrides are cleared.
- **Response**: `/status` with `status: "controls_cleared"`, `request_id`, `cleared`, and `overrides`.

### `/analyze`
Analyze a local audio/MIDI file or reference URL for BPM, key, and musical characteristics.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "path": "/path/to/audio.wav",
  "url": "",
  "verbose": false
}
```

**Notes & Smart Routing Matrix (`OSC /analyze` & JSON-RPC `analyze_reference` parity):**
- Provide either `path` (canonical; `file_path` is accepted as a legacy alias) OR `url`.
- Missing both `path` and `url` emits Error Code `102` (`MISSING_PARAMETER`); a newer `schema_version` emits `103` (`SCHEMA_VERSION_MISMATCH`); a non-existent local `path` emits `500` (`FILE_NOT_FOUND`).

| Input | Installed Optional Deps | Route / Analyzer | Outcome |
|-------|-------------------------|------------------|---------|
| Local MIDI (`.mid`, `.midi`) | Any (`librosa` not required; warns if `mido` absent) | `file_analysis` | `/analyze_result` (`source_kind="file"`, `analyzer="file_analysis"`) |
| Local audio (`.wav`, `.mp3`, `.flac`, etc.) | `librosa` available | `reference_analyzer` | `/analyze_result` (`source_kind="file"`, `analyzer="reference_analyzer"`) |
| Local `.wav` | `librosa` absent | `file_analysis` fallback (stdlib `wave`) | `/analyze_result` (`source_kind="file"`, `analyzer="file_analysis"`, fallback warning in `warnings`) |
| Local non-WAV audio (`.mp3`, `.flac`, `.ogg`, etc.) | `librosa` absent and `soundfile` absent | `file_analysis` fail-fast | `/error` `code=600` (`OPTIONAL_DEPENDENCY_MISSING`, `recoverable=true`, `pip install soundfile`) |
| URL (`http://` / `https://`) | `yt-dlp` and `librosa` available | `reference_analyzer` | `/analyze_result` (`source_kind="url"`, `analyzer="reference_analyzer"`) |
| URL (`http://` / `https://`) | `yt-dlp` or `librosa` absent | `reference_analyzer` fail-fast (checked **before** download) | `/error` `code=600` (`OPTIONAL_DEPENDENCY_MISSING`, `recoverable=true`, `pip install yt-dlp` or `pip install librosa`) |

### `/fx_chain`
Send FX chain configuration for offline render parity.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "fx_chain": {
    "master": [
      {
        "type": "eq",
        "enabled": true,
        "params": {
          "lowGain": 0.0,
          "midGain": 2.5,
          "highGain": -1.0
        }
      }
    ],
    "drums": [],
    "bass": [],
    "melodic": []
  }
}
```

**Response**: `/status` with `status: "fx_chain_updated"`.

### `/instruments`
Request a scan/refresh of available sample instruments.

**Payload:**
```json
{
  "schema_version": 1,
  "paths": ["/path/to/kit1"],
  "cache_dir": "/optional/cache/dir"
}
```

**Response**: `/status` (`status: "scan_started"`) followed asynchronously by `/instruments_loaded`.

### `/genres`
Request the live `GenrePack v1` genre catalog (all 29 built-in packs plus `~/.apollo/genre_packs/` drop-in YAMLs).

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "include_user_dir": true
}
```

**Response**: `/genres_loaded` containing `{"schema_version": 1, "request_id": "", "source": "genre_pack_v1", "count": 29, "genres": {"auto": {...}, "<pack_id>": {"display_name", "color", "family", "bpm_range", "default_bpm", "swing", "hihat_density", "hihat_rolls", "half_time_snare", "meter", "aliases", "source", "instruments", "forbidden"}}}` (consumed directly by JUCE `GenreSelector::loadFromJSON()`).

### `/ping`
Health check heartbeat.

**Payload:**
```json
{
  "schema_version": 1
}
```

**Response**: `/pong`.

### `/shutdown`
Request graceful server shutdown.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string"
}
```

**Response**: `/status` with `status: "shutdown_acknowledged"`, `request_id`, and `timestamp`.

---

## Expansion Management (Client → Server)

### `/expansion/list`
List loaded expansions and categories.
- **Payload**: `{}` (optional `schema_version`)
- **Response**: `/expansion/list_response`

### `/expansion/instruments`
List instruments belonging to an expansion pack.
- **Payload**: `{"expansion_id": "funk_o_rama"}`
- **Response**: `/expansion/instruments_response` (single JSON string if `<= 8000` chars) OR chunked `/expansion/instruments_chunk` messages (`expansion_id, idx, total, chunk`) to avoid UDP datagram truncation (`WinError 10040`).

### `/expansion/resolve`
Resolve an instrument name with intelligent genre-aware matching.
- **Payload**: `{"instrument": "krar", "genre": "eskista"}`
- **Response**: `/expansion/resolve_response`

### `/expansion/import`
Import an expansion pack from disk.
- **Payload**: `{"path": "/path/to/expansion"}`
- **Response**: `/status` (`status: "expansion_imported"`, `path`)

### `/expansion/scan`
Scan a directory for expansion packs.
- **Payload**: `{"directory": "/path/to/expansions"}`
- **Response**: `/status` (`status: "expansion_scan_complete"`, `directory`, `count`)

### `/expansion/enable`
Enable or disable an expansion pack.
- **Payload**: `{"expansion_id": "funk_o_rama", "enabled": true}`
- **Response**: `/status` (`status: "expansion_enable_changed"`, `expansion_id`, `enabled`)

---

## Take Management (Client → Server)

### `/take/select`
Select a specific take for a track during audition.
```json
{
  "request_id": "uuid-string",
  "track": "drums",
  "take_id": "take_001"
}
```
**Response**: `/take/selected`.

### `/take/comp`
Composite takes across bar regions.
```json
{
  "request_id": "uuid-string",
  "track": "drums",
  "regions": [
    {"start_bar": 0, "end_bar": 4, "take_id": "take_001"},
    {"start_bar": 4, "end_bar": 8, "take_id": "take_002"}
  ]
}
```
**Response**: `/status` (`status: "comp_regions_set"`, `request_id`, `track`, `region_count`).

### `/take/render`
Render a specific take or whole-project selected/comp arrangement to WAV audio.
```json
{
  "request_id": "uuid-string",
  "track": "drums",
  "take_id": "take_001",
  "use_comp": false,
  "output_path": "/output/drums_take.wav"
}
```
**Notes:**
- Trackless `{"track": "", "take_id": "", "use_comp": true, "output_path": "/output"}` renders the latest whole-project arrangement using selected/comp tracks.
- **Response**: `/take/rendered` on success, or `/error` on failure.

---

## OSC Server → Client Messages

### `/status`
General status and command acknowledgment updates.

**Payload:**
```json
{
  "schema_version": 1,
  "status": "generating",
  "task_id": "abc12345",
  "request_id": "uuid-string",
  "prompt": "Make a G-Funk beat..."
}
```

**Observed `status` values:**
- `generating`, `regeneration_started`, `cancelled`
- `controls_updated`, `controls_cleared`, `fx_chain_updated`
- `scan_started`, `comp_regions_set`
- `expansion_imported`, `expansion_scan_complete`, `expansion_enable_changed`
- `shutdown_acknowledged`

### `/progress`
Progress updates during generation.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "step": "generating_midi",
  "percent": 0.35,
  "message": "Generating MIDI..."
}
```

### `/complete`
Generation completed successfully (`GenerationResult.to_dict()`).

**Payload:**
```json
{
  "schema_version": 1,
  "task_id": "abc12345",
  "request_id": "uuid-string",
  "success": true,
  "midi_path": "/path/to/output.mid",
  "audio_path": "/path/to/output.wav",
  "stems_path": "",
  "mpc_path": "",
  "render_report_path": "/path/to/output_render_report.json",
  "renderer_path": "fluidsynth",
  "pipeline_stages": {
    "fluidsynth_file_mastering.status": "applied"
  },
  "track_programs": [
    {
      "track_name": "Bass",
      "source_quality": "gm_soundfont_baseline",
      "gm_program_names": ["Electric Bass Pick"],
      "effective_programs": [34],
      "patch_family": "bass"
    }
  ],
  "metadata": {
    "bpm": 92,
    "key": "A",
    "genre": "g_funk",
    "sections": [{"name": "Intro", "bars": 4}]
  },
  "duration": 21.74,
  "samples_generated": 0,
  "instruments_used": [],
  "instrument_patches": [],
  "takes": [],
  "verifier_diagnostic": null,
  "audio_audit": null,
  "error_code": 0,
  "error_message": ""
}
```

**Additive Slice 6.5 `/complete` fields (strictly `SCHEMA_VERSION = 1`):**
- `verifier_diagnostic` (optional object, also mirrored in `metadata`): `VerifierDiagnosticV1` (`apollo_diag_v1`) payload (`schema_version`, `genre_id`, `genre_pack_resolved`, `hard_gate_passed`, `composite_reward`, `hard_gates`, `faults`, `repair_hints`) displayed as a `[Genre OK | Score ...]` / `[Gate Fail | Repair]` badge in the JUCE Agent Rail.
- `audio_audit` (optional object, also mirrored in `metadata`): post-render audio critic audit (`passed`, `target_genre`, `genre_match_score`, `issue_count`, `correction_count`, optional `genre_pack_id`, `mix_audit_passed`, `mix_audit_score`, `production_preset`, `spectral`, `issues`).

### `/error`
Structured error notification.

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "code": 200,
  "message": "Generation failed: Invalid prompt",
  "recoverable": true
}
```

### `/analyze_result`
Analysis completed with unified, JUCE-compatible `analysis` object and routing metadata across all analyzer branches (`file_analysis` MIDI, `file_analysis` audio fallback, and `reference_analyzer` file/URL).

**Payload:**
```json
{
  "schema_version": 1,
  "request_id": "uuid-string",
  "success": true,
  "source_kind": "file",
  "analyzer": "file_analysis",
  "analysis": {
    "bpm": 98.5,
    "bpm_confidence": 0.85,
    "key": "G",
    "mode": "minor",
    "key_confidence": 0.72,
    "estimated_genre": "hip-hop",
    "genre_confidence": 0.68,
    "style_tags": ["punchy"],
    "source_url": "file:///path/to/audio.wav"
  },
  "prompt_hints": "98 BPM hip-hop track in G minor",
  "generation_params": {
    "bpm": 98.5,
    "key": "G",
    "mode": "minor"
  },
  "warnings": []
}
```

**Unified Contract Guarantees (Slice 19A, strictly `SCHEMA_VERSION = 1`):**
- Top-level keys `analyzer` (`"file_analysis"` or `"reference_analyzer"`), `source_kind` (`"file"` or `"url"`), `prompt_hints`, `generation_params`, and `warnings` (array of strings, `[]` when empty) are always emitted on every branch.
- `analysis` always includes canonical JUCE `AnalyzeResult::fromJson` keys (`bpm`, `bpm_confidence`, `key`, `mode`, `key_confidence`, `estimated_genre`, `genre_confidence`, `style_tags`, `source_url`) alongside any native `file_analysis` keys (`bpm_estimate`, `key_estimate`, `mode_estimate`, `detected_genre`, `loudness_rms_db`, etc.) for backward compatibility.
- Strict RFC 8259 JSON serialization (`allow_nan=False`): NumPy scalars/arrays (`np.generic`, `np.ndarray`) are converted to native Python types, non-finite canonical numeric fields default to `0.0`, and non-finite auxiliary floats (`NaN`, `±Inf`) are sanitized to `null`.

### `/pong`
Response to `/ping`.
```json
{
  "schema_version": 1,
  "status": "ok",
  "busy": false,
  "timestamp": 1735689600.0
}
```

### `/instruments_loaded`
Response with scanned sample instruments.
```json
{
  "schema_version": 1,
  "scan_id": "abc12345",
  "success": true,
  "count": 150,
  "categories": ["drums", "bass", "keys", "synths", "strings", "brass", "fx"],
  "sources": {
    "/path/to/instruments": 120
  },
  "instruments": {}
}
```

### Expansion Responses
- `/expansion/list_response`: `{"schema_version": 1, "expansions": [...], "categories": [...]}`
- `/expansion/instruments_response`: JSON array of instrument objects (when `<= 8000` chars)
- `/expansion/instruments_chunk`: 4 OSC arguments `(expansion_id: str, idx: int, total: int, chunk: str)`
- `/expansion/resolve_response`: JSON serialization of `ResolvedInstrument.to_dict()`

### Take Responses
- `/takes/available`: `{"request_id": "...", "tracks": {...}}`
- `/take/selected`: `{"schema_version": 1, "request_id": "...", "track": "...", "take_id": "...", "success": true}`
- `/take/rendered`: `{"schema_version": 1, "request_id": "...", "track": "...", "take_id": "...", "output_path": "...", "success": true}`

### Producer Agent Bridge (Client → Server, additive on `SCHEMA_VERSION = 1`)
- `/agent/chat`: Send conversational turn (`request_id`, `thread_id`, `project_id`, `provider_id`, `agency_mode`: `"ask"|"one_click"|"auto"`, `message`, `active_prompt`, `negative_prompt`, `session_context`, `stream`, `history`). When session context is attached, `session_context` carries an optional Slice 2 `daw_state` snapshot (`bpm`, `key`, `genre`, `bars`, `mastering_preset`, `tracks`: `[{"index", "name", "track_type", "volume", "volume_db", "pan", "stereo_width", "mute", "solo", "midi_channel", "note_count"}]`, `fx_buses`: `[{"bus", "units": [{"type", "display_name", "enabled"}]}]`).
- `/agent/cancel`: Cancel in-flight streaming agent turn (`request_id`)
- `/agent/providers`: Query installed/pluggable local, BYOK HTTP & Universal ACP stdio providers + module manifests
- `/agent/settings/get`: Fetch persistent user settings (skills, knowledgebases, tools, `provider_instances`, ACP hosts, `model_storage`, telemetry opt-in flags)
- `/agent/settings/update`: Patch & persist user settings (supports `upsert_provider_instance`, `remove_provider_instance`, `toggle_provider_instance`, `update_model_storage`, alongside `upsert_acp_host`, `remove_acp_host`, `toggle_acp_host`)
- `/agent/usage/get`: Fetch local per-ACP-host numeric token usage breakdown (zero user content)
- `/agent/usage/reset`: Reset local usage stats (optional `host_id`)
- `/agent/memory/get`: Fetch persistent/progressive memory items & thread summaries
- `/agent/memory/feedback`: Record `remember` | `forget` | `clear` | `accept` | `reject` learning signal
- `/agent/provider/probe`: Live probe of a provider's availability, auth status, and supported auth methods (`{"provider_id": str}`)
- `/agent/provider/login`: Launch or invoke an authentication method for a provider (`{"provider_id": str, "method_id": str}`)
- `/agent/provider/key_set`: Store a BYOK API key in the OS Credential Manager (`{"provider_id": str, "api_key": str}`; never persisted in settings JSON or echoed back; server emits updated `/agent/settings_response` and `/agent/providers_response`)
- `/agent/provider/key_delete`: Delete a stored BYOK API key from the OS Credential Manager (`{"provider_id": str}`; server emits updated `/agent/settings_response` and `/agent/providers_response`)
- `/agent/registry/get`: Query the curated Zed-style BYOK & ACP provider registry (`{}`)
- `/agent/browser/info`: Query local Studio Docs & COOP/COEP isolated Sandbox Host URLs, origin metadata, `unkernel` asset readiness, and default Studio bookmarks (`{}`)

### Producer Agent Bridge Responses (Server → Client)
- `/agent/stream`: Real-time streaming chunks (`seq`, `kind`: `"text"|"thought"|"tool_call"|"tool_update"|"usage"|"done"`, `delta`, `tool_activity`, `usage`, `done`)
- `/agent/reply`: Final structured reply (`reply_text`, `suggested_prompt`, `action_cards`, `tool_activities`, `usage`, `memory_applied`, `status`, plus additive P1 fields: `actual_provider_id`, `actual_model_id`, `fallback_used`, `fallback_reason`, `auth_methods`, plus additive Slice 2 field: `daw_actions` — array of up to 16 validated Tier 1 / Safe Tier 2 DAW actions `{"action_id", "tool_name", "category", "target", "summary", "params"}` executed atomically in one `UndoManager` transaction on JUCE):
  - Transport (`daw_transport_control`): `set_bpm` (`bpm` 40..240), `set_key` (`key`), `set_genre` (`genre`), `set_bars` (`bars` 4..32), `set_mastering_preset` (`preset`)
  - Mixer (`daw_mixer_control`): `set_track_volume` (`track`, `volume_db` -60..6 | `delta_db` -24..12 | `volume` 0..1.5), `set_track_pan` (`track`, `pan` -1..1), `set_track_stereo_width` (`track`, `width` 0..2), `set_track_mute` (`track`, `muted`), `set_track_solo` (`track`, `solo`)
  - FX (`daw_fx_control`): `set_fx_enabled` (`bus`, `fx`, `enabled`), `set_fx_param` (`bus`, `fx`, `param`, `value`)
  - Safe Tier 2 MIDI (`daw_midi_edit`): `transpose_track_notes` (`track`, `semitones` -24..24), `scale_track_velocity` (`track`, `factor` 0.1..2.0 | `delta` -64..64), `quantize_track_notes` (`track`, `grid_beats` 0.0625..2.0, `strength` 0..1)
  - Isolated Wasm Sandbox (Slice 3.5, `sandbox_exec`): `{"title": str, "script": str (1..4000 chars), "timeout_s": int (1..30), "network": "offline"}`. Never mutates `ProjectState` directly; validated by `DawToolExecutor::executeBatch()` (rejecting empty or `>4000` char scripts, clamping `timeout_s` to `1..30`, enforcing `network == "offline"`) and routed by `MainComponent` into `StudioBrowserComponent::runSandboxScript(...)` on the isolated `Sandbox` sub-tab.
  - Slice 5A ScorePlan & RSI Fast-Loop Server Tools (`multimodal_gen/agent_runtime/daw_tools.py`, additive on `SCHEMA_VERSION = 1`):
    - `author_score_plan` (`policy="auto"`): builds and validates a strict `ScorePlanV1` (`score_plan.v1.schema.json`) conditioned by a Tier-1 `GenrePack v1` brief via `genre_pack_adapter`.
    - `verify_score_plan_and_midi` (`policy="auto"`): runs pure-Python deterministic verification (`apollo_colab_kit.verifiers.rewards.evaluate_with_diagnostics()`) and returns a `VerifierDiagnosticV1` (`apollo_diag_v1`) dictionary (`genre_id`, `genre_pack_resolved`, `hard_gate_passed`, `composite_reward`, `hard_gates`, `faults`, `repair_hints`).
    - `regenerate_section` (`policy="one_click"`): delegates bar- and track-scoped surgical repair to `multimodal_gen/server/section_regenerator.py`.
  - Slice 5B Genre Mix & Vocal Overdub Server Tools (`multimodal_gen/agent_runtime/daw_tools.py`, additive on `SCHEMA_VERSION = 1`):
    - `compose_genre_mix` (`policy="auto"`): builds & validates a pure-Python Role-Slot `GenreMixRecipeV1` (`genre_mix_v1`) via `genre_pack_adapter` / `apollo_colab_kit.genre_mix` without mutating source YAML packs, returning merged pack metadata + Tier-1 brief.
    - `orchestrate_vocal_overdub` (`policy="one_click"`): runs the 4-specialist vocal overdub orchestrator (`RhythmGrooveSpecialist`, `HarmonyChordSpecialist`, `VocalPocketSpecialist`, `MixHeadroomCritic`) in either proactive `vocal_ready` mode (`wav_path = null`) or reactive recorded-take analysis mode (`wav_path`), returning `vocal_analysis`, per-specialist rationales, `headroom_score`, `collision_score`, undoable `daw_actions` (`<= 16`), optional `score_plan_patch`, and `section_regenerator_targets`.
  - Additive Slice 5A `/agent/reply` & `/complete` diagnostic field: optional `verifier_diagnostic` (`apollo_diag_v1`) rendered in the JUCE Agent Rail (`PromptPanel`) as a compact badge (`[Genre OK | Score 0.89]`, `[Genre Warn | Score 0.74]`, or `[Gate Fail | Score 0.21]`) with a 1-click `Repair` button whenever `hard_gate_passed == false` or `faults` is non-empty.
  - Destructive ops (`delete_track`, `delete_audio_clip`, etc.) are explicitly rejected on both Python and JUCE sides.
- `/agent/providers_response`: `{"providers": [...], "modules": [...]}` (each provider includes additive P1 fields: `driver_kind`, `provider_preset`, `auth_status`, `requires_api_key`, `has_api_key`, `base_url`, `model_id`, `custom`, `auth_methods`)
- `/agent/settings_response`: Persistent user settings JSON (includes `provider_instances` with zero plaintext secrets)
- `/agent/usage_response`: Per-ACP-host numeric token usage breakdown + telemetry opt-in status
- `/agent/memory_response`: Progressive memory items & thread summaries
- `/agent/provider/probe_response`: Live probe result (`{"provider_id", "driver_kind", "available", "auth_status", "status_detail", "model_id", "auth_methods": [{"id", "name", "description", "kind", "command", "args"}], "latency_ms"}`)
- `/agent/provider/login_response`: Login result (`{"provider_id", "method_id", "status": "launched_terminal"|"authenticated"|"needs_api_key"|"error", "message"}`)
- `/agent/registry_response`: Curated registry catalog (`{"schema_version": 1, "entries": [{"registry_id", "display_name", "driver_kind", "provider_preset", "command", "args", "base_url", "default_model", "auth_hint", "description", "installed"}]}`)
- `/agent/browser/info_response`: Local Studio Browser & Sandbox Host metadata (`{"schema_version": 1, "docs_url": "http://127.0.0.1:<docs_port>/docs", "sandbox_url": "http://127.0.0.1:<sandbox_port>/sandbox", "sandbox_origin": "http://127.0.0.1:<sandbox_port>", "sandbox_dir": "<path>", "unkernel_installed": false, "coop_coep_enabled": true, "bookmarks": [{"label": "YouTube", "url": "https://www.youtube.com"}, ...]}`); supported by `/agent/chunk` reassembly.
- `/agent/chunk`: Automatic UDP-safe chunked framing (`target_address`, `transfer_id`, `chunk_index`, `total_chunks`, `chunk_payload`) when any `/agent/*` JSON response exceeds 6 KB UTF-8

### Isolated `unkernel` Wasm Sandbox Bridge (`ApolloSandboxBridge`, Slice 3.5, `SCHEMA_VERSION = 1`)
Strictly scoped to the COOP/COEP isolated `Sandbox` WebView2 origin (`http://127.0.0.1:<sandbox_port>`). Native integration remains disabled on the general `Web` sub-tab.
- **JS -> C++ Bridge Events**:
  - `sandbox_ready` / `sandbox_ping`: signals isolated bridge readiness (`crossOriginIsolated`, `sharedArrayBuffer`, `jspi`); pings reply via `apollo_sandbox_reply` + `window.ApolloSandboxBridge.onHostReply(...)` with `{"type": "pong", "seq", "nonce", ...}`. On `sandbox_ready`, any queued `run_script` is flushed automatically (unless audio recording is active).
  - `ask_agent`: `{"text": "..."}` (also accepts legacy `prompt` / `message` aliases) -> prefills `PromptPanel` composer with the sandbox reference.
  - `midi_handoff`: `{"path": "...", "filename": "..."}` -> strictly validated by `StudioBrowserComponent::validateSandboxHandoffFile()` (canonical containment inside `<sandbox_dir>/handoff`, rejecting empty paths, `..` traversal, escaping symlinks, non-`.mid`/`.midi` extensions, and missing `MThd` MIDI magic bytes) -> loads into Arranger & Piano Roll.
  - `audio_handoff`: `{"path": "...", "filename": "..."}` -> strictly validated inside `<sandbox_dir>/handoff` (`.wav` extension + `RIFF....WAVE` magic bytes) -> loads into MPC Live Sampler (`MpcSampleChopComponent`).
- **C++ -> JS Host Commands (`apollo_sandbox_command`)**:
  Delivered via BOTH `emitEventIfBrowserIsVisible("apollo_sandbox_command", cmdVar)` AND `evaluateJavascript("window.ApolloSandboxBridge && typeof window.ApolloSandboxBridge.onHostCommand === 'function' && window.ApolloSandboxBridge.onHostCommand(" + json + ");")` with a unique monotonic `nonce`:
  - `{"command": "pause_for_recording", "recording": true|false, "nonce": "apollo-cmd-..."}`: real-time audio recording guardrail triggered by `MainComponent` on audio recording start/count-in and stop so the Wasm VM pauses immediately (0% CPU contention with audio DSP).
  - `{"command": "run_script", "title": "...", "script": "...", "timeout_s": 15, "network": "offline", "nonce": "apollo-cmd-..."}`: executes a validated offline `sandbox_exec` script inside the isolated Wasm VM (queued automatically if sandbox is booting or paused for audio recording).
  - `{"command": "stop", "nonce": "apollo-cmd-..."}` / `{"command": "reset", "nonce": "apollo-cmd-..."}`: halts active execution or resets the sandbox session.

### Intelligence Push Notifications (`/intel/*`)
Server-initiated push notifications emitted by `MusicGenOSCServer.notify_*`:
- `/intel/genre_dna`: `{"genre": "...", "vector": {...}}`
- `/intel/preference`: `{"dimension": "...", "old_value": 0.5, "new_value": 0.65}`
- `/intel/search`: `{"query": "...", "count": 5, "top": [{"name": "...", "score": 0.91}]}`
- `/intel/compressed`: `{"level": "2", "token_budget": 1024}`
- `/intel/fusion`: `{"name": "...", "sources": [...], "distance": "moderate"}`
- `/intel/exploration`: exploration suggestion JSON object

---

## JSON-RPC 2.0 HTTP Protocol & Dual-Protocol Gateway

In addition to OSC, MUSE exposes an HTTP JSON-RPC 2.0 server (`multimodal_gen/server/jsonrpc_server.py`, default `http://127.0.0.1:8765`, backed by `ThreadingHTTPServer`) and a dual-protocol gateway (`multimodal_gen/server/gateway.py`) sharing one `GenerationWorker` with strict task-origin callback isolation so JSON-RPC jobs do not leak unsolicited OSC notifications to JUCE.

### CLI Launch Modes (`python -m multimodal_gen.server`)
- OSC only (default): `python -m multimodal_gen.server --port 9000 --send-port 9001`
- JSON-RPC only: `python -m multimodal_gen.server --jsonrpc --port 8765`
- Dual-protocol Gateway: `python -m multimodal_gen.server --gateway --port 9000 --send-port 9001 --jsonrpc-port 8765`

### Supported JSON-RPC 2.0 Methods
| Method | Description |
|--------|-------------|
| `generate` | Submit async generation job; returns `{task_id, status}` |
| `generate_sync` | Run generation synchronously and return `GenerationResult` dict |
| `produce_sync` | Run full production workflow (optional `score_plan` + critics) synchronously |
| `get_status` | Poll task progress or cached result by `task_id` |
| `cancel` | Cancel active or specific `task_id` |
| `analyze_reference` | Analyze local audio/MIDI path or reference URL |
| `run_critics` | Run symbolic critics on inline feature arrays (`voicings`, `bass_notes`, `kick_ticks`, `tension_curve`, `note_density_per_beat`) OR on an existing `midi_path` |
| `run_critics_midi` | Extract features from a `.mid` file and run symbolic critics |
| `genre_dna_lookup` | Lookup genre DNA vector |
| `genre_blend` | Blend two or more genre DNA vectors |
| `session_state` | Return latest `SessionGraph` state |
| `midi_bridge_status` | Inspect MIDI bridge connectivity |
| `midi_bridge_play` | Stream MIDI file over MIDI bridge |
| `search_assets` / `build_index` | Semantic asset search and embedding index build |
| `get_preferences` / `record_preference` | Read or record user preference signals |
| `analyze_output` | Run post-render audio/MIDI output analysis |
| `rsi/record_feedback` | Record local-only, zero-PII `ProducerFeedbackV1` signal (`schema_version: 1`, `session_id`, `genre_id`, `signal_type`: `"kept"\|"exported"\|"undone"\|"regenerated"\|"take_selected"\|"manual_edit"\|"reference_analysis"`, optional `binary_label`, `dwell_seconds`, `plan_hash`, `chosen_plan_hash`, `rejected_plan_hash`, `verifier_reward`, `provider_tag`, `edit_deltas`, `reference_fingerprint`, plus additive Slice 7 critique fields: `opinion_markdown` (max 2000 chars, PII-sanitized), `highlighted_sections`: `[str]`, `highlighted_bar_ranges`: `[[start_bar, end_bar]]` (1-based inclusive), `highlighted_tracks`: `[str]`) -> `{schema_version: 1, status, recorded, feedback_id, genre_id, signal_type, binary_label, genre_signal_count, genre_session_count, has_opinion_markdown, highlighted_sections, highlighted_bar_ranges, highlighted_tracks}` |
| `rsi/repair_highlighted` | Persist a producer critique (`ProducerFeedbackV1`) and execute targeted critique-guided repair scoped strictly to highlighted sections, bar ranges, and/or tracks (`schema_version: 1`, `genre_id`, optional `binary_label`: `-1\|1`, `opinion_markdown`, `highlighted_sections`: `[str]`, `highlighted_bar_ranges`: `[[start_bar, end_bar]]` (1-based inclusive), `highlighted_tracks`: `[str]`, `score_plan`, `midi_path`, `session_id`, `provider_id`) -> `{schema_version: 1, status, repaired, feedback_id, genre_id, repaired_sections, repaired_bar_ranges, repaired_tracks, applied_changes, daw_actions, regeneration_targets: [{start_bar, end_bar, target_tracks, section, reason}], score_plan_patch, score_plan, diagnostic, summary}` |
| `rsi/list_proposals` | List human-gated GEPA `GenrePack v1` evolution proposals (`schema_version: 1`, optional `genre_id`, `status`: `"pending"\|"approved"\|"rejected"\|"rolled_back"\|"all"`) -> `{schema_version: 1, status, count, proposals: [ProposalCard]}` |
| `rsi/generate_proposals` | Trigger GEPA reflective proposal generation (`schema_version: 1`, optional `genre_id`, `min_signals` default `5`, `min_sessions` default `2`) -> `{schema_version: 1, status, generated_count, proposals: [ProposalCard]}` |
| `rsi/approve_proposal` | Explicit human-gated promotion of a pending proposal (`schema_version: 1`, `proposal_id`; zero silent auto-approval) -> writes immutable semver YAML into `~/.apollo/genre_packs/` with backup history |
| `rsi/reject_proposal` | Mark a pending proposal rejected (`schema_version: 1`, `proposal_id`, optional `reason`) |
| `rsi/rollback_pack` | Roll back a promoted `GenrePack v1` to a prior version (`schema_version: 1`, `genre_id`, optional `target_version`) |
| `rsi/model_status` | Inspect local versioned GGUF checkpoint registry (`schema_version: 1`, optional `registry_path`) -> `{schema_version: 1, status, active_version, active_checkpoint, active_gguf_path, previous_stable_version, previous_stable_checkpoint, checkpoint_count, checkpoints, rolling_failure_rate, watchdog: {window_size, max_failure_rate, turns_recorded, failures_in_window, rolling_failure_rate}, rollback_history}` |
| `rsi/promote_checkpoint` | Atomically promote a verified GGUF checkpoint (`schema_version: 1`, `version` semver, `gguf_path`, `verdict`: passing `PromotionVerdictV1` with `approved: true`, optional `base_model` default `"gemma4"`, `expected_sha256`, `registry_path`) -> verifies file existence & SHA-256, rotates prior active to `previous_stable`, resets 25-turn watchdog |
| `rsi/rollback_checkpoint` | 1-click manual rollback of the active GGUF checkpoint pointer to `previous_stable` (`schema_version: 1`, optional `reason` default `"manual"`, `registry_path`) -> `{schema_version: 1, status, rolled_back, from_version, restored_version, active_gguf_path, reason, trigger, timestamp_utc, audit_event}` |
| `rsi/set_distill_opt_in` | Update strictly opt-in Frontier distillation flag & per-provider ToS allowlist in settings (`schema_version: 1`, optional `rsi_frontier_distill_opt_in`: `bool`, optional `rsi_distill_provider_allowlist`: `{provider_id: bool}`, optional `merge_allowlist`: `bool`) -> `{schema_version: 1, status, updated, rsi_frontier_distill_opt_in, rsi_distill_provider_allowlist, rsi}` |
| `rsi/export_distill_bundle` | Export a Gerstgrasser 3-source distillation bundle (`sft.jsonl`, `dpo.jsonl`, `kto.jsonl`, `grpo_prompts.jsonl`, `rsi_bundle_manifest.json`) via `apollo_colab_kit.distill_export.export_rsi_distill_bundle()` (`schema_version: 1`, optional `output_dir`, `human_anchor_dir`, `frontier_harvest_path`, `studio_feedback_path`, inline `*_records`, `golden_prompts_path`, `strict_leakage_mode`, `base_checkpoint_id`) -> enforces `>=30%` human MIDI anchor floor, `<=50%` opt-in Frontier cap, `<=20%` studio preference cap, `<=10%` self-local cap, `max_synthetic_depth <= 1`, and CI-verified zero golden fixture leakage (`zero_golden_leakage_verified: true`) |
| `genre/list_packs` | List all registered `GenrePack v1` packs (29 built-in + `~/.apollo/genre_packs/` drop-ins) (`schema_version: 1`, optional `include_abstract`: `bool`, `include_user_dir`: `bool`, `search_dirs`: `[str]`) -> `{schema_version: 1, status, source: "genre_pack_v1", count, packs: [{id, display_name, family, bpm_range, default_bpm, swing, hihat_density, hihat_rolls, half_time_snare, meter, aliases, source, version, color, instruments, forbidden}], genres: {auto: {...}, ...}}` |
| `genre/compose_mix` | Compose a transient Role-Slot hybrid `GenrePack v1` from `GenreMixRecipeV1` (`schema_version: 1`, `base_genre`, optional `slots`: `{rhythm, harmony, bass, lead, form, mix_targets}`, optional `blend_weights`: `{genre_id: float}`, optional `display_name`, `mix_id`; alias `tools/compose_genre_mix`) -> `{schema_version: 1, status, tool_name, policy, mix_id, display_name, base_genre, slots, blend_weights, merged_pack, tier1_brief}` |
| `vocal/orchestrate_overdub` | Run 4-specialist Vocal Overdub Orchestrator (`schema_version: 1`, optional `wav_path`, `genre_id`, `bpm`, `time_signature`: `[num, den]`, `total_bars`, `score_plan`, `daw_state`, `vocal_pocket`: `bool \| VocalPocketConfig`; alias `tools/orchestrate_vocal_overdub`) -> `{schema_version: 1, status, tool_name, policy, mode, vocal_analysis, vocal_pocket, specialists, headroom_score, collision_score, daw_actions, score_plan_patch, section_regenerator_targets, summary}` |
| `threads/save` | Atomically persist chat threads to `~/.apollo/agent_threads.json` (`schema_version: 1`, `active_thread_id`, `threads`: `[{thread_id, title, created_at, updated_at, messages: [{role, text, ...}]}]`, optional `storage_path`) -> `{schema_version: 1, status, saved, thread_count, active_thread_id, storage_path, updated_at}` |
| `threads/load` | Load persisted chat threads from `~/.apollo/agent_threads.json` (`schema_version: 1`, optional `storage_path`) -> `{schema_version: 1, status, exists, thread_count, active_thread_id, threads, storage_path, updated_at}` |
| `ping` / `shutdown` | Health check and graceful server shutdown |

### Slice 5A RSI ProposalCard & VerifierDiagnostic Payloads (Additive on `SCHEMA_VERSION = 1`)
- **`ProposalCard`** (returned by `rsi/list_proposals` & `rsi/generate_proposals`, rendered as Human-Gated Diff Cards in the JUCE Agent Rail via `AgentBridgeClient` & `PromptPanel`):
  `{"proposal_id", "genre_id", "base_version", "proposed_version", "status": "pending"|"approved"|"rejected"|"rolled_back", "created_utc", "signal_count", "session_count", "summary", "diff_lines": ["path: before -> after"], "before_fields": {}, "after_fields": {}, "pareto_scores": {"genre_adherence", "producer_keep_rate", "diversity_entropy", "pareto_dominates", "zero_regression"}, "negative_pattern_notes": [], "requires_human_approval": true}`
- **`VerifierDiagnosticV1`** (`apollo_diag_v1`, returned by `verify_score_plan_and_midi` and optionally attached to `/agent/reply` or `/complete` as `verifier_diagnostic`):
  `{"schema_version": "apollo_diag_v1", "genre_id", "genre_pack_resolved", "hard_gate_passed", "composite_reward", "hard_gates": {}, "faults": [{"gate_id", "severity", "message", "bar_indices", "track_role", "suggested_repair_tool", "repair_params"}], "repair_hints": []}`

### Slice 6 Model Registry & Frontier Distillation Payloads (Additive on `SCHEMA_VERSION = 1`)
- **`CheckpointEntry`** (stored atomically in `~/.apollo/models/checkpoints/registry.json` and returned by `rsi/model_status` & `rsi/promote_checkpoint`):
  `{"version", "gguf_path", "sha256", "base_model", "promoted_utc", "verdict_approved", "verdict_summary": {...}, "status": "active"|"previous"|"archived"|"rolled_back"}`. Rolling 25-turn local schema watchdog auto-reverts to `previous_stable` whenever `failures / max(len(window), 25) > 0.02`.
- **`FrontierHarvestRecord`** (strictly opt-in OFF by default, zero-PII, local-only at `~/.apollo/rsi/frontier_harvest.jsonl`, requiring `rsi_frontier_distill_opt_in == true`, explicit provider entry in `rsi_distill_provider_allowlist`, daily RSI budget allowance, `hard_gate_passed == true`, and `composite_reward >= 0.85`):
  `{"schema_version": "apollo_frontier_harvest_v1", "record_id", "harvested_utc", "source": "frontier_teacher", "synthetic_depth": 1, "provider_id", "genre_id", "prompt", "score_plan", "hard_gate_passed": true, "composite_reward", "r_det", "plan_hash", "dedup_key"}`.

### Slice 7 Producer Critique & Highlighted-Section Repair Payloads (Additive on `SCHEMA_VERSION = 1`)
- **`rsi/record_feedback` Additive Critique Fields**:
  - `opinion_markdown` (optional `string`, max 2000 chars): producer's musical Markdown critique; local file paths, emails, and URLs are PII-sanitized before persisting to `~/.apollo/rsi/feedback.jsonl` and surfaced in GEPA proposal summaries / `negative_pattern_notes`.
  - `highlighted_sections` (optional `string[]`, e.g. `["Chorus 1", "Bridge"]`): section labels highlighted by the producer.
  - `highlighted_bar_ranges` (optional `int[2][]`, 1-based inclusive `[start_bar, end_bar]`, e.g. `[[17, 24]]`): bar spans corresponding to the highlighted sections on the Arranger timeline.
  - `highlighted_tracks` (optional `string[]`, e.g. `["lead", "drums"]`): targeted track roles.
- **`rsi/repair_highlighted` Response Contract**:
  - Returns `repaired_sections`, `repaired_bar_ranges` (1-based inclusive), `repaired_tracks`, human-readable `applied_changes`, optional undoable `daw_actions` (executed atomically via `DawToolExecutor`), optional `regeneration_targets` using 0-based exclusive `[start_bar, end_bar)` matching `/regenerate` and `section_regenerator.py`, plus `score_plan_patch`, updated `score_plan`, `diagnostic`, and `summary`.

---

## Error Codes Reference (`multimodal_gen/server/config.py`)

| Code | Name | Description |
|------|------|-------------|
| `100` | `UNKNOWN` | Unclassified server error |
| `101` | `INVALID_MESSAGE` | Malformed JSON or invalid field value |
| `102` | `MISSING_PARAMETER` | Required field omitted |
| `103` | `SCHEMA_VERSION_MISMATCH` | Client `schema_version` is newer than server `SCHEMA_VERSION` |
| `200` | `GENERATION_FAILED` | General generation failure |
| `201` | `GENERATION_TIMEOUT` | Generation exceeded timeout |
| `202` | `GENERATION_CANCELLED` | Generation cancelled by client |
| `203` | `INVALID_PROMPT` | Prompt rejected |
| `300` | `AUDIO_RENDER_FAILED` | Offline audio rendering failed |
| `301` | `SOUNDFONT_NOT_FOUND` | Requested SoundFont does not exist |
| `302` | `FLUIDSYNTH_NOT_AVAILABLE` | FluidSynth executable unavailable |
| `400` | `INSTRUMENTS_NOT_FOUND` | No instruments found |
| `401` | `INSTRUMENT_ANALYSIS_FAILED` | Sample/instrument analysis failed |
| `500` | `FILE_NOT_FOUND` | Referenced file not found on disk |
| `501` | `FILE_WRITE_FAILED` | Failed to write output artifact |
| `502` | `OUTPUT_DIR_NOT_WRITABLE` | Output directory cannot be created or written |
| `600` | `OPTIONAL_DEPENDENCY_MISSING` | Optional library (`librosa`, `yt-dlp`/`yt_dlp`, `soundfile`, `mido`) not installed. Always `recoverable: true`, echoes `request_id`, includes an actionable `pip install <pkg>` hint, and fails fast before any URL download in `ReferenceAnalyzer.analyze_url` |
| `700` | `ANALYZE_FAILED` | Reference/file analysis failed |
| `900` | `SERVER_BUSY` | Server cannot accept new generation request |
| `901` | `WORKER_CRASHED` | Worker thread crashed (non-recoverable) |
| `902` | `SHUTDOWN_IN_PROGRESS` | Server is shutting down (non-recoverable) |

---

## Source Files

- **Python Server Config**: `multimodal_gen/server/config.py`
- **Python OSC Server**: `multimodal_gen/server/osc_server.py`
- **Python JSON-RPC Server**: `multimodal_gen/server/jsonrpc_server.py`
- **Python Dual-Protocol Gateway**: `multimodal_gen/server/gateway.py`
- **Python Worker**: `multimodal_gen/server/worker.py`
- **JUCE Messages**: `juce/Source/Communication/Messages.h`
- **JUCE OSC Bridge**: `juce/Source/Communication/OSCBridge.cpp`
