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
import re
from typing import Any, Dict, List, Optional, Sequence, Tuple, Union

from .contracts import AgencyMode, AgentActionCard, ToolActivityEvent
from .settings import AgentSettingsStore


MAX_DAW_ACTIONS_PER_TURN = 16
SANDBOX_EXEC_MAX_SCRIPT_CHARS = 4000
SANDBOX_EXEC_MIN_TIMEOUT_S = 1
SANDBOX_EXEC_MAX_TIMEOUT_S = 30
SANDBOX_EXEC_DEFAULT_TIMEOUT_S = 15


@dataclass(frozen=True)
class DawToolSpec:
    tool_name: str
    category: str  # "transport" | "mixer" | "fx" | "midi" | "sandbox"
    permission_tool_id: str  # "daw_transport_control" | "daw_mixer_control" | "daw_fx_control" | "daw_midi_edit" | "sandbox_exec"
    description: str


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
    # Slice 3.5 Isolated Offline Wasm Linux Sandbox
    "sandbox_exec": DawToolSpec(
        "sandbox_exec",
        "sandbox",
        "sandbox_exec",
        "Run an offline script (net=0) in Apollo's isolated unkernel Wasm Linux sandbox",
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
    if tool_name == "sandbox_exec":
        return f"Run offline sandbox script: {params['title']}"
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
