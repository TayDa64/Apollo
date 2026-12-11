"""
Score Plan Adapter

Bridges Copilot-authored Score Plans to the existing deterministic pipeline
without changing core generation behavior.
"""

from __future__ import annotations

from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from pydantic import ValidationError

from .prompt_parser import GENRE_KEYWORDS, PromptParser, ParsedPrompt
from .utils import bars_to_ticks, ScaleType
from .arranger import SectionType, SectionConfig, SECTION_CONFIGS, SongSection
from .agents.context import PerformanceScore
from .synthesizers.neural_runtime import ScorePlanV1


SCORE_PLAN_SCHEMA_PATH = Path(__file__).parent.parent / "docs" / "muse-specs" / "schemas" / "score_plan.v1.schema.json"

_MODE_TO_SCALE_TYPE: Dict[str, ScaleType] = {
    "major": ScaleType.MAJOR,
    "minor": ScaleType.MINOR,
    "dorian": ScaleType.DORIAN,
    "phrygian": ScaleType.PHRYGIAN,
    "lydian": ScaleType.LYDIAN,
    "mixolydian": ScaleType.MIXOLYDIAN,
    "locrian": ScaleType.LOCRIAN,
}


class ScorePlanError(ValueError):
    """Raised when a score plan is invalid or cannot be adapted."""


def validate_score_plan(plan: Dict[str, Any], schema_path: Optional[Path] = None) -> ScorePlanV1:
    """Validate a score plan strictly via frozen Pydantic ``ScorePlanV1`` (and optional JSON schema)."""
    if not isinstance(plan, dict):
        raise ScorePlanError("Score plan must be a dict")

    try:
        validated = ScorePlanV1.model_validate(plan)
    except ValidationError as exc:
        raise ScorePlanError(f"Score plan validation failed: {exc}") from exc

    if schema_path is not None:
        try:
            import json
            import jsonschema  # type: ignore

            schema = json.loads(schema_path.read_text(encoding="utf-8"))
            jsonschema.validate(plan, schema)
        except ImportError:
            pass
        except FileNotFoundError as e:
            raise ScorePlanError(f"Score plan schema not found: {e}") from e
        except Exception as e:
            raise ScorePlanError(f"Score plan validation failed: {e}") from e

    return validated


def _prompt_explicitly_mentions_trap_soul(prompt_text: str) -> bool:
    """Return True if *prompt_text* explicitly requests trap_soul or hi-hat-roll trap-soul idioms."""
    low = str(prompt_text or "").strip().lower()
    if not low:
        return False
    trap_soul_terms = list(GENRE_KEYWORDS.get("trap_soul", [])) + [
        "trap_soul",
        "hihat roll",
        "hi-hat roll",
    ]
    return any(term in low for term in trap_soul_terms)


