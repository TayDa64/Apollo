"""
Slice 2 DAW Direct Tool Executor — Python schema, validation, prompt formatting,
LLM response extraction, and deterministic offline studio-command parsing.

Frozen Cross-Worker Wire Contract (`SCHEMA_VERSION = 1`):
- Incoming: optional `session_context.daw_state` dict
- Outgoing: additive `AgentTurnResponse.daw_actions` list (max 16 validated actions)
  and `AgentActionCard(action_type="apply_daw_actions", undoable=True)`
- Strict Tier 1 + Safe Tier 2 allowlist ONLY (15 tools); destructive operations
  (e.g. `delete_track`, `delete_audio_clip`) are unconditionally rejected.
"""

from __future__ import annotations

from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple, Union

from .contracts import AgencyMode, AgentActionCard, ToolActivityEvent
from .settings import AgentSettingsStore


MAX_DAW_ACTIONS_PER_TURN = 16
SANDBOX_EXEC_MAX_SCRIPT_CHARS = 4000
SANDBOX_EXEC_MIN_TIMEOUT_S = 1
SANDBOX_EXEC_MAX_TIMEOUT_S = 30
SANDBOX_EXEC_DEFAULT_TIMEOUT_S = 15

SERVER_SCORE_PLAN_TOOLS = frozenset({
    "author_score_plan",
    "verify_score_plan_and_midi",
    "regenerate_section",
})

SERVER_SLICE5B_TOOLS = frozenset({
    "compose_genre_mix",
    "orchestrate_vocal_overdub",
})

SERVER_BRIDGE_TOOLS = SERVER_SCORE_PLAN_TOOLS | SERVER_SLICE5B_TOOLS


@dataclass(frozen=True)
class DawToolSpec:
    tool_name: str
    category: str  # "transport" | "mixer" | "fx" | "midi" | "sandbox" | "score_plan" | "genre_mix" | "vocal_orchestration"
    permission_tool_id: str  # "daw_transport_control" | ... | "compose_genre_mix" | "orchestrate_vocal_overdub"
    description: str
    policy: str = "one_click"  # "auto" | "one_click" | "ask"


DAW_TOOL_SPECS: Dict[str, DawToolSpec] = {
    # Transport / Global
    "set_bpm": DawToolSpec("set_bpm", "transport", "daw_transport_control", "Set project tempo (40..240 BPM)"),
    "set_key": DawToolSpec("set_key", "transport", "daw_transport_control", "Set musical key (e.g. A minor)"),
    "set_genre": DawToolSpec("set_genre", "transport", "daw_transport_control", "Set project genre"),
    "set_bars": DawToolSpec("set_bars", "transport", "daw_transport_control", "Set arrangement length (4..32 bars)"),
    "set_mastering_preset": DawToolSpec(
        "set_mastering_preset", "transport", "daw_transport_control", "Select mastering suite preset"
    ),
    # Mixer
    "set_track_volume": DawToolSpec(
        "set_track_volume", "mixer", "daw_mixer_control", "Set or offset track volume (volume_db / delta_db / volume)"
    ),
    "set_track_pan": DawToolSpec("set_track_pan", "mixer", "daw_mixer_control", "Set track stereo pan (-1.0..1.0)"),
    "set_track_stereo_width": DawToolSpec(
        "set_track_stereo_width", "mixer", "daw_mixer_control", "Set track stereo width (0.0..2.0)"
    ),
    "set_track_mute": DawToolSpec("set_track_mute", "mixer", "daw_mixer_control", "Mute or unmute a track"),
    "set_track_solo": DawToolSpec("set_track_solo", "mixer", "daw_mixer_control", "Solo or unsolo a track"),
    # FX
    "set_fx_enabled": DawToolSpec("set_fx_enabled", "fx", "daw_fx_control", "Enable or bypass an FX unit on a bus"),
    "set_fx_param": DawToolSpec("set_fx_param", "fx", "daw_fx_control", "Adjust a parameter on a bus FX unit"),
    # Safe Tier 2 MIDI
    "transpose_track_notes": DawToolSpec(
        "transpose_track_notes", "midi", "daw_midi_edit", "Transpose track MIDI notes (-24..24 semitones)"
    ),
    "scale_track_velocity": DawToolSpec(
        "scale_track_velocity", "midi", "daw_midi_edit", "Scale or offset track MIDI note velocities"
    ),
    "quantize_track_notes": DawToolSpec(
        "quantize_track_notes", "midi", "daw_midi_edit", "Quantize track MIDI notes to a beat grid"
    ),
    # Grand Hybrid Instrument Configurator (.apollo_inst)
    "create_hybrid_instrument": DawToolSpec(
        "create_hybrid_instrument",
        "instrument",
        "daw_mixer_control",
        "Create a custom multi-layer .apollo_inst hybrid instrument with articulation & body resonator and optionally assign it to a track",
    ),
    "tweak_hybrid_instrument": DawToolSpec(
        "tweak_hybrid_instrument",
        "instrument",
        "daw_mixer_control",
        "Tweak articulation (legato/vibrato/release noise/round-robin), body resonator, or layers on a track's hybrid instrument",
    ),
    "assign_hybrid_instrument": DawToolSpec(
        "assign_hybrid_instrument",
        "instrument",
        "daw_mixer_control",
        "Assign a built-in hybrid:* or user_inst:* .apollo_inst instrument to a MIDI track",
    ),
    # Slice 3.5 Isolated Offline Wasm Linux Sandbox
    "sandbox_exec": DawToolSpec(
        "sandbox_exec",
        "sandbox",
        "sandbox_exec",
        "Run an offline script (net=0) in Apollo's isolated unkernel Wasm Linux sandbox",
        policy="ask",
    ),
    # Slice 5A/11 Frontier / Local ScorePlan, Custom Motifs & Synth Macros Bridge Tools
    "author_score_plan": DawToolSpec(
        "author_score_plan",
        "score_plan",
        "author_score_plan",
        "Build and validate a strict ScorePlanV1 (plus optional custom_motifs_v1 & synth_macros_v1 sidecars) conditioned by the active Tier-1 GenrePack brief",
        policy="auto",
    ),
    "verify_score_plan_and_midi": DawToolSpec(
        "verify_score_plan_and_midi",
        "score_plan",
        "verify_score_plan_and_midi",
        "Run deterministic symbolic & MIR verifiers returning VerifierDiagnosticV1 faults and scores",
        policy="auto",
    ),
    "regenerate_section": DawToolSpec(
        "regenerate_section",
        "score_plan",
        "regenerate_section",
        "Perform bar- and track-scoped surgical regeneration via Apollo's section regenerator",
        policy="one_click",
    ),
    # Slice 5B Genre Mix & Vocal Overdub Multi-Agent Orchestrator Tools
    "compose_genre_mix": DawToolSpec(
        "compose_genre_mix",
        "genre_mix",
        "compose_genre_mix",
        "Build and validate a Role-Slot GenreMixRecipeV1 returning merged pack metadata and Tier-1 brief",
        policy="auto",
    ),
    "orchestrate_vocal_overdub": DawToolSpec(
        "orchestrate_vocal_overdub",
        "vocal_orchestration",
        "orchestrate_vocal_overdub",
        "Run 4-specialist vocal overdub orchestration (reactive WAV take or proactive vocal_ready pocket)",
        policy="one_click",
    ),
}

DESTRUCTIVE_DAW_TOOLS = frozenset({
    "delete_track",
    "remove_track",
    "delete_audio_clip",
    "delete_midi_clip",
    "delete_clip",
    "clear_project",
    "reset_project",
    "wipe_track",
    "erase_track",
    "delete_bus",
    "clear_tracks",
})

_DESTRUCTIVE_PREFIXES = ("delete_", "remove_", "wipe_", "erase_", "destroy_", "clear_")

_SONG_GENERATION_RE = re.compile(
    r"\b(?:make|create|generate|build|compose|write|craft|render|produce|draft|cook\s+up|lay\s+down|regenerate)\b"
    r".{0,48}\b(?:beat|track|song|groove|loop|melody|bassline|chord|progression|arrangement|piece|vibe|instrumental|pad|synth|music|draft)\b",
    re.IGNORECASE,
)

_DAW_FENCE_RE = re.compile(
    r"```(?:daw[_-]actions)\s*(.*?)```",
    re.DOTALL | re.IGNORECASE,
)

_DAW_PREFIX_RE = re.compile(
    r"(?im)^[ \t]*(?:[-*>][ \t]*)?(?:`+DAW_ACTIONS\s*:`+|(?:\*{1,2}|`+)?DAW_ACTIONS(?:\*{1,2}|`+)?[ \t]*:[ \t]*(?:\*{1,2})?)",
)


# =============================================================================
# Validation Helpers
# =============================================================================

def _is_number(val: Any) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool)


def _to_float(val: Any) -> Optional[float]:
    if isinstance(val, bool) or val is None:
        return None
    if isinstance(val, (int, float)):
        f = float(val)
        return f if math.isfinite(f) else None
    if isinstance(val, str):
        s = val.strip()
        if not s:
            return None
        try:
            f = float(s)
            return f if math.isfinite(f) else None
        except ValueError:
            return None
    return None


def _clamp_float(val: Any, lo: float, hi: float, ndigits: int = 3) -> Optional[float]:
    f = _to_float(val)
    if f is None:
        return None
    clamped = max(lo, min(hi, f))
    return round(clamped, ndigits)


def _clamp_int(val: Any, lo: int, hi: int) -> Optional[int]:
    f = _to_float(val)
    if f is None:
        return None
    return max(lo, min(hi, int(round(f))))


def _to_bool(val: Any) -> Optional[bool]:
    if isinstance(val, bool):
        return val
    if isinstance(val, (int, float)):
        if not math.isfinite(float(val)):
            return None
        return bool(val)
    if isinstance(val, str):
        low = val.strip().lower()
        if low in ("true", "yes", "on", "1", "enabled"):
            return True
        if low in ("false", "no", "off", "0", "disabled"):
            return False
    return None


def _clean_str(val: Any, max_len: int = 64) -> str:
    if val is None or isinstance(val, bool):
        return ""
    s = str(val).strip()
    return s[:max_len]


def _normalize_track(val: Any) -> Optional[Union[str, int]]:
    if isinstance(val, bool) or val is None:
        return None
    if isinstance(val, int):
        return val if val >= 0 else None
    if isinstance(val, float):
        if math.isfinite(val) and val >= 0 and val.is_integer():
            return int(val)
        return None
    if isinstance(val, str):
        s = val.strip()[:80]
        return s if s else None
    return None


def _normalize_bus(val: Any) -> str:
    if isinstance(val, bool) or val is None:
        return "master"
    if isinstance(val, int) and val >= 0:
        return str(val)
    s = str(val).strip()[:64]
    return s if s else "master"


def _default_summary(tool_name: str, params: Dict[str, Any]) -> str:
    if tool_name == "set_bpm":
        return f"Set BPM to {params['bpm']}"
    if tool_name == "set_key":
        return f"Set key to {params['key']}"
    if tool_name == "set_genre":
        return f"Set genre to {params['genre']}"
    if tool_name == "set_bars":
        return f"Set bars to {params['bars']}"
    if tool_name == "set_mastering_preset":
        return f"Set mastering preset to {params['preset']}"
    if tool_name == "set_track_volume":
        trk = params["track"]
        if "delta_db" in params:
            d = float(params["delta_db"])
            verb = "Raise" if d >= 0 else "Lower"
            sign = "+" if d > 0 else ""
            return f"{verb} {trk} volume by {sign}{d:g} dB"
        if "volume_db" in params:
            return f"Set {trk} volume to {float(params['volume_db']):g} dB"
        return f"Set {trk} volume to {int(round(float(params['volume']) * 100))}%"
    if tool_name == "set_track_pan":
        p = float(params["pan"])
        if abs(p) < 0.01:
            pos = "center"
        elif p < 0:
            pos = f"{int(round(abs(p) * 100))}% left"
        else:
            pos = f"{int(round(p * 100))}% right"
        return f"Pan {params['track']} to {pos}"
    if tool_name == "set_track_stereo_width":
        return f"Set {params['track']} stereo width to {int(round(float(params['width']) * 100))}%"
    if tool_name == "set_track_mute":
        return f"{'Mute' if params['muted'] else 'Unmute'} {params['track']}"
    if tool_name == "set_track_solo":
        return f"{'Solo' if params['solo'] else 'Unsolo'} {params['track']}"
    if tool_name == "set_fx_enabled":
        verb = "Enable" if params["enabled"] else "Bypass"
        return f"{verb} {params['fx']} on {params['bus']}"
    if tool_name == "set_fx_param":
        return f"Set {params['fx']} {params['param']} on {params['bus']} to {float(params['value']):g}"
    if tool_name == "transpose_track_notes":
        st = int(params["semitones"])
        sign = "+" if st > 0 else ""
        return f"Transpose {params['track']} {sign}{st} semitones"
    if tool_name == "scale_track_velocity":
        if "factor" in params:
            return f"Scale {params['track']} velocity to {int(round(float(params['factor']) * 100))}%"
        d = int(params["delta"])
        sign = "+" if d > 0 else ""
        return f"Shift {params['track']} velocity by {sign}{d}"
    if tool_name == "quantize_track_notes":
        grid_labels = {
            2.0: "1/2",
            1.0: "1/4",
            0.5: "1/8",
            0.25: "1/16",
            0.125: "1/32",
            0.0625: "1/64",
        }
        gb = float(params["grid_beats"])
        grid_str = grid_labels.get(gb, f"{gb:g} beats")
        strength_pct = int(round(float(params["strength"]) * 100))
        return f"Quantize {params['track']} to {grid_str} ({strength_pct}%)"
    if tool_name == "create_hybrid_instrument":
        name = str(params.get("display_name") or "Custom Hybrid Instrument")
        trk = params.get("track")
        return f"Create hybrid instrument '{name}' on {trk}" if trk is not None else f"Create hybrid instrument '{name}'"
    if tool_name == "tweak_hybrid_instrument":
        return f"Tweak hybrid instrument on {params['track']}"
    if tool_name == "assign_hybrid_instrument":
        return f"Assign {params['patch_id']} to {params['track']}"
    if tool_name == "sandbox_exec":
        return f"Run offline sandbox script: {params['title']}"
    if tool_name == "author_score_plan":
        g = str(params.get("genre") or "").strip()
        return f"Author ScorePlanV1 ({g})" if g else "Author ScorePlanV1"
    if tool_name == "verify_score_plan_and_midi":
        g = str(params.get("genre") or "").strip()
        return f"Verify ScorePlan & MIDI ({g})" if g else "Verify ScorePlan & MIDI"
    if tool_name == "regenerate_section":
        sb = int(params.get("start_bar", 0)) + 1
        eb = int(params.get("end_bar", sb))
        trks = params.get("target_tracks") or []
        trk_note = f" [{', '.join(str(t) for t in trks[:3])}]" if trks else ""
        return f"Regenerate bars {sb}-{eb}{trk_note}"
    if tool_name == "compose_genre_mix":
        base = str(params.get("base_genre") or "").strip()
        disp = str(params.get("display_name") or "").strip()
        if disp:
            return f"Compose genre mix: {disp} (base={base})"
        return f"Compose genre mix (base={base})" if base else "Compose genre mix"
    if tool_name == "orchestrate_vocal_overdub":
        wav = str(params.get("wav_path") or "").strip()
        if wav:
            return f"Orchestrate vocal overdub ({Path(wav).name})"
        return "Orchestrate proactive vocal-ready pocket"
    return tool_name


