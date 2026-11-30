"""Declarative GenreStrategy driven purely by a ``GenrePack v1`` Tier-2 spec.

Allows any built-in or drop-in YAML pack in ``~/.apollo/genre_packs/`` (or custom
search directories) to execute end-to-end through ``StrategyRegistry`` and
``MidiGenerator`` with ZERO new Python strategy classes or Protected Monolith edits.
"""

from __future__ import annotations

import random
from typing import Any, Dict, List, Optional, Tuple, TYPE_CHECKING, Union

from .base import DrumConfig, GenreStrategy
from ..genre_harmony import generate_section_chord_map, voice_lead_chord_sequence
from ..groove_clock import MasterGrooveClock
from ..phrase_composer import (
    PhraseNote,
    compose_bass_section,
    compose_drum_section,
    compose_harmony_section,
)
from ..utils import GM_DRUM_CHANNEL, TICKS_PER_BEAT

if TYPE_CHECKING:
    from ..arranger import SongSection
    from ..midi_generator import NoteEvent
    from ..prompt_parser import ParsedPrompt


def _coerce_runtime_spec(pack_or_spec: Union[Dict[str, Any], Any]) -> Dict[str, Any]:
    """Accept either a compiled Tier-2 runtime spec dict or a ``GenrePackV1`` model."""
    if isinstance(pack_or_spec, dict):
        return pack_or_spec
    from apollo_colab_kit.genre_packs import compile_tier2_runtime_spec

    return compile_tier2_runtime_spec(pack_or_spec)


def _phrase_notes_to_note_events(
    phrase_notes: List[PhraseNote],
    *,
    channel_override: Optional[int] = None,
) -> List["NoteEvent"]:
    from ..midi_generator import NoteEvent

    events: List[NoteEvent] = []
    for pn in phrase_notes:
        ch = channel_override if channel_override is not None else pn.channel
        events.append(
            NoteEvent(
                pitch=max(0, min(127, int(pn.pitch))),
                start_tick=max(0, int(pn.start_tick)),
                duration_ticks=max(30, int(pn.duration_ticks)),
                velocity=max(1, min(127, int(pn.velocity))),
                channel=int(ch),
            )
        )
    events.sort(key=lambda e: (e.start_tick, e.pitch))
    return events