def infer_neutral_genre_from_plan(plan: Dict[str, Any]) -> str:
    """Infer a fitting neutral genre from a ScorePlan's tracks, mode, and BPM.

    Used when ``plan.get("genre")`` is omitted and the prompt contains no explicit
    genre keywords, avoiding blind ``trap_soul`` stamping onto non-trap grooves.
    """
    tracks = plan.get("tracks") or []
    instruments = {
        str(t.get("instrument", "")).strip().lower().replace("-", "_").replace(" ", "_")
        for t in tracks
        if isinstance(t, dict) and str(t.get("instrument", "")).strip()
    }
    roles = {
        str(t.get("role", "")).strip().lower()
        for t in tracks
        if isinstance(t, dict) and str(t.get("role", "")).strip()
    }
    mode = str(plan.get("mode", "major") or "major").strip().lower()
    try:
        bpm = float(plan.get("bpm", 100.0) or 100.0)
    except (TypeError, ValueError):
        bpm = 100.0

    def _has_any(tokens: Tuple[str, ...]) -> bool:
        return any(any(tok in inst for tok in tokens) for inst in instruments)

    if _has_any(("krar", "masenqo", "washint", "kebero", "begena")):
        if _has_any(("rhodes", "sax", "trumpet", "upright_bass", "jazz")):
            return "ethio_jazz"
        return "ethiopian_traditional"

    if _has_any(("808",)):
        if bpm >= 125.0:
            return "trap"
        if mode == "minor" and bpm < 115.0 and ("keys" in roles or "pad" in roles):
            return "trap_soul"
        return "rnb"

    if _has_any(("upright_bass", "acoustic_bass", "contrabass", "sax", "saxophone", "trumpet", "vibraphone", "jazz_guitar")):
        return "jazz"

    if "drums" not in roles:
        if _has_any(("strings", "string_ensemble", "violin", "viola", "cello", "harp", "brass", "french_horn", "choir", "timpani")):
            return "cinematic"
        if "pad" in roles or _has_any(("pad", "warm_pad", "synth_pad")):
            return "ambient"
        return "instrumental"

    if _has_any(("overdrive_guitar", "distortion_guitar", "electric_guitar")):
        return "rock"

    if _has_any(("rhodes", "electric_piano", "epiano", "wurlitzer", "clavinet", "hammond", "organ", "moog", "moog_bass")):
        if mode == "major" and 80.0 <= bpm <= 124.0:
            return "soul"
        if 64.0 <= bpm <= 108.0:
            return "rnb" if mode in ("minor", "dorian", "phrygian") else "soul"
        return "pop" if mode == "major" else "rnb"

    if mode == "major" and 90.0 <= bpm <= 136.0 and ("keys" in roles or "lead" in roles or "pad" in roles):
        return "pop"

    if 65.0 <= bpm <= 92.0 and ("keys" in roles or "pad" in roles):
        return "rnb" if mode == "minor" else "soul"

    return "pop" if mode == "major" else "instrumental"


def resolve_score_plan_genre(
    plan: Dict[str, Any],
    parsed_genre: Optional[str] = None,
) -> str:
    """Resolve the effective genre for a ScorePlan without blind ``trap_soul`` fallback."""
    explicit_plan_genre = str(plan.get("genre") or "").strip()
    if explicit_plan_genre and explicit_plan_genre.lower() != "auto":
        return explicit_plan_genre

    candidate = str(parsed_genre or "").strip()
    prompt_text = str(plan.get("prompt", "") or "")
    if candidate and candidate.lower() != "trap_soul":
        return candidate
    if candidate.lower() == "trap_soul" and _prompt_explicitly_mentions_trap_soul(prompt_text):
        return "trap_soul"

    return infer_neutral_genre_from_plan(plan)