def _validate_single_action_params(
    tool_name: str, raw_params: Dict[str, Any]
) -> Optional[Tuple[Dict[str, Any], str]]:
    """Validate and clamp params for a single supported tool. Returns (params, target) or None."""
    if tool_name == "set_bpm":
        bpm = _clamp_int(raw_params.get("bpm"), 40, 240)
        if bpm is None:
            return None
        return ({"bpm": bpm}, "Transport")

    if tool_name == "set_key":
        key = _clean_str(raw_params.get("key"), max_len=32)
        if not key:
            return None
        return ({"key": key}, "Transport")

    if tool_name == "set_genre":
        genre = _clean_str(raw_params.get("genre"), max_len=64)
        if not genre:
            return None
        return ({"genre": genre}, "Transport")

    if tool_name == "set_bars":
        bars = _clamp_int(raw_params.get("bars"), 4, 32)
        if bars is None:
            return None
        return ({"bars": bars}, "Transport")

    if tool_name == "set_mastering_preset":
        preset = _clean_str(raw_params.get("preset") or raw_params.get("mastering_preset"), max_len=64)
        if not preset:
            return None
        return ({"preset": preset}, "Master")

    if tool_name == "set_track_volume":
        track = _normalize_track(raw_params.get("track"))
        if track is None:
            return None
        if "delta_db" in raw_params and raw_params["delta_db"] is not None:
            delta_db = _clamp_float(raw_params["delta_db"], -24.0, 12.0, ndigits=2)
            if delta_db is None:
                return None
            return ({"track": track, "delta_db": delta_db}, str(track))
        if "volume_db" in raw_params and raw_params["volume_db"] is not None:
            vol_db = _clamp_float(raw_params["volume_db"], -60.0, 6.0, ndigits=2)
            if vol_db is None:
                return None
            return ({"track": track, "volume_db": vol_db}, str(track))
        if "volume" in raw_params and raw_params["volume"] is not None:
            vol = _clamp_float(raw_params["volume"], 0.0, 1.5, ndigits=3)
            if vol is None:
                return None
            return ({"track": track, "volume": vol}, str(track))
        return None

    if tool_name == "set_track_pan":
        track = _normalize_track(raw_params.get("track"))
        pan = _clamp_float(raw_params.get("pan"), -1.0, 1.0, ndigits=3)
        if track is None or pan is None:
            return None
        return ({"track": track, "pan": pan}, str(track))

    if tool_name == "set_track_stereo_width":
        track = _normalize_track(raw_params.get("track"))
        raw_w = raw_params["width"] if "width" in raw_params else raw_params.get("stereo_width")
        width = _clamp_float(raw_w, 0.0, 2.0, ndigits=3)
        if track is None or width is None:
            return None
        return ({"track": track, "width": width}, str(track))

    if tool_name == "set_track_mute":
        track = _normalize_track(raw_params.get("track"))
        raw_m = raw_params["muted"] if "muted" in raw_params else raw_params.get("mute")
        muted = _to_bool(raw_m)
        if track is None or muted is None:
            return None
        return ({"track": track, "muted": muted}, str(track))

    if tool_name == "set_track_solo":
        track = _normalize_track(raw_params.get("track"))
        raw_s = raw_params["solo"] if "solo" in raw_params else raw_params.get("soloed")
        solo = _to_bool(raw_s)
        if track is None or solo is None:
            return None
        return ({"track": track, "solo": solo}, str(track))

    if tool_name == "set_fx_enabled":
        bus = _normalize_bus(raw_params.get("bus", "master"))
        fx = _clean_str(raw_params.get("fx") or raw_params.get("unit") or raw_params.get("effect"), max_len=64)
        enabled = _to_bool(raw_params.get("enabled"))
        if not fx or enabled is None:
            return None
        return ({"bus": bus, "fx": fx, "enabled": enabled}, f"{bus}:{fx}")

    if tool_name == "set_fx_param":
        bus = _normalize_bus(raw_params.get("bus", "master"))
        fx = _clean_str(raw_params.get("fx") or raw_params.get("unit") or raw_params.get("effect"), max_len=64)
        param = _clean_str(raw_params.get("param") or raw_params.get("parameter") or raw_params.get("name"), max_len=64)
        value = _clamp_float(raw_params.get("value"), -100.0, 20000.0, ndigits=4)
        if not fx or not param or value is None:
            return None
        return ({"bus": bus, "fx": fx, "param": param, "value": value}, f"{bus}:{fx}.{param}")

    if tool_name == "transpose_track_notes":
        track = _normalize_track(raw_params.get("track"))
        semitones = _clamp_int(raw_params.get("semitones"), -24, 24)
        if track is None or semitones is None:
            return None
        return ({"track": track, "semitones": semitones}, str(track))

    if tool_name == "scale_track_velocity":
        track = _normalize_track(raw_params.get("track"))
        if track is None:
            return None
        if "factor" in raw_params and raw_params["factor"] is not None:
            factor = _clamp_float(raw_params["factor"], 0.1, 2.0, ndigits=3)
            if factor is None:
                return None
            return ({"track": track, "factor": factor}, str(track))
        if "delta" in raw_params and raw_params["delta"] is not None:
            delta = _clamp_int(raw_params["delta"], -64, 64)
            if delta is None:
                return None
            return ({"track": track, "delta": delta}, str(track))
        return None

    if tool_name == "quantize_track_notes":
        track = _normalize_track(raw_params.get("track"))
        if track is None:
            return None
        raw_grid = raw_params.get("grid_beats", 0.25)
        raw_strength = raw_params.get("strength", 1.0)
        grid_beats = _clamp_float(raw_grid, 0.0625, 2.0, ndigits=4)
        strength = _clamp_float(raw_strength, 0.0, 1.0, ndigits=3)
        if grid_beats is None or strength is None:
            return None
        return ({"track": track, "grid_beats": grid_beats, "strength": strength}, str(track))

    if tool_name == "create_hybrid_instrument":
        from multimodal_gen.synthesizers.apollo_instrument import build_patch_from_agent_params

        patch = build_patch_from_agent_params(raw_params)
        cleaned: Dict[str, Any] = patch.model_dump(exclude_none=True)
        if "base_template" in raw_params and isinstance(raw_params["base_template"], str):
            cleaned["base_template"] = _clean_str(raw_params["base_template"], max_len=64)
        track = _normalize_track(raw_params.get("track"))
        if track is not None:
            cleaned["track"] = track
        if "save_to_disk" in raw_params and isinstance(raw_params["save_to_disk"], bool):
            cleaned["save_to_disk"] = raw_params["save_to_disk"]
        return (cleaned, str(track) if track is not None else patch.id)

    if tool_name == "tweak_hybrid_instrument":
        track = _normalize_track(raw_params.get("track"))
        if track is None:
            return None
        from multimodal_gen.synthesizers.apollo_instrument import (
            find_factory_hybrid_patch,
            tweak_patch_with_agent_params,
        )

        base = find_factory_hybrid_patch("hybrid:concert_grand_piano")
        if base is None:
            return None
        tweaked = tweak_patch_with_agent_params(base, raw_params)
        cleaned_tweak: Dict[str, Any] = {"track": track}
        if isinstance(raw_params.get("articulation"), dict):
            cleaned_tweak["articulation"] = tweaked.articulation.model_dump(exclude_none=True)
        if isinstance(raw_params.get("body_resonator"), dict):
            cleaned_tweak["body_resonator"] = tweaked.body_resonator.model_dump(exclude_none=True)
        if isinstance(raw_params.get("master_gain_db"), (int, float)):
            cleaned_tweak["master_gain_db"] = tweaked.master_gain_db
        if isinstance(raw_params.get("layer_tweaks"), list):
            cleaned_tweak["layer_tweaks"] = raw_params["layer_tweaks"][:4]
        return (cleaned_tweak, str(track))

    if tool_name == "assign_hybrid_instrument":
        track = _normalize_track(raw_params.get("track"))
        patch_id = _clean_str(raw_params.get("patch_id"), max_len=72)
        if track is None or not patch_id:
            return None
        if not (patch_id.lower().startswith("hybrid:") or patch_id.lower().startswith("user_inst:")):
            return None
        return ({"track": track, "patch_id": patch_id}, str(track))

    if tool_name == "sandbox_exec":
        raw_script = raw_params.get("script")
        if not isinstance(raw_script, str):
            return None
        if not raw_script.strip() or len(raw_script) > SANDBOX_EXEC_MAX_SCRIPT_CHARS:
            return None
        title = _clean_str(raw_params.get("title"), max_len=80) or "Sandbox Script"
        raw_timeout = raw_params.get("timeout_s", SANDBOX_EXEC_DEFAULT_TIMEOUT_S)
        if raw_timeout is None:
            timeout_s: Optional[int] = SANDBOX_EXEC_DEFAULT_TIMEOUT_S
        else:
            timeout_s = _clamp_int(raw_timeout, SANDBOX_EXEC_MIN_TIMEOUT_S, SANDBOX_EXEC_MAX_TIMEOUT_S)
            if timeout_s is None:
                return None
        # Hard security invariant: sandbox_exec ALWAYS runs strictly offline (net=0).
        # Any missing or non-offline network value is coerced unconditionally to "offline".
        return (
            {
                "title": title,
                "script": raw_script,
                "timeout_s": timeout_s,
                "network": "offline",
            },
            "unkernel",
        )

    if tool_name == "author_score_plan":
        raw_plan = raw_params.get("score_plan") if "score_plan" in raw_params else raw_params.get("plan")
        plan_obj: Optional[Dict[str, Any]] = None
        if isinstance(raw_plan, dict):
            plan_obj = dict(raw_plan)
        elif isinstance(raw_plan, str) and raw_plan.strip():
            try:
                decoded = json.loads(raw_plan)
                if isinstance(decoded, dict):
                    plan_obj = decoded
            except json.JSONDecodeError:
                return None

        prompt = _clean_str(raw_params.get("prompt"), max_len=1000)
        if not prompt and plan_obj is not None:
            prompt = _clean_str(plan_obj.get("prompt"), max_len=1000)
        if not prompt and plan_obj is None:
            return None

        genre = _clean_str(raw_params.get("genre") or (plan_obj.get("genre") if plan_obj else ""), max_len=64)
        out_params: Dict[str, Any] = {}
        if prompt:
            out_params["prompt"] = prompt
        if genre:
            out_params["genre"] = genre
        if plan_obj is not None:
            out_params["score_plan"] = plan_obj
        bpm_val = _clamp_float(raw_params.get("bpm"), 30.0, 220.0, ndigits=2)
        if bpm_val is not None:
            out_params["bpm"] = bpm_val
        key_val = _clean_str(raw_params.get("key"), max_len=16)
        if key_val:
            out_params["key"] = key_val
        mode_val = _clean_str(raw_params.get("mode"), max_len=24).lower()
        if mode_val:
            out_params["mode"] = mode_val
        bars_val = _clamp_int(
            raw_params.get("duration_bars") if "duration_bars" in raw_params else raw_params.get("bars"),
            4,
            256,
        )
        if bars_val is not None:
            out_params["duration_bars"] = bars_val
        if isinstance(raw_params.get("time_signature"), (list, tuple)) and len(raw_params["time_signature"]) == 2:
            ts0 = _clamp_int(raw_params["time_signature"][0], 1, 32)
            ts1 = _clamp_int(raw_params["time_signature"][1], 1, 32)
            if ts0 is not None and ts1 is not None:
                out_params["time_signature"] = [ts0, ts1]
        if raw_params.get("seed") is not None:
            seed_v = _clamp_int(raw_params.get("seed"), 0, 2_147_483_647)
            if seed_v is not None:
                out_params["seed"] = seed_v
        mood_val = _clean_str(raw_params.get("mood"), max_len=64)
        if mood_val:
            out_params["mood"] = mood_val
        if isinstance(raw_params.get("constraints"), dict):
            out_params["constraints"] = dict(raw_params["constraints"])
        if "custom_motifs" in raw_params and raw_params["custom_motifs"] is not None:
            raw_cm = raw_params["custom_motifs"]
            if isinstance(raw_cm, dict):
                out_params["custom_motifs"] = dict(raw_cm)
            elif isinstance(raw_cm, str) and raw_cm.strip():
                try:
                    decoded_cm = json.loads(raw_cm)
                    out_params["custom_motifs"] = decoded_cm
                except json.JSONDecodeError:
                    # Forward raw value so execute_author_score_plan drops gracefully with a warning
                    out_params["custom_motifs"] = raw_cm
            else:
                out_params["custom_motifs"] = raw_cm
        if "synth_macros" in raw_params and raw_params["synth_macros"] is not None:
            raw_sm = raw_params["synth_macros"]
            if isinstance(raw_sm, dict):
                out_params["synth_macros"] = dict(raw_sm)
            elif isinstance(raw_sm, str) and raw_sm.strip():
                try:
                    decoded_sm = json.loads(raw_sm)
                    out_params["synth_macros"] = decoded_sm
                except json.JSONDecodeError:
                    # Forward raw value so execute_author_score_plan drops gracefully with a warning
                    out_params["synth_macros"] = raw_sm
            else:
                out_params["synth_macros"] = raw_sm
        return (out_params, genre or "ScorePlan")

    if tool_name == "verify_score_plan_and_midi":
        raw_plan = raw_params.get("score_plan") if "score_plan" in raw_params else raw_params.get("plan")
        plan_obj_v: Optional[Dict[str, Any]] = None
        if isinstance(raw_plan, dict):
            plan_obj_v = dict(raw_plan)
        elif isinstance(raw_plan, str) and raw_plan.strip():
            try:
                decoded_v = json.loads(raw_plan)
                if isinstance(decoded_v, dict):
                    plan_obj_v = decoded_v
            except json.JSONDecodeError:
                return None
        if plan_obj_v is None:
            return None

        out_v: Dict[str, Any] = {"score_plan": plan_obj_v}
        midi_path = _clean_str(raw_params.get("midi_path"), max_len=512)
        if midi_path:
            out_v["midi_path"] = midi_path
        genre_v = _clean_str(raw_params.get("genre") or plan_obj_v.get("genre"), max_len=64)
        if genre_v:
            out_v["genre"] = genre_v
        key_v = _clean_str(raw_params.get("key"), max_len=16)
        if key_v:
            out_v["key"] = key_v
        scale_v = _clean_str(raw_params.get("scale"), max_len=32)
        if scale_v:
            out_v["scale"] = scale_v
        tempo_v = _clamp_float(raw_params.get("tempo"), 30.0, 220.0, ndigits=2)
        if tempo_v is not None:
            out_v["tempo"] = tempo_v
        plan_id = _clean_str(raw_params.get("plan_id"), max_len=80)
        if plan_id:
            out_v["plan_id"] = plan_id
        return (out_v, genre_v or "Verifier")

    if tool_name == "regenerate_section":
        start_bar = _clamp_int(raw_params.get("start_bar"), 0, 255)
        end_bar = _clamp_int(raw_params.get("end_bar"), 1, 256)
        if start_bar is None or end_bar is None or end_bar <= start_bar:
            return None
        out_r: Dict[str, Any] = {
            "start_bar": start_bar,
            "end_bar": end_bar,
        }
        src_midi = _clean_str(raw_params.get("source_midi_path") or raw_params.get("midi_path"), max_len=512)
        if src_midi:
            out_r["source_midi_path"] = src_midi
        out_dir = _clean_str(raw_params.get("output_dir"), max_len=512)
        if out_dir:
            out_r["output_dir"] = out_dir
        raw_tracks = raw_params.get("target_tracks") if "target_tracks" in raw_params else raw_params.get("tracks")
        if isinstance(raw_tracks, (list, tuple)):
            tracks_clean = [_clean_str(t, max_len=64) for t in raw_tracks if _clean_str(t, max_len=64)]
            out_r["target_tracks"] = tracks_clean
        else:
            out_r["target_tracks"] = []
        prompt_r = _clean_str(raw_params.get("prompt"), max_len=1000)
        if prompt_r:
            out_r["prompt"] = prompt_r
        genre_r = _clean_str(raw_params.get("genre"), max_len=64)
        if genre_r:
            out_r["genre"] = genre_r
        bpm_r = _clamp_int(raw_params.get("bpm"), 30, 240)
        if bpm_r is not None:
            out_r["bpm"] = bpm_r
        key_r = _clean_str(raw_params.get("key"), max_len=16)
        if key_r:
            out_r["key"] = key_r
        mode_r = _clean_str(raw_params.get("mode"), max_len=32)
        if mode_r:
            out_r["mode"] = mode_r
        seed_r = _clamp_int(raw_params.get("seed"), 0, 2_147_483_647)
        if seed_r is not None:
            out_r["seed"] = seed_r
        render_audio_r = _to_bool(raw_params.get("render_audio"))
        if render_audio_r is not None:
            out_r["render_audio"] = render_audio_r
        target_lbl = f"bars {start_bar + 1}-{end_bar}"
        return (out_r, target_lbl)

    if tool_name == "compose_genre_mix":
        base_genre = _clean_str(raw_params.get("base_genre") or raw_params.get("genre"), max_len=64)
        if not base_genre:
            return None
        out_mix: Dict[str, Any] = {"base_genre": base_genre}
        raw_slots = raw_params.get("slots")
        if isinstance(raw_slots, dict):
            allowed_slots = ("rhythm", "harmony", "bass", "lead", "form", "mix_targets")
            clean_slots: Dict[str, str] = {}
            for slot_k in allowed_slots:
                val = _clean_str(raw_slots.get(slot_k), max_len=64)
                if val:
                    clean_slots[slot_k] = val
            if clean_slots:
                out_mix["slots"] = clean_slots
        raw_weights = raw_params.get("blend_weights")
        if isinstance(raw_weights, dict):
            clean_weights: Dict[str, float] = {}
            for wk, wv in raw_weights.items():
                wk_clean = _clean_str(wk, max_len=64)
                wf = _to_float(wv)
                if wk_clean and wf is not None and wf > 0.0:
                    clean_weights[wk_clean] = round(wf, 4)
            if clean_weights:
                out_mix["blend_weights"] = clean_weights
        disp_name = _clean_str(raw_params.get("display_name"), max_len=96)
        if disp_name:
            out_mix["display_name"] = disp_name
        mix_id = _clean_str(raw_params.get("mix_id"), max_len=64)
        if mix_id:
            out_mix["mix_id"] = mix_id
        return (out_mix, disp_name or mix_id or base_genre)

    if tool_name == "orchestrate_vocal_overdub":
        out_voc: Dict[str, Any] = {}
        wav_path = _clean_str(raw_params.get("wav_path"), max_len=512)
        if wav_path:
            out_voc["wav_path"] = wav_path
        genre_id = _clean_str(raw_params.get("genre_id") or raw_params.get("genre"), max_len=64)
        if genre_id:
            out_voc["genre_id"] = genre_id
        bpm_v = _clamp_float(raw_params.get("bpm"), 30.0, 260.0, ndigits=2)
        if bpm_v is not None:
            out_voc["bpm"] = bpm_v
        raw_ts_v = raw_params.get("time_signature")
        if isinstance(raw_ts_v, (list, tuple)) and len(raw_ts_v) == 2:
            ts0_v = _clamp_int(raw_ts_v[0], 1, 32)
            ts1_v = _clamp_int(raw_ts_v[1], 1, 32)
            if ts0_v is not None and ts1_v is not None:
                out_voc["time_signature"] = [ts0_v, ts1_v]
        bars_v = _clamp_int(
            raw_params.get("total_bars") if "total_bars" in raw_params else raw_params.get("bars"),
            4,
            256,
        )
        if bars_v is not None:
            out_voc["total_bars"] = bars_v
        raw_sp = raw_params.get("score_plan")
        if isinstance(raw_sp, dict):
            out_voc["score_plan"] = dict(raw_sp)
        elif isinstance(raw_sp, str) and raw_sp.strip():
            try:
                dec_sp = json.loads(raw_sp)
                if isinstance(dec_sp, dict):
                    out_voc["score_plan"] = dec_sp
            except json.JSONDecodeError:
                return None
        raw_ds = raw_params.get("daw_state")
        if isinstance(raw_ds, dict):
            out_voc["daw_state"] = dict(raw_ds)
        raw_vp = raw_params.get("vocal_pocket")
        if isinstance(raw_vp, bool):
            out_voc["vocal_pocket"] = raw_vp
        elif isinstance(raw_vp, dict):
            out_voc["vocal_pocket"] = dict(raw_vp)
        target_v = Path(wav_path).name if wav_path else "vocal_ready"
        return (out_voc, target_v)

    return None