class DeclarativeGenreStrategy(GenreStrategy):
    """Data-driven ``GenreStrategy`` compiled purely from a ``GenrePack v1`` spec."""

    def __init__(self, pack_or_spec: Union[Dict[str, Any], Any]) -> None:
        self._spec: Dict[str, Any] = _coerce_runtime_spec(pack_or_spec)
        self._genre_id: str = str(self._spec.get("id") or "custom")
        aliases = [str(a).strip().lower() for a in (self._spec.get("aliases") or []) if str(a).strip()]
        seen: List[str] = [self._genre_id.lower()]
        for alias in aliases:
            if alias not in seen:
                seen.append(alias)
        self._supported_genres: List[str] = seen

    @property
    def genre_name(self) -> str:
        return self._genre_id

    @property
    def supported_genres(self) -> List[str]:
        return list(self._supported_genres)

    @property
    def runtime_spec(self) -> Dict[str, Any]:
        return self._spec

    def _resolve_meter(self, parsed: "ParsedPrompt") -> Tuple[int, int]:
        ts = getattr(parsed, "time_signature", None)
        if ts and isinstance(ts, (list, tuple)) and len(ts) == 2 and tuple(ts) != (4, 4):
            return (int(ts[0]), int(ts[1]))
        dm = (self._spec.get("rhythm") or {}).get("default_meter")
        if isinstance(dm, (list, tuple)) and len(dm) == 2:
            return (int(dm[0]), int(dm[1]))
        return (4, 4)

    def _resolve_mode(self, parsed: "ParsedPrompt") -> str:
        scale_type = getattr(parsed, "scale_type", None)
        if scale_type is not None:
            name = getattr(scale_type, "name", str(scale_type)).lower()
            for mode in ("major", "minor", "dorian", "phrygian", "lydian", "mixolydian", "locrian"):
                if mode in name:
                    return mode
        return str((self._spec.get("harmony") or {}).get("score_plan_mode_fallback") or "minor")

    def _make_clock(self, parsed: "ParsedPrompt", seed: int) -> MasterGrooveClock:
        rhythm = self._spec.get("rhythm") or {}
        bpm = float(getattr(parsed, "bpm", None) or rhythm.get("default_bpm", 110.0))
        meter = self._resolve_meter(parsed)
        return MasterGrooveClock(
            genre=self._genre_id,
            bpm=bpm,
            time_signature=meter,
            ticks_per_beat=TICKS_PER_BEAT,
            seed=seed,
            runtime_spec=self._spec,
        )

    def _default_hint(self, role: str) -> Optional[str]:
        hints_by_role = (self._spec.get("roles") or {}).get("pattern_hints_by_role") or {}
        role_hints = hints_by_role.get(role) or []
        return str(role_hints[0]) if role_hints else None

    def get_default_config(self) -> DrumConfig:
        rhythm = self._spec.get("rhythm") or {}
        hihat_raw = str(rhythm.get("hihat_density") or "8th").strip().lower()
        density = "16th" if "16" in hihat_raw else ("sparse" if "sparse" in hihat_raw or "none" in hihat_raw else "8th")
        feel = str(rhythm.get("feel") or "straight").strip().lower()
        return DrumConfig(
            base_velocity=98,
            swing=max(0.0, min(1.0, float(rhythm.get("default_swing", 0.0)))),
            half_time=bool(rhythm.get("half_time_snare", False)),
            include_ghost_notes=feel in ("swing", "afro_shaker"),
            include_rolls=bool(rhythm.get("hihat_rolls", False)),
            density=density,
        )

    def generate_drums(
        self,
        section: "SongSection",
        parsed: "ParsedPrompt",
        tension: float = 0.5,
    ) -> List["NoteEvent"]:
        roles = self._spec.get("roles") or {}
        if not bool(roles.get("requires_drums", True)):
            return []

        config = section.config
        effective_density = self._get_effective_drum_density(config.drum_density, parsed)
        energy = max(0.2, min(1.0, float(getattr(config, "energy_level", 0.7)) * self._tension_multiplier(tension, 0.90, 1.10)))
        seed = (int(section.start_tick) ^ 0x4D595DF4) & 0xFFFFFFFF
        clock = self._make_clock(parsed, seed)
        rng = random.Random(seed)

        avoid = list(getattr(parsed, "excluded_drums", None) or []) + list(roles.get("forbidden_drums") or [])
        kit_notes, kebero_notes = compose_drum_section(
            genre=self._genre_id,
            clock=clock,
            section_start_tick=int(section.start_tick),
            section_start_bar=1,
            bars=max(1, int(section.bars)),
            energy=energy,
            density=max(0.15, min(1.0, float(effective_density))),
            avoid_drums=avoid,
            breakdown_bars=[],
            rng=rng,
            pattern_hint=self._default_hint("drums"),
            runtime_spec=self._spec,
        )
        return _phrase_notes_to_note_events([*kit_notes, *kebero_notes], channel_override=GM_DRUM_CHANNEL)

    def generate_bass(
        self,
        section: "SongSection",
        parsed: "ParsedPrompt",
        tension: float = 0.5,
    ) -> List["NoteEvent"]:
        if not section.config.enable_bass:
            return []

        from ..score_plan_binder import parse_chord_symbol

        key = str(getattr(parsed, "key", None) or "C").strip()
        mode = self._resolve_mode(parsed)
        bars = max(1, int(section.bars))
        seed = (int(section.start_tick) ^ 0x1B873593) & 0xFFFFFFFF
        clock = self._make_clock(parsed, seed)
        rng = random.Random(seed)

        cmap = generate_section_chord_map(
            genre=self._genre_id,
            key=key,
            mode=mode,
            sections=[(section.section_type.value, bars)],
            seed=seed,
            runtime_spec=self._spec,
        )
        triads: List[Tuple[int, int, int]] = []
        for b in range(1, bars + 1):
            ch = parse_chord_symbol(cmap.get(b, key), fallback_key=key, fallback_minor=(mode != "major"))
            t_iv, f_iv = ch.third_and_fifth()
            triads.append((ch.bass_pc, t_iv, f_iv))

        role_specs = (self._spec.get("roles") or {}).get("role_specs") or {}
        bass_role = role_specs.get("bass") or {}
        octave = int(bass_role.get("default_octave") or 2)
        energy = max(0.25, min(1.0, float(getattr(section.config, "energy_level", 0.7)) * self._tension_multiplier(tension, 0.90, 1.10)))

        notes = compose_bass_section(
            genre=self._genre_id,
            clock=clock,
            section_start_tick=int(section.start_tick),
            section_start_bar=1,
            bars=bars,
            bar_roots_and_thirds=triads,
            octave=max(1, min(3, octave)),
            energy=energy,
            density=float(getattr(section.config, "instrument_density", 0.7)),
            channel=1,
            breakdown_bars=[],
            drop_bars=[],
            rng=rng,
            pattern_hint=self._default_hint("bass"),
            runtime_spec=self._spec,
        )
        return _phrase_notes_to_note_events(notes, channel_override=1)

    def generate_chords(
        self,
        section: "SongSection",
        parsed: "ParsedPrompt",
        tension: float = 0.5,
    ) -> List["NoteEvent"]:
        if not section.config.enable_chords:
            return []

        key = str(getattr(parsed, "key", None) or "C").strip()
        mode = self._resolve_mode(parsed)
        bars = max(1, int(section.bars))
        seed = (int(section.start_tick) ^ 0x85EBCA6B) & 0xFFFFFFFF
        clock = self._make_clock(parsed, seed)
        rng = random.Random(seed)

        cmap = generate_section_chord_map(
            genre=self._genre_id,
            key=key,
            mode=mode,
            sections=[(section.section_type.value, bars)],
            seed=seed,
            runtime_spec=self._spec,
        )
        symbols = [cmap.get(b, key) for b in range(1, bars + 1)]
        role_specs = (self._spec.get("roles") or {}).get("role_specs") or {}
        keys_role = role_specs.get("keys") or {}
        octave = int(keys_role.get("default_octave") or 3)
        voicings = voice_lead_chord_sequence(
            symbols,
            key=key,
            genre=self._genre_id,
            octave=max(3, min(5, octave)),
            runtime_spec=self._spec,
        )

        energy = max(0.25, min(1.0, float(getattr(section.config, "energy_level", 0.65)) * self._tension_multiplier(tension, 0.90, 1.10)))
        notes = compose_harmony_section(
            genre=self._genre_id,
            role="keys",
            clock=clock,
            section_start_tick=int(section.start_tick),
            section_start_bar=1,
            bars=bars,
            bar_voicings=voicings,
            energy=energy,
            density=float(getattr(section.config, "instrument_density", 0.65)),
            channel=2,
            is_implicit_bed=False,
            is_ostinato_instrument=False,
            rng=rng,
            pattern_hint=self._default_hint("keys"),
            runtime_spec=self._spec,
        )
        return _phrase_notes_to_note_events(notes, channel_override=2)


__all__ = ["DeclarativeGenreStrategy"]