def score_plan_to_parsed_prompt(plan: Dict[str, Any], parser: Optional[PromptParser] = None) -> ParsedPrompt:
    """Apply score plan overrides onto a ParsedPrompt."""
    validate_score_plan(plan)
    parser = parser or PromptParser()
    parsed = parser.parse(str(plan.get("prompt", "")))

    parsed.bpm = int(plan.get("bpm", parsed.bpm or 120))

    key = str(plan.get("key", parsed.key or "C")).strip()
    mode = str(plan.get("mode", "minor")).strip().lower()
    parsed.key = key
    parsed.scale_type = _MODE_TO_SCALE_TYPE.get(mode, ScaleType.MINOR)

    if plan.get("time_signature"):
        try:
            ts = plan["time_signature"]
            parsed.time_signature = (int(ts[0]), int(ts[1]))
        except Exception:
            pass

    parsed.genre = resolve_score_plan_genre(plan, parsed_genre=parsed.genre)

    if plan.get("mood"):
        parsed.mood = str(plan["mood"])

    mastering = extract_mastering_overrides(plan)
    if mastering.get("production_preset"):
        parsed.production_preset = str(mastering["production_preset"])
    if mastering.get("brightness_target") is not None:
        parsed.brightness = float(mastering["brightness_target"])
    if mastering.get("warmth_target") is not None:
        parsed.warmth = float(mastering["warmth_target"])
    if mastering:
        setattr(parsed, "mastering_overrides", dict(mastering))
        setattr(parsed, "_apollo_mastering", dict(mastering))
        if mastering.get("target_lufs") is not None:
            setattr(parsed, "target_lufs", float(mastering["target_lufs"]))
        if mastering.get("master_ceiling_db") is not None:
            setattr(parsed, "master_ceiling_db", float(mastering["master_ceiling_db"]))

    # Propagate tension curve / section tension overrides cleanly onto ParsedPrompt
    raw_tension_curve = plan.get("tension_curve")
    propagated_tension: List[float] = []
    if isinstance(raw_tension_curve, list) and raw_tension_curve:
        for val in raw_tension_curve:
            try:
                propagated_tension.append(max(0.0, min(1.0, float(val))))
            except (TypeError, ValueError):
                continue
    else:
        for entry in plan.get("sections", []) or []:
            if isinstance(entry, dict) and entry.get("tension") is not None:
                try:
                    propagated_tension.append(max(0.0, min(1.0, float(entry["tension"]))))
                except (TypeError, ValueError):
                    continue
    if propagated_tension:
        setattr(parsed, "tension_curve", propagated_tension)
        parsed.tension_intensity = max(propagated_tension)

    # Propagate optional stage preset hinted via influences ("orchestral_stage:<preset>" or "stage:<preset>")
    for inf in plan.get("influences") or []:
        inf_str = str(inf or "").strip()
        low_inf = inf_str.lower()
        if low_inf.startswith("orchestral_stage:") or low_inf.startswith("stage:"):
            preset_val = inf_str.split(":", 1)[1].strip().lower()
            if preset_val in ("chamber", "concert", "epic"):
                setattr(parsed, "orchestral_stage_preset", preset_val)
                break

    # Instruments/drums from tracks
    instruments: List[str] = []
    drums: List[str] = []
    for track in plan.get("tracks", []):
        role = str(track.get("role", "")).strip().lower()
        instrument = str(track.get("instrument", "")).strip().lower()
        if not instrument:
            continue
        if role == "drums":
            if instrument not in drums:
                drums.append(instrument)
        else:
            if instrument not in instruments:
                instruments.append(instrument)

    if instruments:
        parsed.instruments = instruments
    if drums:
        parsed.drum_elements = drums

    constraints = plan.get("constraints") or {}
    if isinstance(constraints, dict):
        setattr(parsed, "plan_constraints", dict(constraints))
        avoid_insts = constraints.get("avoid_instruments") or []
        avoid_drums = constraints.get("avoid_drums") or []
        if avoid_insts:
            parsed.excluded_instruments = [str(i) for i in avoid_insts]
            parsed.instruments = [
                instrument for instrument in parsed.instruments if instrument not in parsed.excluded_instruments
            ]
        if avoid_drums:
            parsed.excluded_drums = [str(d) for d in avoid_drums]
            parsed.drum_elements = [
                drum for drum in parsed.drum_elements if drum not in parsed.excluded_drums
            ]
        if constraints.get("max_polyphony") is not None:
            try:
                setattr(parsed, "max_polyphony", max(1, int(constraints["max_polyphony"])))
            except (TypeError, ValueError):
                pass

    setattr(parsed, "_apollo_hybrid_stems", True)
    return parsed


def _section_type_from_str(section_type: str) -> SectionType:
    key = section_type.strip().upper()
    try:
        return SectionType[key]
    except Exception:
        return SectionType.VERSE


def build_sections_from_plan(
    plan: Dict[str, Any],
    time_signature: Tuple[int, int] = (4, 4),
) -> List[SongSection]:
    """Build SongSection list from a score plan."""
    sections: List[SongSection] = []
    current_tick = 0

    for entry in plan.get("sections", []):
        section_type_str = str(entry.get("type", "verse"))
        section_type = _section_type_from_str(section_type_str)
        bars = max(1, int(entry.get("bars", 4)))
        ticks = bars_to_ticks(bars, time_signature)

        base_config: SectionConfig = SECTION_CONFIGS.get(section_type, SectionConfig())
        config = SectionConfig(**base_config.__dict__)

        if entry.get("energy") is not None:
            energy = max(0.0, min(1.0, float(entry["energy"])))
            config.energy_level = energy
        if entry.get("tension") is not None:
            tension = max(0.0, min(1.0, float(entry["tension"])))
            # Blend filter brightness and rhythmic/melodic density toward tension
            config.filter_cutoff = max(0.15, min(1.0, 0.5 * config.filter_cutoff + 0.5 * tension))
            config.instrument_density = max(
                0.1, min(1.0, 0.5 * config.instrument_density + 0.5 * tension)
            )

        section = SongSection(
            section_type=section_type,
            start_tick=current_tick,
            end_tick=current_tick + ticks,
            bars=bars,
            config=config,
        )
        sections.append(section)
        current_tick += ticks

    return sections