def validate_daw_actions(
    raw_actions: Any,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
) -> Tuple[List[Dict[str, Any]], List[ToolActivityEvent]]:
    """
    Validate, clamp, and permission-gate raw DAW action dicts against the frozen
    Slice 2 Tier 1 + Safe Tier 2 allowlist.

    Returns `(valid_actions, tool_activities)`.
    """
    if not isinstance(raw_actions, list) or not raw_actions:
        return ([], [])

    agency = AgencyMode.parse(agency_mode)
    enabled_set = set(enabled_tool_ids) if enabled_tool_ids is not None else None
    valid_actions: List[Dict[str, Any]] = []
    tool_activities: List[ToolActivityEvent] = []

    for item in raw_actions:
        if len(valid_actions) >= MAX_DAW_ACTIONS_PER_TURN:
            tool_activities.append(
                ToolActivityEvent(
                    title="DAW Action Batch Capped",
                    name="daw_batch_limit",
                    kind="daw",
                    status="completed",
                    summary=f"Capped batch at {MAX_DAW_ACTIONS_PER_TURN} actions per turn",
                )
            )
            break

        if not isinstance(item, dict):
            continue

        tool_name = str(item.get("tool_name") or item.get("tool") or item.get("name") or "").strip().lower()
        if not tool_name:
            continue

        if tool_name in DESTRUCTIVE_DAW_TOOLS or tool_name.startswith(_DESTRUCTIVE_PREFIXES):
            tool_activities.append(
                ToolActivityEvent(
                    title=f"Blocked Destructive Action: {tool_name}",
                    name=tool_name,
                    kind="daw",
                    status="denied",
                    summary=f"Rejected destructive DAW operation '{tool_name}' for safety",
                )
            )
            continue

        spec = DAW_TOOL_SPECS.get(tool_name)
        if spec is None:
            tool_activities.append(
                ToolActivityEvent(
                    title=f"Rejected Unknown DAW Tool: {tool_name}",
                    name=tool_name,
                    kind="daw",
                    status="error",
                    summary=f"Unsupported DAW tool '{tool_name}'",
                )
            )
            continue

        # Enforce turn-level enabled_tool_ids override first
        if enabled_set is not None and spec.permission_tool_id not in enabled_set:
            tool_activities.append(
                ToolActivityEvent(
                    title=f"DAW Tool Disabled: {tool_name}",
                    name=spec.permission_tool_id,
                    kind="daw",
                    status="denied",
                    summary=f"Blocked by active tool filter ({spec.permission_tool_id} disabled)",
                )
            )
            continue

        # Enforce Setup -> Tools settings + permission policy
        if settings_store is not None:
            decision = settings_store.is_tool_allowed(spec.permission_tool_id, agency, tool_kind="daw")
            if decision == "deny":
                tool_activities.append(
                    ToolActivityEvent(
                        title=f"DAW Tool Denied: {tool_name}",
                        name=spec.permission_tool_id,
                        kind="daw",
                        status="denied",
                        summary=f"Denied by Setup -> Tools policy for '{spec.permission_tool_id}'",
                    )
                )
                continue

        # Extract params dict (or fall back to top-level parameter keys)
        raw_params = item.get("params")
        if not isinstance(raw_params, dict):
            meta_keys = {"action_id", "tool_name", "tool", "name", "category", "target", "summary", "params"}
            raw_params = {k: v for k, v in item.items() if k not in meta_keys}

        validated = _validate_single_action_params(tool_name, raw_params)
        if validated is None:
            tool_activities.append(
                ToolActivityEvent(
                    title=f"Invalid DAW Action Params: {tool_name}",
                    name=spec.permission_tool_id,
                    kind="daw",
                    status="error",
                    summary=f"Missing or invalid parameters for '{tool_name}'",
                )
            )
            continue

        clean_params, target = validated
        raw_summary = _clean_str(item.get("summary"), max_len=140)
        summary = raw_summary or _default_summary(tool_name, clean_params)
        action_id = f"daw_{len(valid_actions) + 1}"

        valid_actions.append(
            {
                "action_id": action_id,
                "tool_name": tool_name,
                "category": spec.category,
                "target": target,
                "summary": summary,
                "params": clean_params,
            }
        )
        tool_activities.append(
            ToolActivityEvent(
                title=f"DAW: {summary}",
                name=spec.permission_tool_id,
                kind="daw",
                status="completed",
                summary=f"{tool_name} -> {target}",
            )
        )

    return (valid_actions, tool_activities)


def build_daw_action_card(
    daw_actions: Sequence[Dict[str, Any]],
    agency_mode: Union[AgencyMode, str],
    *,
    settings_store: Optional[AgentSettingsStore] = None,
) -> Optional[AgentActionCard]:
    """Construct the mode-aware `apply_daw_actions` AgentActionCard when `daw_actions` is non-empty."""
    count = len(daw_actions)
    if count <= 0:
        return None

    agency = AgencyMode.parse(agency_mode)
    noun = "DAW Action" if count == 1 else "DAW Actions"
    if agency == AgencyMode.ASK:
        label = f"Confirm & Apply {count} {noun}"
    elif agency == AgencyMode.AUTO:
        label = f"Auto-Apply {count} {noun}"
    else:
        label = f"Apply {count} {noun}"

    requires_confirm = agency == AgencyMode.ASK
    if not requires_confirm and settings_store is not None and agency == AgencyMode.ONE_CLICK:
        for act in daw_actions:
            spec = DAW_TOOL_SPECS.get(str(act.get("tool_name", "")))
            if spec and settings_store.is_tool_allowed(spec.permission_tool_id, agency, tool_kind="daw") == "ask":
                requires_confirm = True
                break

    previews = [str(a.get("summary", "")).strip() for a in daw_actions[:3] if str(a.get("summary", "")).strip()]
    desc = "; ".join(previews)
    if count > 3:
        desc += f" (+{count - 3} more)"
    if not desc:
        desc = f"Apply {count} undoable DAW edit{'s' if count != 1 else ''}"

    return AgentActionCard(
        action_type="apply_daw_actions",
        label=label,
        description=desc[:180],
        params={"count": count},
        requires_confirmation=requires_confirm,
        undoable=True,
    )


# =============================================================================
# Prompt Formatting & LLM Instructions
# =============================================================================

def format_daw_state_for_prompt(daw_state: Optional[Dict[str, Any]], max_chars: int = 580) -> str:
    """Compact, token-efficient summary of live DAW state (strictly under ~600 chars)."""
    if not isinstance(daw_state, dict) or not daw_state:
        return ""

    header_parts: List[str] = []
    bpm = _to_float(daw_state.get("bpm"))
    if bpm and bpm >= 40:
        header_parts.append(f"{int(round(bpm))} BPM")
    key = _clean_str(daw_state.get("key"), 24)
    if key:
        header_parts.append(key)
    genre = _clean_str(daw_state.get("genre"), 32)
    if genre:
        header_parts.append(genre)
    bars = _to_float(daw_state.get("bars"))
    if bars and bars > 0:
        header_parts.append(f"{int(round(bars))} bars")
    preset = _clean_str(daw_state.get("mastering_preset"), 32)
    if preset:
        header_parts.append(f"Master:{preset}")

    lines: List[str] = []
    if header_parts:
        lines.append("[DAW State] " + " | ".join(header_parts))
    else:
        lines.append("[DAW State]")

    # Format tracks compactly
    raw_tracks = daw_state.get("tracks")
    if isinstance(raw_tracks, list) and raw_tracks:
        track_chunks: List[str] = []
        for i, t in enumerate(raw_tracks):
            if not isinstance(t, dict):
                continue
            idx = t.get("index", i)
            name = _clean_str(t.get("name"), 28) or f"Track {idx}"
            meta: List[str] = []
            vol_db = _to_float(t.get("volume_db"))
            if vol_db is not None:
                meta.append(f"{vol_db:+.1f}dB" if vol_db != 0 else "0dB")
            else:
                vol = _to_float(t.get("volume"))
                if vol is not None:
                    meta.append(f"v={vol:.2f}")
            pan = _to_float(t.get("pan"))
            if pan is not None and abs(pan) >= 0.02:
                meta.append(f"p={pan:+.2f}")
            width = _to_float(t.get("stereo_width"))
            if width is not None and abs(width - 1.0) >= 0.05:
                meta.append(f"w={width:.1f}")
            if bool(t.get("mute")):
                meta.append("M")
            if bool(t.get("solo")):
                meta.append("S")
            notes = _to_float(t.get("note_count"))
            if notes is not None and notes > 0:
                meta.append(f"{int(round(notes))}n")
            chunk = f"#{idx} {name}" + (f"[{','.join(meta)}]" if meta else "")
            track_chunks.append(chunk)

        if track_chunks:
            prefix = "Tracks: "
            # Reserve budget for FX line if fx_buses exist
            has_fx = isinstance(daw_state.get("fx_buses"), list) and bool(daw_state.get("fx_buses"))
            fx_reserve = 110 if has_fx else 0
            cur_len = sum(len(ln) + 1 for ln in lines) + len(prefix)
            budget = max(80, max_chars - cur_len - fx_reserve)
            kept: List[str] = []
            used = 0
            for idx_t, ch in enumerate(track_chunks):
                sep = "; " if kept else ""
                rem = len(track_chunks) - idx_t - 1
                tail_reserve = len(f"; +{rem} more") if rem > 0 else 0
                if used + len(sep) + len(ch) + tail_reserve > budget:
                    remaining = len(track_chunks) - idx_t
                    if kept:
                        kept.append(f"+{remaining} more")
                    else:
                        kept.append(ch[: max(16, budget - 3)] + "...")
                    break
                kept.append(ch)
                used += len(sep) + len(ch)
            lines.append(prefix + "; ".join(kept))

    # Format FX buses compactly
    raw_buses = daw_state.get("fx_buses")
    if isinstance(raw_buses, list) and raw_buses:
        bus_chunks: List[str] = []
        for b in raw_buses:
            if not isinstance(b, dict):
                continue
            bname = _clean_str(b.get("bus"), 24) or "master"
            units = b.get("units")
            if not isinstance(units, list) or not units:
                continue
            u_strs: List[str] = []
            for u in units[:6]:
                if not isinstance(u, dict):
                    continue
                uname = _clean_str(u.get("display_name") or u.get("type"), 18)
                if not uname:
                    continue
                state_tok = "on" if bool(u.get("enabled", True)) else "off"
                u_strs.append(f"{uname}:{state_tok}")
            if u_strs:
                bus_chunks.append(f"{bname}({','.join(u_strs)})")
        if bus_chunks:
            fx_line = "FX: " + "; ".join(bus_chunks)
            lines.append(fx_line)

    result = "\n".join(lines)
    if len(result) > max_chars:
        result = result[: max_chars - 3].rstrip() + "..."
    return result


def build_daw_tools_prompt_instructions(
    enabled_tool_ids: Optional[Sequence[str]] = None,
    settings_store: Optional[AgentSettingsStore] = None,
) -> str:
    """
    Shared LLM instructions enabling Gemma 4, BYOK HTTP, and ACP CLI hosts to emit
    structured `daw_actions` blocks for direct DAW edits.
    """
    enabled_set = set(enabled_tool_ids) if enabled_tool_ids is not None else None

    def _cat_active(perm_id: str) -> bool:
        if enabled_set is not None and perm_id not in enabled_set:
            return False
        if settings_store is not None:
            if settings_store.is_tool_allowed(perm_id, AgencyMode.AUTO, tool_kind="daw") == "deny":
                return False
        return True

    tool_lines: List[str] = []
    if _cat_active("daw_transport_control"):
        tool_lines.append(
            "- Transport: set_bpm{bpm:40..240}, set_key{key}, set_genre{genre}, set_bars{bars:4..32}, set_mastering_preset{preset}"
        )
    if _cat_active("daw_mixer_control"):
        tool_lines.append(
            "- Mixer: set_track_volume{track, volume_db|delta_db|volume}, set_track_pan{track, pan:-1..1}, "
            "set_track_stereo_width{track, width:0..2}, set_track_mute{track, muted:bool}, set_track_solo{track, solo:bool}"
        )
        tool_lines.append(
            "- Hybrid Instruments (.apollo_inst): create_hybrid_instrument{display_name, base_template?, track?, layers?, articulation?, body_resonator?}, "
            "tweak_hybrid_instrument{track, articulation?, body_resonator?, layer_tweaks?, master_gain_db?}, "
            "assign_hybrid_instrument{track, patch_id:'hybrid:*|user_inst:*'}"
        )
    if _cat_active("daw_fx_control"):
        tool_lines.append(
            "- FX: set_fx_enabled{bus, fx, enabled:bool}, set_fx_param{bus, fx, param, value:float}"
        )
    if _cat_active("daw_midi_edit"):
        tool_lines.append(
            "- MIDI: transpose_track_notes{track, semitones:-24..24}, scale_track_velocity{track, factor:0.1..2|delta:-64..64}, "
            "quantize_track_notes{track, grid_beats:0.0625..2, strength:0..1}"
        )
    if _cat_active("sandbox_exec"):
        tool_lines.append(
            '- Sandbox (offline net=0 only): sandbox_exec{title, script (<=4000 chars), timeout_s:1..30, network:"offline"}'
        )
    if _cat_active("author_score_plan"):
        tool_lines.append(
            "- ScorePlan (auto): author_score_plan{prompt, genre?, bpm?, key?, mode?, duration_bars?, score_plan?, "
            "custom_motifs?:{schema_version:'custom_motifs_v1', motifs:[{role, bars:1..8, events:[{beat, duration, velocity?, scale_degree?|midi_note?, octave_offset?, articulation?}]}]}, "
            "synth_macros?:{schema_version:'synth_macros_v1', tracks:[{track_ref:{index?,role?,name?}, preset:'analog:*|studio:*', macros:{tone?,resonance?,drive?,attack?,release?,glide?,breath?,space?}}]}}"
        )
    if _cat_active("verify_score_plan_and_midi"):
        tool_lines.append(
            "- Verifier (auto): verify_score_plan_and_midi{score_plan, midi_path?, genre?}"
        )
    if _cat_active("regenerate_section"):
        tool_lines.append(
            "- Section Repair (1-click): regenerate_section{start_bar, end_bar, source_midi_path?, target_tracks?, prompt?, genre?}"
        )
    if _cat_active("compose_genre_mix"):
        tool_lines.append(
            "- Genre Mix (auto): compose_genre_mix{base_genre, slots?:{rhythm,harmony,bass,lead,form,mix_targets}, blend_weights?, display_name?}"
        )
    if _cat_active("orchestrate_vocal_overdub"):
        tool_lines.append(
            "- Vocal Overdub (1-click): orchestrate_vocal_overdub{wav_path?, genre_id?, bpm?, time_signature?, total_bars?, score_plan?, vocal_pocket?}"
        )

    if not tool_lines:
        return ""

    return (
        "[DAW Direct Tools]\n"
        "When the user asks to edit the current DAW mix, tracks, tempo/key, FX, MIDI notes, or run an offline sandbox script, "
        "append a fenced `daw_actions` JSON array at the end of your reply:\n"
        "```daw_actions\n"
        '[{"tool_name": "set_track_volume", "params": {"track": "Bass", "delta_db": -2.5}, "summary": "Lower Bass -2.5 dB"}]\n'
        "```\n"
        "Allowed tools ONLY (never emit destructive ops like delete_track/delete_audio_clip):\n"
        + "\n".join(tool_lines)
        + "\nOnly emit `daw_actions` when the user requests DAW edits or sandbox scripts. "
        "If the user only asks for DAW edits (not generating a new song), do NOT output a `PROMPT:` line."
    )


# =============================================================================
# Extraction & Prose Stripping
# =============================================================================

def _parse_json_actions_payload(raw_json: str) -> List[Dict[str, Any]]:
    try:
        parsed = json.loads(raw_json)
    except json.JSONDecodeError:
        return []
    if isinstance(parsed, list):
        return [x for x in parsed if isinstance(x, dict)]
    if isinstance(parsed, dict):
        nested = parsed.get("daw_actions")
        if isinstance(nested, list):
            return [x for x in nested if isinstance(x, dict)]
        if parsed.get("tool_name") or parsed.get("tool") or parsed.get("name"):
            return [parsed]
    return []


def _scan_balanced_json(text: str, start_idx: int) -> Optional[Tuple[int, int]]:
    """Find the span [start, end) of a balanced JSON array or object starting at `start_idx`."""
    n = len(text)
    if start_idx >= n or text[start_idx] not in ("[", "{"):
        return None
    open_ch = text[start_idx]
    close_ch = "]" if open_ch == "[" else "}"
    depth = 0
    in_str = False
    escape = False
    for idx in range(start_idx, n):
        ch = text[idx]
        if in_str:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
        elif ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return (start_idx, idx + 1)
    return None


def extract_and_strip_daw_actions(text: str) -> Tuple[str, List[Dict[str, Any]]]:
    """
    Extract `daw_actions` from fenced ```daw_actions ... ``` blocks or `DAW_ACTIONS: [...]`
    annotations and strip all raw JSON blocks cleanly from prose so none leak into chat cards.
    """
    if not text:
        return ("", [])

    raw_actions: List[Dict[str, Any]] = []
    working = str(text)

    # 1. Extract & strip ```daw_actions ... ``` fenced blocks
    def _consume_fence(m: re.Match[str]) -> str:
        body = m.group(1).strip()
        if body:
            raw_actions.extend(_parse_json_actions_payload(body))
        return ""

    working = _DAW_FENCE_RE.sub(_consume_fence, working)

    # 2. Extract & strip ```json\nDAW_ACTIONS: [...]\n``` or ```\nDAW_ACTIONS: [...]\n```
    fenced_prefix_re = re.compile(
        r"```(?:json)?\s*DAW_ACTIONS\s*:\s*(.*?)```",
        re.DOTALL | re.IGNORECASE,
    )

    def _consume_fenced_prefix(m: re.Match[str]) -> str:
        body = m.group(1).strip()
        if body:
            raw_actions.extend(_parse_json_actions_payload(body))
        return ""

    working = fenced_prefix_re.sub(_consume_fenced_prefix, working)

    # 3. Extract & strip `DAW_ACTIONS:` followed by optional json fence or inline/multiline JSON
    while True:
        match = _DAW_PREFIX_RE.search(working)
        if not match:
            break
        prefix_start = match.start()
        cursor = match.end()
        # Skip whitespace after `DAW_ACTIONS:`
        while cursor < len(working) and working[cursor] in (" ", "\t", "\r", "\n"):
            cursor += 1

        # Case 3a: `DAW_ACTIONS:\n```json\n[...]\n````
        fence_after = re.match(r"```(?:json|daw[_-]actions)?\s*(.*?)```", working[cursor:], re.DOTALL | re.IGNORECASE)
        if fence_after:
            body = fence_after.group(1).strip()
            if body:
                raw_actions.extend(_parse_json_actions_payload(body))
            end_pos = cursor + fence_after.end()
            working = working[:prefix_start] + working[end_pos:]
            continue

        # Case 3b: Balanced JSON array/object
        span = _scan_balanced_json(working, cursor)
        if span is not None:
            j_start, j_end = span
            raw_actions.extend(_parse_json_actions_payload(working[j_start:j_end]))
            end_pos = j_end
            # Consume optional trailing backticks / asterisks on the same line
            while end_pos < len(working) and working[end_pos] in ("`", "*", " ", "\t"):
                end_pos += 1
            working = working[:prefix_start] + working[end_pos:]
            continue

        # Case 3c: Malformed single-line `DAW_ACTIONS: ...` — strip line to avoid raw JSON leak
        line_end = working.find("\n", prefix_start)
        if line_end == -1:
            working = working[:prefix_start]
        else:
            working = working[:prefix_start] + working[line_end + 1 :]

    cleaned = re.sub(r"\n{3,}", "\n\n", working).strip()
    return (cleaned, raw_actions)


def is_song_generation_request(message: str) -> bool:
    """Return True if the user explicitly asked to generate/compose/render a new song/beat/loop."""
    text = str(message or "").strip()
    if not text:
        return False
    return bool(_SONG_GENERATION_RE.search(text))


# =============================================================================
# Deterministic Offline Natural-Language DAW Command Parser
# =============================================================================

_CLAUSE_SPLIT_RE = re.compile(
    r"(?:\s*;\s*|\s*,\s*(?:and\s+|then\s+)?|\s+\band\b\s+|\s+\bthen\b\s+|\n+)",
    re.IGNORECASE,
)

_POLITE_PREFIX_RE = re.compile(
    r"^\s*(?:(?:please|pls|hey\s+apollo|apollo)[,\s]+|"
    r"(?:can|could|would)\s+you\s+(?:please\s+)?|"
    r"go\s+ahead\s+and\s+|let'?s\s+)+",
    re.IGNORECASE,
)

_GRID_BEAT_MAP: Dict[str, float] = {
    "1/2": 2.0,
    "half": 2.0,
    "2nd": 2.0,
    "1/4": 1.0,
    "quarter": 1.0,
    "4th": 1.0,
    "1/8": 0.5,
    "eighth": 0.5,
    "8th": 0.5,
    "1/8t": 0.3333,
    "1/16": 0.25,
    "sixteenth": 0.25,
    "16th": 0.25,
    "1/16t": 0.1667,
    "1/32": 0.125,
    "thirty-second": 0.125,
    "32nd": 0.125,
    "1/64": 0.0625,
    "64th": 0.0625,
}

_FX_KNOWN_NAMES = (
    "reverb", "delay", "echo", "compressor", "comp", "eq", "equalizer",
    "limiter", "saturation", "saturator", "distortion", "overdrive",
    "chorus", "flanger", "phaser", "filter", "lowpass", "highpass",
    "stereo imager", "imager", "maximizer", "exciter", "tape", "vinyl",
)


def _resolve_track_target(raw_track: str, daw_state: Optional[Dict[str, Any]]) -> Union[str, int]:
    """Resolve a spoken track reference against live `daw_state['tracks']` if available."""
    cleaned = re.sub(r"^\s*(?:the|my|our)\s+", "", raw_track.strip(), flags=re.IGNORECASE)
    cleaned = re.sub(r"\s+(?:track|channel|stem|bus)$", "", cleaned, flags=re.IGNORECASE).strip(" .,!?\"'")

    # Explicit numeric track index: "track 0", "#2"
    m_idx = re.match(r"^(?:track\s+|#)(\d+)$", raw_track.strip(), re.IGNORECASE)
    if m_idx:
        idx_val = int(m_idx.group(1))
        if isinstance(daw_state, dict) and isinstance(daw_state.get("tracks"), list):
            for t in daw_state["tracks"]:
                if isinstance(t, dict) and t.get("index") == idx_val and str(t.get("name", "")).strip():
                    return str(t["name"]).strip()
        return idx_val

    if not cleaned:
        return raw_track.strip()

    low = cleaned.lower()
    if isinstance(daw_state, dict) and isinstance(daw_state.get("tracks"), list):
        names = [
            str(t.get("name", "")).strip()
            for t in daw_state["tracks"]
            if isinstance(t, dict) and str(t.get("name", "")).strip()
        ]
        # 1. Exact case-insensitive match
        for nm in names:
            if nm.lower() == low:
                return nm
        # 2. Whole-word or substring match
        for nm in names:
            if re.search(rf"\b{re.escape(low)}\b", nm.lower()):
                return nm
        for nm in names:
            if low in nm.lower():
                return nm

    # Clean title-case for display consistency when daw_state has no matching track
    return " ".join(w.capitalize() if w.islower() else w for w in cleaned.split())


def _resolve_bus_target(raw_bus: Optional[str], daw_state: Optional[Dict[str, Any]]) -> str:
    if not raw_bus:
        return "master"
    cleaned = re.sub(r"^\s*(?:the|my|our)\s+", "", raw_bus.strip(), flags=re.IGNORECASE)
    cleaned = re.sub(r"\s+(?:bus|channel|track)$", "", cleaned, flags=re.IGNORECASE).strip(" .,!?\"'")
    if not cleaned or cleaned.lower() in ("master", "main", "mix", "mixbus", "output"):
        return "master"
    resolved = _resolve_track_target(cleaned, daw_state)
    return str(resolved)


def _normalize_key_str(root: str, mode: str) -> str:
    r = root.strip()
    if len(r) >= 1:
        r = r[0].upper() + r[1:]
    m = mode.strip().lower()
    if m in ("min", "m", "minor"):
        return f"{r} minor"
    if m in ("maj", "major"):
        return f"{r} major"
    return f"{r} {m}".strip()