def score_plan_to_performance_score(plan: Dict[str, Any]) -> PerformanceScore:
    """Create a PerformanceScore from a score plan."""
    validate_score_plan(plan)

    bpm = float(plan.get("bpm", 120))
    key = str(plan.get("key", "C")).strip()
    parsed_for_score = score_plan_to_parsed_prompt(plan)
    time_signature: Tuple[int, int] = parsed_for_score.time_signature or (4, 4)
    if plan.get("time_signature"):
        try:
            ts = plan["time_signature"]
            time_signature = (int(ts[0]), int(ts[1]))
        except Exception:
            pass

    sections = build_sections_from_plan(plan, time_signature=time_signature)

    score = PerformanceScore()
    score.sections = sections
    score.tempo_map = {0: bpm}
    score.key_map = {0: key}
    score.genre = resolve_score_plan_genre(plan, parsed_genre=parsed_for_score.genre).strip().lower()
    score.mood = str(plan.get("mood", "neutral")).strip().lower()

    # Chord map from bar-indexed entries
    for item in plan.get("chord_map", []) or []:
        try:
            bar = int(item.get("bar", 1))
            chord = str(item.get("chord", "")).strip()
            if chord:
                tick = bars_to_ticks(max(0, bar - 1), time_signature)
                score.chord_map[tick] = chord
        except Exception:
            continue

    # Cue points from bar-indexed entries
    for item in plan.get("cue_points", []) or []:
        try:
            bar = int(item.get("bar", 1))
            cue_type = str(item.get("type", "")).strip()
            if cue_type:
                tick = bars_to_ticks(max(0, bar - 1), time_signature)
                cue = {"type": cue_type, "tick": tick}
                if "intensity" in item:
                    cue["intensity"] = float(item["intensity"])
                score.cue_points.append(cue)
        except Exception:
            continue

    # Tension curve (optional; falls back to per-section tensions when supplied)
    if plan.get("tension_curve"):
        try:
            score.tension_curve = [float(v) for v in plan["tension_curve"]]
        except Exception:
            pass
    else:
        section_tensions = [
            float(entry["tension"])
            for entry in plan.get("sections", [])
            if isinstance(entry, dict) and entry.get("tension") is not None
        ]
        if section_tensions:
            score.tension_curve = section_tensions

    # Attach full ScorePlanExecutionContext onto sections[0] so callers that
    # construct Arrangement(sections=score.sections, ...) (such as main.py)
    # automatically engage Apollo's Phase B/B.5 SOT MIDI binder without monolith edits.
    if score.sections:
        try:
            bound = build_arrangement_from_plan(plan, parsed_for_score)
            ctx = getattr(bound, "score_plan_context", None)
            if ctx is not None:
                setattr(score.sections[0], "_score_plan_context", ctx)
        except Exception:
            pass

    return score


def extract_seed(plan: Dict[str, Any]) -> Optional[int]:
    """Extract optional seed from a score plan."""
    seed = plan.get("seed")
    try:
        return int(seed) if seed is not None else None
    except Exception:
        return None


def extract_mastering_overrides(plan: Dict[str, Any]) -> Dict[str, Any]:
    """Extract optional mastering overrides from a score plan."""
    mastering = plan.get("mastering") if isinstance(plan, dict) else None
    if not isinstance(mastering, dict):
        return {}
    return {
        key: mastering[key]
        for key in (
            "production_preset",
            "target_lufs",
            "master_ceiling_db",
            "stem_headroom_db",
            "brightness_target",
            "warmth_target",
        )
        if key in mastering and mastering[key] is not None
    }


def build_arrangement_from_plan(plan: Dict[str, Any], parsed: ParsedPrompt):
    """Build a fully bound Arrangement carrying full ScorePlanV1 execution context."""
    from .score_plan_binder import build_arrangement_from_plan as _build_arrangement_from_plan

    return _build_arrangement_from_plan(plan, parsed)