def _parse_single_clause(clause: str, daw_state: Optional[Dict[str, Any]]) -> Optional[Dict[str, Any]]:
    text = _POLITE_PREFIX_RE.sub("", clause.strip()).strip(" .!?")
    if not text:
        return None
    low = text.lower()

    # Ignore pure questions (e.g. "what is my bpm", "how does reverb work")
    if re.match(r"^(?:what|whats|what's|how|why|which|who|where|when|is|are|do|does|explain|define|tell\s+me)\b", low):
        return None

    # ------------------------------------------------------------------
    # 1. Transport / Global
    # ------------------------------------------------------------------
    # set_bpm: "set bpm to 108", "change tempo to 112 bpm", "bump bpm to 120"
    m = re.match(
        r"^(?:set|change|adjust|update|switch|move|bump)\s+(?:the\s+)?(?:project\s+|session\s+)?(?:bpm|tempo)\s+(?:to\s+)?(\d{2,3})(?:\s*bpm)?$",
        low,
    )
    if m:
        return {"tool_name": "set_bpm", "params": {"bpm": int(m.group(1))}}

    # set_key: "change key to D minor", "set key to F# major"
    m = re.match(
        r"^(?:set|change|switch|update)\s+(?:the\s+)?(?:project\s+|session\s+|musical\s+)?key\s+(?:to\s+)?([a-g][#b]?)\s*(major|minor|maj|min|dorian|mixolydian|phrygian|lydian|pentatonic|tezeta|bati|ambassel|anchihoye)?$",
        low,
    )
    if m:
        root, mode = m.group(1), m.group(2) or "minor"
        return {"tool_name": "set_key", "params": {"key": _normalize_key_str(root, mode)}}

    # set_genre: "set genre to ethio_jazz", "change genre to boom bap"
    m = re.match(
        r"^(?:set|change|switch|update)\s+(?:the\s+)?(?:project\s+|session\s+)?genre\s+(?:to\s+)?([a-z0-9_\-\s&]{2,40})$",
        low,
    )
    if m:
        return {"tool_name": "set_genre", "params": {"genre": m.group(1).strip()}}

    # set_bars: "set bars to 16", "change length to 16 bars"
    m = re.match(
        r"^(?:set|change|update)\s+(?:the\s+)?(?:(?:bars|bar\s+count|length|arrangement)\s+(?:to\s+)?)?(\d{1,2})\s*(?:bars?)?$",
        low,
    )
    if m and ("bar" in low or "length" in low):
        return {"tool_name": "set_bars", "params": {"bars": int(m.group(1))}}

    # set_mastering_preset: "set mastering preset to Warm", "use Clean mastering preset"
    m = re.match(
        r"^(?:set|change|switch|select|apply|use)\s+(?:the\s+)?mastering\s+preset\s+(?:to\s+)?(.+)$",
        text,
        re.IGNORECASE,
    )
    if not m:
        m = re.match(
            r"^(?:use|apply|select|switch\s+to)\s+(?:the\s+)?([a-z0-9_\-\s]{2,40}?)\s+mastering\s+preset$",
            text,
            re.IGNORECASE,
        )
    if m:
        preset = m.group(1).strip(" .,!?\"'")
        if preset:
            return {"tool_name": "set_mastering_preset", "params": {"preset": preset}}

    # ------------------------------------------------------------------
    # 2. FX Controls
    # ------------------------------------------------------------------
    # set_fx_enabled: "bypass reverb on master", "turn off delay on lead", "enable compressor on drums"
    m = re.match(
        r"^(bypass|disable|turn\s+off|switch\s+off|deactivate|enable|unbypass|turn\s+on|switch\s+on|engage|activate)\s+"
        r"(?:the\s+)?([a-z0-9_\-\s]{2,32}?)(?:\s+(?:fx|effect|unit|plugin))?(?:\s+(?:on|for|in)\s+(?:the\s+)?(.+?))?$",
        low,
    )
    if m:
        verb, fx_raw, bus_raw = m.group(1), m.group(2).strip(), m.group(3)
        fx_clean = fx_raw.strip()
        # Verify it's an FX name (or has an explicit bus like "on master")
        if bus_raw or any(k in fx_clean for k in _FX_KNOWN_NAMES):
            enabled = verb.startswith(("enable", "unbypass", "turn on", "switch on", "engage", "activate"))
            bus = _resolve_bus_target(bus_raw, daw_state)
            return {"tool_name": "set_fx_enabled", "params": {"bus": bus, "fx": fx_clean, "enabled": enabled}}

    # set_fx_param:
    #   "set reverb wet on master to 0.35"
    #   "set master reverb decay to 2.5"
    #   "set compressor threshold on drums to -18 dB"
    m = re.match(
        r"^(?:set|adjust|change)\s+(?:the\s+)?(?:(master)\s+)?("
        + "|".join(re.escape(k) for k in _FX_KNOWN_NAMES)
        + r")\s+([a-z0-9_\-]+)\s+(?:(?:on|for)\s+(?:the\s+)?(.+?)\s+)?(?:to\s+)?([+-]?\d+(?:\.\d+)?)\s*(%|db|hz|ms|s)?$",
        low,
    )
    if m:
        lead_bus, fx_name, param_name, on_bus, val_str, unit = m.groups()
        val = float(val_str)
        if unit == "%":
            val = round(val / 100.0, 4)
        bus = _resolve_bus_target(on_bus or lead_bus, daw_state)
        return {
            "tool_name": "set_fx_param",
            "params": {"bus": bus, "fx": fx_name.strip(), "param": param_name.strip(), "value": val},
        }

    # ------------------------------------------------------------------
    # 3. Safe Tier 2 MIDI Edits
    # ------------------------------------------------------------------
    # transpose_track_notes:
    #   "transpose lead up 2 semitones"
    #   "transpose lead +2 semitones"
    #   "transpose bass down an octave"
    #   "pitch rhodes up 3 st"
    m = re.match(
        r"^(?:transpose|pitch|shift)\s+(?:the\s+)?(.+?)\s+(?:notes?\s+)?"
        r"(?:(up|down)\s+)?(?:by\s+)?(?:(an|a)\s+|([+-]?\d+)\s*)?(semitones?|st|half\s*steps?|octaves?)$",
        low,
    )
    if not m:
        # Also handle "transpose lead +2" without trailing unit
        m2 = re.match(
            r"^(?:transpose|pitch)\s+(?:the\s+)?(.+?)\s+(?:(up|down)\s+)?(?:by\s+)?([+-]\d+)$",
            low,
        )
        if m2:
            trk_raw, direction, num_s = m2.groups()
            semi = int(num_s)
            if direction == "down" and semi > 0:
                semi = -semi
            return {
                "tool_name": "transpose_track_notes",
                "params": {"track": _resolve_track_target(trk_raw, daw_state), "semitones": semi},
            }
    else:
        trk_raw, direction, article, num_s, unit = m.groups()
        qty = 1 if (article and not num_s) else (int(num_s) if num_s is not None else 0)
        if unit.startswith("octave"):
            qty *= 12
        if direction == "down" and qty > 0:
            qty = -qty
        elif direction == "up" and qty < 0:
            qty = abs(qty)
        if qty != 0 or num_s == "0":
            return {
                "tool_name": "transpose_track_notes",
                "params": {"track": _resolve_track_target(trk_raw, daw_state), "semitones": qty},
            }

    # quantize_track_notes:
    #   "quantize rhodes to 1/16"
    #   "quantize drums to 16th notes at 80%"
    #   "quantize bass 1/8 strength 0.75"
    m = re.match(
        r"^quantize\s+(?:the\s+)?(.+?)(?:\s+notes?)?\s+(?:to\s+)?(?:a\s+)?"
        r"(1/64|1/32|1/16t|1/16|1/8t|1/8|1/4|1/2|64th|32nd|16th|8th|4th|2nd|sixteenth|eighth|quarter|half)"
        r"(?:\s+notes?)?(?:\s+(?:at|with|strength)\s+(?:strength\s+)?(\d+(?:\.\d+)?)\s*(%)?)?$",
        low,
    )
    if m:
        trk_raw, grid_tok, str_val, pct_tok = m.groups()
        grid_beats = _GRID_BEAT_MAP.get(grid_tok, 0.25)
        strength = 1.0
        if str_val is not None:
            s_num = float(str_val)
            strength = (s_num / 100.0) if (pct_tok == "%" or s_num > 1.0) else s_num
        return {
            "tool_name": "quantize_track_notes",
            "params": {
                "track": _resolve_track_target(trk_raw, daw_state),
                "grid_beats": grid_beats,
                "strength": round(strength, 3),
            },
        }

    # scale_track_velocity:
    #   "set velocity on drums to 85%"
    #   "scale drums velocity to 85%" / "scale velocity on drums by 0.85"
    #   "increase drums velocity by 12" / "lower rhodes velocity by 15"
    m = re.match(
        r"^(?:set|scale)\s+(?:the\s+)?velocity\s+(?:on|for|of)\s+(?:the\s+)?(.+?)\s+(?:to|by)\s+(\d+(?:\.\d+)?)\s*(%)?$",
        low,
    )
    if not m:
        m = re.match(
            r"^(?:set|scale)\s+(?:the\s+)?(.+?)\s+velocity\s+(?:to|by)\s+(\d+(?:\.\d+)?)\s*(%)?$",
            low,
        )
    if m:
        trk_raw, val_s, pct = m.groups()
        v = float(val_s)
        factor = (v / 100.0) if (pct == "%" or v > 2.0) else v
        return {
            "tool_name": "scale_track_velocity",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "factor": round(factor, 3)},
        }

    m = re.match(
        r"^(increase|raise|boost|turn\s+up|decrease|lower|reduce|drop|turn\s+down)\s+(?:the\s+)?"
        r"(?:velocity\s+(?:on|for|of)\s+(?:the\s+)?(.+?)|(.+?)\s+velocity)\s+(?:by\s+)?([+-]?\d+)\s*(%)?$",
        low,
    )
    if m:
        verb, trk_a, trk_b, val_s, pct = m.groups()
        trk_raw = trk_a or trk_b or ""
        is_down = verb.startswith(("decrease", "lower", "reduce", "drop", "turn down"))
        if pct == "%":
            amt = float(val_s) / 100.0
            factor = max(0.1, 1.0 - amt) if is_down else (1.0 + amt)
            return {
                "tool_name": "scale_track_velocity",
                "params": {"track": _resolve_track_target(trk_raw, daw_state), "factor": round(factor, 3)},
            }
        delta = abs(int(val_s))
        if is_down:
            delta = -delta
        return {
            "tool_name": "scale_track_velocity",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "delta": delta},
        }

    # ------------------------------------------------------------------
    # 4. Mixer Controls
    # ------------------------------------------------------------------
    # set_track_mute: "mute bass", "unmute drums"
    m = re.match(r"^(mute|unmute)\s+(?:the\s+)?(.+)$", low)
    if m:
        verb, trk_raw = m.groups()
        return {
            "tool_name": "set_track_mute",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "muted": verb == "mute"},
        }

    # set_track_solo: "solo rhodes", "unsolo rhodes"
    m = re.match(r"^(solo|unsolo)\s+(?:the\s+)?(.+)$", low)
    if m:
        verb, trk_raw = m.groups()
        return {
            "tool_name": "set_track_solo",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "solo": verb == "solo"},
        }

    # set_track_stereo_width:
    #   "set stereo width on pad to 140%"
    #   "set pad stereo width to 1.4"
    #   "make bass mono" / "widen pad to 150%"
    m = re.match(
        r"^(?:set|adjust|change)\s+(?:the\s+)?(?:stereo\s+)?width\s+(?:on|for|of)\s+(?:the\s+)?(.+?)\s+(?:to\s+)?(\d+(?:\.\d+)?)\s*(%)?$",
        low,
    )
    if not m:
        m = re.match(
            r"^(?:set|adjust|change)\s+(?:the\s+)?(.+?)\s+(?:stereo\s+)?width\s+(?:to\s+)?(\d+(?:\.\d+)?)\s*(%)?$",
            low,
        )
    if not m:
        m = re.match(
            r"^(?:widen|narrow)\s+(?:the\s+)?(.+?)\s+(?:to\s+)?(\d+(?:\.\d+)?)\s*(%)?$",
            low,
        )
    if m:
        trk_raw, val_s, pct = m.groups()
        w = float(val_s)
        if pct == "%" or w > 2.0:
            w = w / 100.0
        return {
            "tool_name": "set_track_stereo_width",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "width": round(w, 3)},
        }

    m = re.match(r"^(?:make|set)\s+(?:the\s+)?(.+?)\s+(?:mono|width\s+mono)$", low)
    if m:
        return {
            "tool_name": "set_track_stereo_width",
            "params": {"track": _resolve_track_target(m.group(1), daw_state), "width": 0.0},
        }

    # set_track_pan:
    #   "pan keys left", "pan keys hard right", "pan keys 35% left", "pan bass center"
    #   "set pan on keys to -0.4"
    m = re.match(
        r"^pan\s+(?:the\s+)?(.+?)\s+(?:to\s+)?(?:(hard|full|slightly|a\s+bit|softly)\s+)?(left|right|center|centre|middle)$",
        low,
    )
    if m:
        trk_raw, intensity, side = m.groups()
        if side in ("center", "centre", "middle"):
            pan_val = 0.0
        else:
            mag = 0.5
            if intensity in ("hard", "full"):
                mag = 1.0
            elif intensity in ("slightly", "a bit", "softly"):
                mag = 0.25
            pan_val = -mag if side == "left" else mag
        return {
            "tool_name": "set_track_pan",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "pan": pan_val},
        }

    m = re.match(
        r"^pan\s+(?:the\s+)?(.+?)\s+(?:to\s+)?(\d+(?:\.\d+)?)\s*(%)?\s*(left|right)$",
        low,
    )
    if m:
        trk_raw, num_s, pct, side = m.groups()
        mag = float(num_s)
        if pct == "%" or mag > 1.0:
            mag = mag / 100.0
        pan_val = -mag if side == "left" else mag
        return {
            "tool_name": "set_track_pan",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "pan": round(pan_val, 3)},
        }

    m = re.match(
        r"^(?:set\s+pan\s+(?:on|for|of)\s+(?:the\s+)?(.+?)\s+(?:to\s+)?|pan\s+(?:the\s+)?(.+?)\s+(?:to\s+)?)([+-]?\d+(?:\.\d+)?)$",
        low,
    )
    if m:
        trk_raw = m.group(1) or m.group(2) or ""
        pan_val = float(m.group(3))
        return {
            "tool_name": "set_track_pan",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "pan": round(pan_val, 3)},
        }

    # set_track_volume (relative delta_db):
    #   "lower bass by 3 dB", "turn up kick +2 dB", "turn down rhodes 2.5 db", "boost drums by 1.5 dB"
    m = re.match(
        r"^(lower|turn\s+down|decrease|drop|cut|pull\s+down|reduce|bring\s+down|"
        r"raise|turn\s+up|increase|boost|push\s+up|bring\s+up)\s+"
        r"(?:the\s+)?(.+?)(?:\s+(?:volume|level|gain))?\s+(?:by\s+)?([+-]?\d+(?:\.\d+)?)\s*db$",
        low,
    )
    if m:
        verb, trk_raw, num_s = m.groups()
        mag = abs(float(num_s))
        is_down = verb.startswith(("lower", "turn down", "decrease", "drop", "cut", "pull down", "reduce", "bring down"))
        delta_db = -mag if is_down else mag
        return {
            "tool_name": "set_track_volume",
            "params": {"track": _resolve_track_target(trk_raw, daw_state), "delta_db": round(delta_db, 2)},
        }

    # set_track_volume (absolute volume_db or linear/percent volume):
    #   "set bass volume to -6 dB", "set volume on bass to 80%", "set kick gain to 0.9"
    m = re.match(
        r"^(?:set|adjust|change)\s+(?:the\s+)?(?:(?:volume|level|gain)\s+(?:on|for|of)\s+(?:the\s+)?(.+?)|(.+?)\s+(?:volume|level|gain))\s+(?:to\s+)?([+-]?\d+(?:\.\d+)?)\s*(db|%)?$",
        low,
    )
    if m:
        trk_a, trk_b, num_s, unit = m.groups()
        trk_raw = trk_a or trk_b or ""
        val = float(num_s)
        target = _resolve_track_target(trk_raw, daw_state)
        if unit == "db":
            return {"tool_name": "set_track_volume", "params": {"track": target, "volume_db": round(val, 2)}}
        if unit == "%":
            return {"tool_name": "set_track_volume", "params": {"track": target, "volume": round(val / 100.0, 3)}}
        if val < 0:
            return {"tool_name": "set_track_volume", "params": {"track": target, "volume_db": round(val, 2)}}
        return {"tool_name": "set_track_volume", "params": {"track": target, "volume": round(val, 3)}}

    return None


def infer_offline_daw_actions(
    message: str,
    daw_state: Optional[Dict[str, Any]] = None,
) -> List[Dict[str, Any]]:
    """
    Deterministic natural-language parser for studio edit commands so offline
    `ApolloLocalAdapter` reliably handles single and compound DAW edits.
    """
    text = str(message or "").strip()
    if not text:
        return []

    clauses = [c.strip() for c in _CLAUSE_SPLIT_RE.split(text) if c.strip()]
    actions: List[Dict[str, Any]] = []
    for clause in clauses:
        parsed = _parse_single_clause(clause, daw_state)
        if parsed is not None:
            actions.append(parsed)
            if len(actions) >= MAX_DAW_ACTIONS_PER_TURN:
                break
    return actions


# =============================================================================
# Slice 5A Server-Side ScorePlan, Verifier & Section-Repair Tool Executors
# =============================================================================

_VALID_SCORE_PLAN_MODES = frozenset({
    "major",
    "minor",
    "dorian",
    "phrygian",
    "lydian",
    "mixolydian",
    "locrian",
})

_VALID_TRACK_ROLES = frozenset({
    "drums",
    "bass",
    "keys",
    "lead",
    "strings",
    "fx",
    "pad",
})

_NOTE_NAMES_FLAT = ("C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B")
_KEY_TO_SEMITONE: Dict[str, int] = {
    "C": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3,
    "E": 4, "F": 5, "F#": 6, "Gb": 6, "G": 7, "G#": 8,
    "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11,
}


def _normalize_track_role(raw_role: str) -> str:
    low = str(raw_role or "").strip().lower()
    if low in _VALID_TRACK_ROLES:
        return low
    if any(k in low for k in ("drum", "perc", "kick", "snare", "hat", "kebero", "shaker")):
        return "drums"
    if any(k in low for k in ("bass", "808", "sub", "log_drum")):
        return "bass"
    if any(k in low for k in ("string", "violin", "cello", "masenqo", "orch")):
        return "strings"
    if any(k in low for k in ("pad", "atmos", "ambient", "drone", "choir")):
        return "pad"
    if any(k in low for k in ("fx", "riser", "sweep", "texture", "vinyl")):
        return "fx"
    if any(k in low for k in ("lead", "melod", "sax", "trumpet", "horn", "flute", "washint", "vocal", "whine", "solo")):
        return "lead"
    return "keys"


def _normalize_score_plan_key(raw_key: Any, fallback: str = "C") -> str:
    text = str(raw_key or "").strip()
    if not text:
        return fallback
    token = text.split()[0]
    m = re.match(r"^([A-Ga-g])(#|b)?", token)
    if not m:
        return fallback
    return m.group(1).upper() + (m.group(2) or "")


def _roman_to_chord_symbol(roman: str, root_key: str) -> str:
    from ..genre_pack_adapter import parse_roman_numeral_symbol

    parsed = parse_roman_numeral_symbol(roman)
    if parsed is None:
        return f"{root_key}m"
    semi, quality, _fn = parsed
    tonic = _KEY_TO_SEMITONE.get(root_key, 0)
    chord_root = _NOTE_NAMES_FLAT[(tonic + semi) % 12]
    return f"{chord_root}{quality}"


def _build_conditioned_score_plan_dict(
    params: Dict[str, Any],
    *,
    genre_id: Optional[str],
    runtime_spec: Optional[Dict[str, Any]],
) -> Dict[str, Any]:
    prompt = str(params.get("prompt") or "").strip() or (
        f"{(genre_id or 'modern').replace('_', ' ')} instrumental arrangement"
    )
    rhythm = (runtime_spec or {}).get("rhythm") or {}
    harmony = (runtime_spec or {}).get("harmony") or {}
    roles_cfg = (runtime_spec or {}).get("roles") or {}
    form_cfg = (runtime_spec or {}).get("form") or {}

    bpm_range = rhythm.get("bpm_range") or [85.0, 130.0]
    default_bpm = float(rhythm.get("default_bpm") or 105.0)
    raw_bpm = _to_float(params.get("bpm"))
    if raw_bpm is not None and 30.0 <= raw_bpm <= 220.0:
        bpm = raw_bpm
    else:
        bpm = default_bpm
    # Keep BPM within pack bounds when no explicit out-of-range override was forced
    if raw_bpm is None and isinstance(bpm_range, (list, tuple)) and len(bpm_range) == 2:
        bpm = max(float(bpm_range[0]), min(float(bpm_range[1]), bpm))

    pref_keys = harmony.get("preferred_keys") or ["A", "C", "D", "G"]
    default_key = _normalize_score_plan_key(pref_keys[0] if pref_keys else "A", fallback="A")
    key = _normalize_score_plan_key(params.get("key"), fallback=default_key)

    pack_mode = str(harmony.get("score_plan_mode_fallback") or "minor").strip().lower()
    raw_mode = str(params.get("mode") or "").strip().lower()
    mode = raw_mode if raw_mode in _VALID_SCORE_PLAN_MODES else (
        pack_mode if pack_mode in _VALID_SCORE_PLAN_MODES else "minor"
    )

    raw_ts = params.get("time_signature")
    if isinstance(raw_ts, (list, tuple)) and len(raw_ts) == 2:
        time_sig = [int(raw_ts[0]), int(raw_ts[1])]
    else:
        def_meter = rhythm.get("default_meter") or [4, 4]
        time_sig = [int(def_meter[0]), int(def_meter[1])]

    # Build sections honoring requested duration_bars and GenrePack form
    target_bars = _clamp_int(params.get("duration_bars"), 8, 256)
    raw_sections = form_cfg.get("sections") or []
    sections: List[Dict[str, Any]] = []
    if isinstance(raw_sections, list) and len(raw_sections) >= 2:
        for idx_s, s in enumerate(raw_sections):
            if not isinstance(s, dict):
                continue
            s_type = str(s.get("type") or "verse")
            s_name = str(s.get("name") or f"{s_type}_{idx_s + 1}")
            s_bars = max(2, int(s.get("bars") or 4))
            er = s.get("energy_range") or [0.4, 0.8]
            tr = s.get("tension_range") or [0.3, 0.8]
            energy = round((float(er[0]) + float(er[1])) / 2.0, 3)
            tension = round((float(tr[0]) + float(tr[1])) / 2.0, 3)
            sections.append({
                "name": s_name,
                "type": s_type,
                "bars": s_bars,
                "energy": max(0.0, min(1.0, energy)),
                "tension": max(0.0, min(1.0, tension)),
            })

    if len(sections) < 2:
        sections = [
            {"name": "intro", "type": "intro", "bars": 4, "energy": 0.35, "tension": 0.25},
            {"name": "verse_1", "type": "verse", "bars": 8, "energy": 0.62, "tension": 0.55},
            {"name": "chorus_1", "type": "chorus", "bars": 8, "energy": 0.88, "tension": 0.85},
            {"name": "outro", "type": "outro", "bars": 4, "energy": 0.30, "tension": 0.20},
        ]

    if target_bars is not None:
        current_total = sum(int(s["bars"]) for s in sections)
        if current_total != target_bars:
            if target_bars <= 16:
                half = max(4, target_bars // 2)
                rem = max(4, target_bars - half)
                sections = [
                    {"name": "verse_1", "type": "verse", "bars": half, "energy": 0.55, "tension": 0.40},
                    {"name": "chorus_1", "type": "chorus", "bars": rem, "energy": 0.88, "tension": 0.85},
                ]
            else:
                delta = target_bars - current_total
                if delta > 0:
                    sections[-1]["bars"] = int(sections[-1]["bars"]) + delta
                else:
                    # Proportionally shrink while keeping >= 2 bars per section
                    trimmed: List[Dict[str, Any]] = []
                    acc = 0
                    for sec in sections:
                        if acc >= target_bars:
                            break
                        take = min(int(sec["bars"]), target_bars - acc)
                        if take >= 2:
                            copy_s = dict(sec)
                            copy_s["bars"] = take
                            trimmed.append(copy_s)
                            acc += take
                    if acc < target_bars and trimmed:
                        trimmed[-1]["bars"] = int(trimmed[-1]["bars"]) + (target_bars - acc)
                    if len(trimmed) >= 2:
                        sections = trimmed

    total_bars = sum(int(s["bars"]) for s in sections)

    # Build bar-level tension_curve with guaranteed dynamic arc (std >= 0.12)
    tension_curve: List[float] = []
    for sec in sections:
        base_t = float(sec.get("tension", 0.5))
        s_bars = int(sec["bars"])
        for b_idx in range(s_bars):
            ramp = 0.04 * (b_idx / float(max(1, s_bars - 1))) if s_bars > 1 else 0.0
            tension_curve.append(round(max(0.05, min(0.98, base_t + ramp)), 3))
    if len(tension_curve) >= 2:
        mean_t = sum(tension_curve) / float(len(tension_curve))
        var_t = sum((v - mean_t) ** 2 for v in tension_curve) / float(len(tension_curve))
        if math.sqrt(var_t) < 0.10:
            n_tc = len(tension_curve)
            tension_curve = [
                round(0.25 + 0.65 * math.sin(math.pi * (i + 0.5) / float(n_tc)), 3)
                for i in range(n_tc)
            ]

    # Build chord_map (>= 1 chord every 2 bars, >= 2 distinct chords) from pack section_cycles
    section_cycles = harmony.get("section_cycles") or {}
    verse_romans = (section_cycles.get("verse") or [["i", "IV", "bVI", "V"]])[0]
    chorus_romans = (section_cycles.get("chorus") or [["bVI", "bVII", "i", "V"]])[0]
    chord_map: List[Dict[str, Any]] = []
    bar_cursor = 1
    for sec in sections:
        s_type = str(sec.get("type") or "verse")
        s_bars = int(sec["bars"])
        cycle = chorus_romans if s_type in ("chorus", "drop") else verse_romans
        if not cycle:
            cycle = ["i", "IV", "bVI", "V"]
        for offset in range(0, s_bars, 2):
            roman = str(cycle[(offset // 2) % len(cycle)])
            chord_map.append({
                "bar": bar_cursor + offset,
                "chord": _roman_to_chord_symbol(roman, key),
            })
        bar_cursor += s_bars

    # Guarantee >= 2 distinct chords
    if len({c["chord"] for c in chord_map}) < 2 and len(chord_map) >= 2:
        chord_map[-1]["chord"] = _roman_to_chord_symbol("V7", key)

    # Build GenrePack-faithful tracks (covering mandatory roles & mandatory instruments, avoiding forbidden)
    forbidden_inst = {str(x).strip().lower() for x in (roles_cfg.get("forbidden_instruments") or [])}
    forbidden_drums = {str(x).strip().lower() for x in (roles_cfg.get("forbidden_drums") or [])}
    forbidden_all = forbidden_inst | forbidden_drums
    role_specs = roles_cfg.get("role_specs") or {}
    mandatory_roles = list(roles_cfg.get("mandatory_roles") or ["drums", "bass", "keys"])
    optional_roles = list(roles_cfg.get("optional_roles") or ["lead"])
    mandatory_instruments = list(roles_cfg.get("mandatory_instruments") or [])

    tracks: List[Dict[str, Any]] = []
    used_instruments: set[str] = set()
    used_roles: set[str] = set()

    ordered_roles = list(dict.fromkeys([*mandatory_roles, *optional_roles[:2]]))
    for raw_r in ordered_roles:
        norm_r = _normalize_track_role(raw_r)
        rspec = role_specs.get(raw_r) or role_specs.get(norm_r) or {}
        inst = str(rspec.get("default_instrument") or "").strip()
        if not inst or inst.lower() in forbidden_all:
            fallback_insts = {
                "drums": "drum_kit",
                "bass": "bass",
                "keys": "rhodes",
                "lead": "synth_lead",
                "strings": "strings",
                "pad": "warm_pad",
                "fx": "fx_riser",
            }
            inst = fallback_insts.get(norm_r, "piano")
        if inst.lower() in used_instruments:
            continue
        track_entry: Dict[str, Any] = {
            "role": norm_r,
            "instrument": inst,
        }
        hints = rspec.get("pattern_hints") or []
        if hints:
            track_entry["pattern_hint"] = str(hints[0])
        if rspec.get("default_octave") is not None:
            track_entry["octave"] = int(rspec["default_octave"])
        dr = rspec.get("density_range")
        if isinstance(dr, (list, tuple)) and len(dr) == 2:
            track_entry["density"] = round((float(dr[0]) + float(dr[1])) / 2.0, 3)
        tracks.append(track_entry)
        used_instruments.add(inst.lower())
        used_roles.add(norm_r)

    # Ensure every mandatory instrument appears explicitly on a track
    for req_inst in mandatory_instruments:
        clean_req = str(req_inst or "").strip()
        if not clean_req or clean_req.lower() in used_instruments or clean_req.lower() in forbidden_all:
            continue
        req_role = _normalize_track_role(clean_req)
        rspec = role_specs.get(req_role) or {}
        track_entry = {
            "role": req_role,
            "instrument": clean_req,
        }
        hints = rspec.get("pattern_hints") or []
        if hints:
            track_entry["pattern_hint"] = str(hints[0])
        tracks.append(track_entry)
        used_instruments.add(clean_req.lower())
        used_roles.add(req_role)

    if len(tracks) < 2:
        if "drums" not in used_roles and bool(roles_cfg.get("requires_drums", True)):
            tracks.append({"role": "drums", "instrument": "drum_kit"})
        if "bass" not in used_roles:
            tracks.append({"role": "bass", "instrument": "bass"})
        if len(tracks) < 2:
            tracks.append({"role": "keys", "instrument": "rhodes"})

    # Mastering from pack mix_targets
    mix_targets = form_cfg.get("mix_targets") or {}
    lufs_r = mix_targets.get("target_lufs_range") or [-14.0, -10.0]
    bright_r = mix_targets.get("brightness_range") or [0.35, 0.70]
    warm_r = mix_targets.get("warmth_range") or [0.45, 0.85]
    target_lufs = round(max(-30.0, min(-6.0, (float(lufs_r[0]) + float(lufs_r[1])) / 2.0)), 2)
    mastering: Dict[str, Any] = {
        "target_lufs": target_lufs,
        "brightness_target": round((float(bright_r[0]) + float(bright_r[1])) / 2.0, 3),
        "warmth_target": round((float(warm_r[0]) + float(warm_r[1])) / 2.0, 3),
    }
    if mix_targets.get("production_preset"):
        mastering["production_preset"] = str(mix_targets["production_preset"])

    # Constraints
    raw_uc = params.get("constraints")
    user_constraints: Dict[str, Any] = raw_uc if isinstance(raw_uc, dict) else {}
    avoid_inst_list = list(dict.fromkeys([
        *(str(x) for x in (roles_cfg.get("forbidden_instruments") or []) if str(x).strip()),
        *(str(x) for x in (user_constraints.get("avoid_instruments") or []) if str(x).strip()),
    ]))
    avoid_drum_list = list(dict.fromkeys([
        *(str(x) for x in (roles_cfg.get("forbidden_drums") or []) if str(x).strip()),
        *(str(x) for x in (user_constraints.get("avoid_drums") or []) if str(x).strip()),
    ]))
    constraints: Optional[Dict[str, Any]] = None
    if avoid_inst_list or avoid_drum_list or user_constraints.get("max_polyphony"):
        constraints = {}
        if avoid_inst_list:
            constraints["avoid_instruments"] = avoid_inst_list
        if avoid_drum_list:
            constraints["avoid_drums"] = avoid_drum_list
        if user_constraints.get("max_polyphony"):
            constraints["max_polyphony"] = max(1, int(user_constraints["max_polyphony"]))

    plan_dict: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": prompt,
        "bpm": round(float(bpm), 2),
        "key": key,
        "mode": mode,
        "time_signature": time_sig,
        "genre": genre_id or str(params.get("genre") or "pop"),
        "duration_bars": total_bars,
        "sections": sections,
        "chord_map": chord_map,
        "tension_curve": tension_curve,
        "tracks": tracks,
        "mastering": mastering,
    }
    if params.get("mood"):
        plan_dict["mood"] = str(params["mood"])
    if params.get("seed") is not None:
        plan_dict["seed"] = int(params["seed"])
    if constraints:
        plan_dict["constraints"] = constraints
    return plan_dict


def _compute_plan_canonical_hash(plan_dict: Dict[str, Any]) -> str:
    import hashlib

    raw = json.dumps(plan_dict, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
    return hashlib.sha256(raw.encode("utf-8")).hexdigest()


def sanitize_and_validate_synth_macros(
    raw_synth_macros: Any,
    *,
    plan_hash: Optional[str] = None,
) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    """Validate optional ``synth_macros_v1`` sidecar payload gracefully.

    Returns ``(validated_dict_or_none, diagnostic_warnings)``. Never raises; malformed
    tracks or payloads are dropped/sanitized with clear warnings so generation never fails.
    """
    if raw_synth_macros is None:
        return None, []

    warnings: List[str] = []
    payload: Any = raw_synth_macros
    if isinstance(payload, str):
        text = payload.strip()
        if not text:
            return None, []
        try:
            payload = json.loads(text)
        except json.JSONDecodeError as exc:
            return None, [f"synth_macros dropped: invalid JSON ({exc})"]

    if hasattr(payload, "to_schema_dict") and callable(payload.to_schema_dict):
        try:
            payload = payload.to_schema_dict()
        except Exception as exc:
            return None, [f"synth_macros dropped: failed to serialize model ({exc})"]

    if not isinstance(payload, dict):
        return None, [f"synth_macros dropped: expected dict, got {type(payload).__name__}"]

    try:
        from apollo_colab_kit.schemas.synth_macros import (
            TrackSynthMacrosV1,
            validate_synth_macros,
        )
    except Exception as exc:
        return None, [f"synth_macros skipped: schema validator unavailable ({exc})"]

    candidate = dict(payload)
    candidate.setdefault("schema_version", "synth_macros_v1")
    if plan_hash and not candidate.get("plan_hash"):
        candidate["plan_hash"] = plan_hash

    try:
        validated = validate_synth_macros(candidate)
        if not validated.tracks:
            return None, ["synth_macros dropped: tracks list is empty"]
        return validated.to_schema_dict(), warnings
    except Exception as exc:
        warnings.append(f"synth_macros strict validation failed; sanitizing tracks ({exc})")

    # Graceful per-track fallback sanitization: retain strictly valid tracks, drop invalid ones
    raw_tracks = candidate.get("tracks")
    if not isinstance(raw_tracks, list) or not raw_tracks:
        warnings.append("synth_macros dropped: missing or non-list tracks")
        return None, warnings

    valid_tracks: List[Dict[str, Any]] = []
    for idx, raw_tr in enumerate(raw_tracks):
        if not isinstance(raw_tr, dict):
            warnings.append(f"synth_macros.tracks[{idx}] dropped: expected dict")
            continue
        tr_cand = dict(raw_tr)
        # Bound overlong rationale cleanly if that is the only issue? Keep strict check first.
        try:
            tr_obj = TrackSynthMacrosV1.model_validate(tr_cand)
            valid_tracks.append(tr_obj.to_schema_dict())
        except Exception as tr_exc:
            warnings.append(f"synth_macros.tracks[{idx}] dropped: {tr_exc}")

    if not valid_tracks:
        warnings.append("synth_macros dropped: no valid tracks remained after sanitization")
        return None, warnings

    rebuilt: Dict[str, Any] = {
        "schema_version": "synth_macros_v1",
        "tracks": valid_tracks,
    }
    if plan_hash:
        rebuilt["plan_hash"] = plan_hash
    elif isinstance(candidate.get("plan_hash"), str) and candidate["plan_hash"].strip():
        rebuilt["plan_hash"] = candidate["plan_hash"].strip()

    try:
        validated_rebuilt = validate_synth_macros(rebuilt)
        return validated_rebuilt.to_schema_dict(), warnings
    except Exception as final_exc:
        warnings.append(f"synth_macros dropped after sanitization: {final_exc}")
        return None, warnings


def sanitize_and_validate_custom_motifs(
    raw_custom_motifs: Any,
    *,
    key: str = "C",
    mode: str = "minor",
    chord_symbols: Sequence[str] = (),
    genre: str = "",
    plan_hash: Optional[str] = None,
) -> Tuple[Optional[Dict[str, Any]], Optional[Dict[str, Any]], List[str]]:
    """Validate and MIR-repair optional ``custom_motifs_v1`` sidecar payload gracefully.

    Returns ``(validated_dict_or_none, motif_diagnostics_or_none, diagnostic_warnings)``.
    Never raises; malformed motifs are dropped/sanitized gracefully so generation never fails.
    """
    if raw_custom_motifs is None:
        return None, None, []

    warnings: List[str] = []
    payload: Any = raw_custom_motifs
    if isinstance(payload, str):
        text = payload.strip()
        if not text:
            return None, None, []
        try:
            payload = json.loads(text)
        except json.JSONDecodeError as exc:
            return None, None, [f"custom_motifs dropped: invalid JSON ({exc})"]

    if hasattr(payload, "to_schema_dict") and callable(payload.to_schema_dict):
        try:
            payload = payload.to_schema_dict()
        except Exception as exc:
            return None, None, [f"custom_motifs dropped: failed to serialize model ({exc})"]
    elif hasattr(payload, "model_dump") and callable(payload.model_dump):
        try:
            payload = payload.model_dump(mode="json", exclude_none=True)
        except Exception as exc:
            return None, None, [f"custom_motifs dropped: failed to dump model ({exc})"]

    if not isinstance(payload, dict):
        return None, None, [f"custom_motifs dropped: expected dict, got {type(payload).__name__}"]

    try:
        import importlib

        cm_mod = importlib.import_module("apollo_colab_kit.schemas.custom_motifs")
        validate_cm = getattr(cm_mod, "validate_custom_motifs")
    except Exception as exc:
        return None, None, [f"custom_motifs skipped: schema module unavailable ({exc})"]

    candidate = dict(payload)
    candidate.setdefault("schema_version", "custom_motifs_v1")
    if plan_hash and not candidate.get("plan_hash"):
        candidate["plan_hash"] = plan_hash

    validated_model: Any = None
    try:
        validated_model = validate_cm(candidate)
    except Exception as exc:
        warnings.append(f"custom_motifs strict validation failed; sanitizing motifs ({exc})")
        raw_motifs = candidate.get("motifs")
        if not isinstance(raw_motifs, list) or not raw_motifs:
            warnings.append("custom_motifs dropped: missing or non-list motifs")
            return None, None, warnings

        valid_motifs: List[Dict[str, Any]] = []
        for idx, raw_m in enumerate(raw_motifs):
            if not isinstance(raw_m, dict):
                warnings.append(f"custom_motifs.motifs[{idx}] dropped: expected dict")
                continue
            try:
                single = validate_cm({"schema_version": "custom_motifs_v1", "motifs": [raw_m]})
                single_dump = (
                    single.to_schema_dict()
                    if hasattr(single, "to_schema_dict")
                    else single.model_dump(mode="json", exclude_none=True)
                )
                for m_out in single_dump.get("motifs") or []:
                    valid_motifs.append(m_out)
            except Exception as m_exc:
                warnings.append(f"custom_motifs.motifs[{idx}] dropped: {m_exc}")

        if not valid_motifs:
            warnings.append("custom_motifs dropped: no valid motifs remained after sanitization")
            return None, None, warnings

        rebuilt_cm: Dict[str, Any] = {
            "schema_version": "custom_motifs_v1",
            "motifs": valid_motifs,
        }
        if plan_hash:
            rebuilt_cm["plan_hash"] = plan_hash
        elif isinstance(candidate.get("plan_hash"), str) and candidate["plan_hash"].strip():
            rebuilt_cm["plan_hash"] = candidate["plan_hash"].strip()
        try:
            validated_model = validate_cm(rebuilt_cm)
        except Exception as final_exc:
            warnings.append(f"custom_motifs dropped after sanitization: {final_exc}")
            return None, None, warnings

    # Optional MIR smart guardrails repair pass
    motif_report: Optional[Dict[str, Any]] = None
    repaired_model = validated_model
    try:
        import importlib

        mv_mod = importlib.import_module("apollo_colab_kit.verifiers.motif_verifier")
        verify_fn = getattr(mv_mod, "verify_and_repair_motifs")
        repaired_model, raw_report = verify_fn(
            validated_model,
            key=str(key or "C"),
            mode=str(mode or "minor"),
            chord_symbols=tuple(str(c) for c in chord_symbols if str(c or "").strip()),
            genre=str(genre or ""),
        )
        if isinstance(raw_report, dict):
            motif_report = dict(raw_report)
    except Exception as mv_exc:
        warnings.append(f"motif_verifier skipped ({mv_exc})")

    serialized = (
        repaired_model.to_schema_dict()
        if hasattr(repaired_model, "to_schema_dict")
        else repaired_model.model_dump(mode="json", exclude_none=True)
    )
    if not isinstance(serialized, dict) or not serialized.get("motifs"):
        return None, motif_report, warnings

    return serialized, motif_report, warnings


def execute_author_score_plan(params: Dict[str, Any]) -> Dict[str, Any]:
    """
    Server-side executor for ``author_score_plan`` (policy="auto").
    Builds and/or strictly validates a ``ScorePlanV1`` conditioned by the active
    Tier-1 ``GenrePack v1`` brief via ``multimodal_gen.genre_pack_adapter``,
    and validates optional ``custom_motifs`` (``custom_motifs_v1``) and
    ``synth_macros`` (``synth_macros_v1``) sidecars gracefully without ever
    failing generation on invalid sidecar fields.
    """
    from apollo_colab_kit.schemas.score_plan import validate_score_plan
    from ..genre_pack_adapter import (
        compile_frontier_brief,
        detect_genre_from_prompt,
        get_runtime_spec,
        resolve_pack,
    )

    if not isinstance(params, dict):
        return {"status": "error", "tool_name": "author_score_plan", "policy": "auto", "error": "params must be a dict"}

    raw_plan = params.get("score_plan") if isinstance(params.get("score_plan"), dict) else None
    prompt_text = str(params.get("prompt") or (raw_plan.get("prompt") if raw_plan else "") or "").strip()
    genre_hint = str(params.get("genre") or (raw_plan.get("genre") if raw_plan else "") or "").strip()

    resolved_genre = detect_genre_from_prompt(prompt_text, genre_hint=genre_hint or None)
    pack = resolve_pack(resolved_genre or genre_hint) if (resolved_genre or genre_hint) else None
    canonical_genre = str(pack.id) if pack is not None else (resolved_genre or genre_hint or "pop")
    tier1_brief = compile_frontier_brief(canonical_genre) or ""
    runtime_spec = get_runtime_spec(canonical_genre)

    candidate: Dict[str, Any]
    if raw_plan is not None:
        candidate = dict(raw_plan)
        candidate.setdefault("schema_version", "score_plan_v1")
        if canonical_genre and not candidate.get("genre"):
            candidate["genre"] = canonical_genre
        if prompt_text and not candidate.get("prompt"):
            candidate["prompt"] = prompt_text
    else:
        candidate = _build_conditioned_score_plan_dict(
            params,
            genre_id=canonical_genre,
            runtime_spec=runtime_spec,
        )

    try:
        validated = validate_score_plan(candidate)
    except Exception as exc:
        return {
            "status": "error",
            "tool_name": "author_score_plan",
            "policy": "auto",
            "genre_id": canonical_genre,
            "genre_pack_resolved": pack is not None,
            "tier1_brief": tier1_brief,
            "error": str(exc),
        }

    plan_dict = validated.to_schema_dict()
    plan_hash = _compute_plan_canonical_hash(plan_dict)
    chord_symbols = [
        str(cm.get("chord"))
        for cm in (plan_dict.get("chord_map") or [])
        if isinstance(cm, dict) and cm.get("chord")
    ]

    sidecar_warnings: List[str] = []
    validated_custom_motifs: Optional[Dict[str, Any]] = None
    motif_diagnostics: Optional[Dict[str, Any]] = None
    if "custom_motifs" in params and params["custom_motifs"] is not None:
        validated_custom_motifs, motif_diagnostics, cm_warns = sanitize_and_validate_custom_motifs(
            params["custom_motifs"],
            key=str(plan_dict.get("key") or "C"),
            mode=str(plan_dict.get("mode") or "minor"),
            chord_symbols=chord_symbols,
            genre=canonical_genre,
            plan_hash=plan_hash,
        )
        sidecar_warnings.extend(cm_warns)

    validated_synth_macros: Optional[Dict[str, Any]] = None
    if "synth_macros" in params and params["synth_macros"] is not None:
        validated_synth_macros, sm_warns = sanitize_and_validate_synth_macros(
            params["synth_macros"],
            plan_hash=plan_hash,
        )
        sidecar_warnings.extend(sm_warns)

    result_out: Dict[str, Any] = {
        "status": "ok",
        "tool_name": "author_score_plan",
        "policy": "auto",
        "genre_id": canonical_genre,
        "genre_pack_resolved": pack is not None,
        "tier1_brief": tier1_brief,
        "score_plan": plan_dict,
    }
    if validated_custom_motifs is not None:
        result_out["custom_motifs"] = validated_custom_motifs
    if motif_diagnostics is not None:
        result_out["motif_diagnostics"] = motif_diagnostics
    if validated_synth_macros is not None:
        result_out["synth_macros"] = validated_synth_macros
    if sidecar_warnings:
        result_out["warnings"] = sidecar_warnings
    return result_out


def execute_verify_score_plan_and_midi(params: Dict[str, Any]) -> Dict[str, Any]:
    """
    Server-side executor for ``verify_score_plan_and_midi`` (policy="auto").
    Runs ``apollo_colab_kit.verifiers.rewards.evaluate_with_diagnostics()`` and
    returns a ``VerifierDiagnosticV1`` dict.
    """
    from apollo_colab_kit.verifiers.rewards import evaluate_with_diagnostics

    if not isinstance(params, dict):
        return {
            "status": "error",
            "tool_name": "verify_score_plan_and_midi",
            "policy": "auto",
            "error": "params must be a dict",
        }

    plan = params.get("score_plan") if "score_plan" in params else params.get("plan")
    if plan is None:
        return {
            "status": "error",
            "tool_name": "verify_score_plan_and_midi",
            "policy": "auto",
            "error": "score_plan is required",
        }

    midi_path = params.get("midi_path") or None
    if isinstance(midi_path, str) and midi_path.strip() and not Path(midi_path).exists():
        return {
            "status": "error",
            "tool_name": "verify_score_plan_and_midi",
            "policy": "auto",
            "error": f"midi_path does not exist: {midi_path}",
        }

    try:
        score, diags = evaluate_with_diagnostics(
            plan,
            midi_path=midi_path,
            genre=str(params["genre"]) if params.get("genre") else None,
            key=str(params["key"]) if params.get("key") else None,
            scale=str(params["scale"]) if params.get("scale") else None,
            tempo=float(params["tempo"]) if params.get("tempo") is not None else None,
            plan_id=str(params["plan_id"]) if params.get("plan_id") else None,
        )
        diag = diags[0]
        return {
            "status": "ok",
            "tool_name": "verify_score_plan_and_midi",
            "policy": "auto",
            "composite_reward": round(float(score), 6),
            "hard_gate_passed": bool(diag.hard_gate_passed),
            "verifier_diagnostic": diag.to_schema_dict(),
        }
    except Exception as exc:
        return {
            "status": "error",
            "tool_name": "verify_score_plan_and_midi",
            "policy": "auto",
            "error": str(exc),
        }


def execute_regenerate_section(
    params: Dict[str, Any],
    *,
    regenerator_fn: Optional[Callable[..., Dict[str, Any]]] = None,
) -> Dict[str, Any]:
    """
    Server-side executor for ``regenerate_section`` (policy="one_click").
    Delegates bar- and track-scoped repair cleanly to
    ``multimodal_gen.server.section_regenerator.regenerate_section``.
    """
    if not isinstance(params, dict):
        return {
            "status": "error",
            "tool_name": "regenerate_section",
            "policy": "one_click",
            "error": "params must be a dict",
        }

    src_midi = str(params.get("source_midi_path") or params.get("midi_path") or "").strip()
    if not src_midi:
        return {
            "status": "error",
            "tool_name": "regenerate_section",
            "policy": "one_click",
            "error": "source_midi_path is required",
        }
    start_bar = _clamp_int(params.get("start_bar"), 0, 255)
    end_bar = _clamp_int(params.get("end_bar"), 1, 256)
    if start_bar is None or end_bar is None or end_bar <= start_bar:
        return {
            "status": "error",
            "tool_name": "regenerate_section",
            "policy": "one_click",
            "error": "valid start_bar < end_bar is required",
        }

    out_dir = str(params.get("output_dir") or "").strip() or str(Path(src_midi).parent)
    raw_tracks = params.get("target_tracks") if "target_tracks" in params else params.get("tracks")
    target_tracks = [str(t).strip() for t in (raw_tracks or []) if str(t).strip()] if isinstance(raw_tracks, (list, tuple)) else []

    fn = regenerator_fn
    if fn is None:
        from ..server.section_regenerator import regenerate_section as _regen_fn

        fn = _regen_fn

    try:
        res = fn(
            source_midi_path=src_midi,
            start_bar=start_bar,
            end_bar=end_bar,
            output_dir=out_dir,
            target_tracks=target_tracks,
            prompt=str(params.get("prompt") or ""),
            genre=str(params.get("genre") or ""),
            bpm=int(params.get("bpm") or 0),
            key=str(params.get("key") or ""),
            mode=str(params.get("mode") or ""),
            seed=int(params["seed"]) if params.get("seed") is not None else None,
            render_audio=bool(params.get("render_audio", False)),
        )
        return {
            "status": "ok",
            "tool_name": "regenerate_section",
            "policy": "one_click",
            "result": res,
        }
    except Exception as exc:
        return {
            "status": "error",
            "tool_name": "regenerate_section",
            "policy": "one_click",
            "error": str(exc),
        }


def execute_compose_genre_mix(params: Dict[str, Any]) -> Dict[str, Any]:
    """
    Server-side executor for ``compose_genre_mix`` (policy="auto").
    Builds and validates a Role-Slot ``GenreMixRecipeV1`` via
    ``apollo_colab_kit.genre_mix`` / ``multimodal_gen.genre_pack_adapter``,
    returning merged pack metadata and its compiled Tier-1 frontier brief.
    """
    import importlib

    if not isinstance(params, dict):
        return {
            "status": "error",
            "tool_name": "compose_genre_mix",
            "policy": "auto",
            "error": "params must be a dict",
        }

    base_genre = str(params.get("base_genre") or params.get("genre") or "").strip()
    if not base_genre:
        return {
            "status": "error",
            "tool_name": "compose_genre_mix",
            "policy": "auto",
            "error": "base_genre is required",
        }

    recipe_payload: Dict[str, Any] = {
        "schema_version": "genre_mix_v1",
        "base_genre": base_genre,
    }
    if isinstance(params.get("slots"), dict) and params["slots"]:
        recipe_payload["slots"] = dict(params["slots"])
    if isinstance(params.get("blend_weights"), dict) and params["blend_weights"]:
        recipe_payload["blend_weights"] = dict(params["blend_weights"])
    if params.get("display_name"):
        recipe_payload["display_name"] = str(params["display_name"]).strip()
    if params.get("mix_id"):
        recipe_payload["mix_id"] = str(params["mix_id"]).strip()

    try:
        genre_mix_mod = importlib.import_module("apollo_colab_kit.genre_mix")
        validate_fn = getattr(genre_mix_mod, "validate_genre_mix_recipe")
        compose_fn = getattr(genre_mix_mod, "compose_genre_mix")
        recipe_obj = validate_fn(recipe_payload)
        merged_pack = compose_fn(recipe_obj)
    except Exception as exc:
        return {
            "status": "error",
            "tool_name": "compose_genre_mix",
            "policy": "auto",
            "base_genre": base_genre,
            "error": str(exc),
        }

    # Compile Tier-1 brief via genre_pack_adapter (supports GenreMixRecipeV1/dict or GenrePackV1)
    tier1_brief = ""
    try:
        from .. import genre_pack_adapter as _gpa

        brief_fn = getattr(_gpa, "compile_frontier_brief", None)
        if callable(brief_fn):
            raw_brief = brief_fn(recipe_obj)
            if isinstance(raw_brief, str) and raw_brief.strip():
                tier1_brief = raw_brief
            else:
                raw_fallback = brief_fn(base_genre)
                if isinstance(raw_fallback, str):
                    tier1_brief = raw_fallback
    except Exception:
        tier1_brief = ""

    soft_targets_summary: Dict[str, Any] = {}
    verifiers_obj = getattr(merged_pack, "verifiers", None)
    if verifiers_obj is not None and isinstance(getattr(verifiers_obj, "soft_targets", None), dict):
        for k, band in verifiers_obj.soft_targets.items():
            if hasattr(band, "model_dump"):
                soft_targets_summary[str(k)] = band.model_dump(mode="json")
            elif isinstance(band, dict):
                soft_targets_summary[str(k)] = dict(band)

    rhythm_obj = getattr(merged_pack, "rhythm", None)
    harmony_obj = getattr(merged_pack, "harmony", None)
    roles_obj = getattr(merged_pack, "roles", None)

    merged_summary: Dict[str, Any] = {
        "id": str(getattr(merged_pack, "id", base_genre)),
        "version": str(getattr(merged_pack, "version", "1.0.0")),
        "display_name": str(getattr(merged_pack, "display_name", base_genre)),
        "bpm_range": list(getattr(rhythm_obj, "bpm_range", (85.0, 130.0))) if rhythm_obj is not None else [85.0, 130.0],
        "default_bpm": float(getattr(rhythm_obj, "default_bpm", 105.0)) if rhythm_obj is not None else 105.0,
        "default_meter": list(getattr(rhythm_obj, "default_meter", (4, 4))) if rhythm_obj is not None else [4, 4],
        "feel": str(getattr(rhythm_obj, "feel", "straight")) if rhythm_obj is not None else "straight",
        "preferred_keys": list(getattr(harmony_obj, "preferred_keys", [])) if harmony_obj is not None else [],
        "primary_scale": str(getattr(getattr(merged_pack, "primary_scale", None), "name", "")),
        "mandatory_roles": list(getattr(roles_obj, "mandatory_roles", [])) if roles_obj is not None else [],
        "mandatory_instruments": list(getattr(roles_obj, "mandatory_instruments", [])) if roles_obj is not None else [],
        "forbidden_instruments": list(getattr(roles_obj, "forbidden_instruments", [])) if roles_obj is not None else [],
        "soft_targets": soft_targets_summary,
    }

    slots_out: Dict[str, str] = {}
    if getattr(recipe_obj, "slots", None) is not None:
        raw_s = recipe_obj.slots.model_dump(exclude_none=True)
        slots_out = {str(k): str(v) for k, v in raw_s.items()}
    weights_out: Dict[str, float] = {}
    if getattr(recipe_obj, "blend_weights", None):
        weights_out = {str(k): float(v) for k, v in recipe_obj.blend_weights.items()}

    return {
        "status": "ok",
        "tool_name": "compose_genre_mix",
        "policy": "auto",
        "mix_id": merged_summary["id"],
        "display_name": merged_summary["display_name"],
        "base_genre": base_genre,
        "slots": slots_out,
        "blend_weights": weights_out,
        "merged_pack": merged_summary,
        "tier1_brief": tier1_brief,
    }


def execute_orchestrate_vocal_overdub(
    params: Dict[str, Any],
    *,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
) -> Dict[str, Any]:
    """
    Server-side executor for ``orchestrate_vocal_overdub`` (policy="one_click").
    Runs the 4-specialist vocal overdub orchestrator in either reactive WAV
    analysis mode or proactive ``vocal_ready`` mode.
    """
    from .vocal_orchestrator import orchestrate_vocal_overdub as _orchestrate_fn

    if not isinstance(params, dict):
        return {
            "status": "error",
            "tool_name": "orchestrate_vocal_overdub",
            "policy": "one_click",
            "error": "params must be a dict",
        }

    wav_path = str(params.get("wav_path") or "").strip() or None
    genre_id = str(params.get("genre_id") or params.get("genre") or "pop").strip() or "pop"
    raw_bpm = _to_float(params.get("bpm"))
    bpm = raw_bpm if (raw_bpm is not None and raw_bpm > 0.0) else 120.0

    ts: Tuple[int, int] = (4, 4)
    raw_ts = params.get("time_signature")
    if isinstance(raw_ts, (list, tuple)) and len(raw_ts) == 2:
        t0 = _clamp_int(raw_ts[0], 1, 32)
        t1 = _clamp_int(raw_ts[1], 1, 32)
        if t0 is not None and t1 is not None:
            ts = (t0, t1)

    total_bars = _clamp_int(
        params.get("total_bars") if "total_bars" in params else params.get("bars"),
        4,
        256,
    )
    score_plan = params.get("score_plan") if isinstance(params.get("score_plan"), dict) else None
    daw_state = params.get("daw_state") if isinstance(params.get("daw_state"), dict) else None
    vocal_pocket = params.get("vocal_pocket")

    try:
        res = _orchestrate_fn(
            wav_path=wav_path,
            genre_id=genre_id,
            bpm=bpm,
            time_signature=ts,
            total_bars=total_bars,
            score_plan=score_plan,
            daw_state=daw_state,
            vocal_pocket=vocal_pocket,
            settings_store=settings_store,
            agency_mode=agency_mode,
            enabled_tool_ids=enabled_tool_ids,
        )
        return {
            "tool_name": "orchestrate_vocal_overdub",
            "policy": "one_click",
            **res,
        }
    except Exception as exc:
        return {
            "status": "error",
            "tool_name": "orchestrate_vocal_overdub",
            "policy": "one_click",
            "error": str(exc),
        }


def execute_server_tool(
    tool_name: str,
    params: Dict[str, Any],
    *,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
    regenerator_fn: Optional[Callable[..., Dict[str, Any]]] = None,
) -> Dict[str, Any]:
    """
    Validate permissions & arguments and dispatch a server bridge tool:
    - Slice 5A: ``author_score_plan``, ``verify_score_plan_and_midi``, ``regenerate_section``
    - Slice 5B: ``compose_genre_mix``, ``orchestrate_vocal_overdub``
    """
    norm_name = str(tool_name or "").strip().lower()
    if norm_name not in SERVER_BRIDGE_TOOLS:
        return {"status": "error", "tool_name": norm_name, "error": f"Unsupported server tool '{norm_name}'"}

    spec = DAW_TOOL_SPECS[norm_name]
    agency = AgencyMode.parse(agency_mode)

    if enabled_tool_ids is not None and spec.permission_tool_id not in set(enabled_tool_ids):
        return {
            "status": "denied",
            "tool_name": norm_name,
            "policy": spec.policy,
            "error": f"Tool '{norm_name}' is disabled in active tool filter",
        }

    if settings_store is not None:
        decision = settings_store.is_tool_allowed(spec.permission_tool_id, agency, tool_kind=spec.category)
        if decision == "deny":
            return {
                "status": "denied",
                "tool_name": norm_name,
                "policy": spec.policy,
                "error": f"Tool '{norm_name}' is denied by Setup -> Tools policy",
            }

    validated = _validate_single_action_params(norm_name, params if isinstance(params, dict) else {})
    if validated is None:
        return {
            "status": "error",
            "tool_name": norm_name,
            "policy": spec.policy,
            "error": f"Invalid or missing parameters for '{norm_name}'",
        }

    clean_params, _target = validated
    if norm_name == "author_score_plan":
        return execute_author_score_plan(clean_params)
    if norm_name == "verify_score_plan_and_midi":
        return execute_verify_score_plan_and_midi(clean_params)
    if norm_name == "compose_genre_mix":
        return execute_compose_genre_mix(clean_params)
    if norm_name == "orchestrate_vocal_overdub":
        return execute_orchestrate_vocal_overdub(
            clean_params,
            settings_store=settings_store,
            agency_mode=agency,
            enabled_tool_ids=enabled_tool_ids,
        )
    return execute_regenerate_section(clean_params, regenerator_fn=regenerator_fn)
