"""Pure-Python deterministic quality-gate critics (VLC, BKAS, ADC).

Mirrors ``multimodal_gen.intelligence.critics`` with zero heavy dependencies
and closes Slice 4 RLVR Loophole #3:

- ``compute_vlc`` fails (``passed=False``, ``score=0.0``, ``degenerate=True``)
  when fewer than 2 non-empty chord voicings are present.
- ``compute_bkas`` returns ``value=0.0, passed=False, score=0.0, degenerate=True``
  when ``kick_ticks`` is empty on drum-requiring genres (default), and supports
  genre-parameterized ``lock`` vs ``interweave`` (e.g. Amapiano) vs ``independent``
  alignment modes.
"""

from __future__ import annotations

import logging
import math
import statistics
from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

from .midi_features import score_triangular_band

logger = logging.getLogger(__name__)


@dataclass
class CriticResult:
    """Result of a single quality-gate metric."""

    name: str
    value: float
    threshold: float
    passed: bool
    details: str
    score: float = 0.0
    degenerate: bool = False


@dataclass
class CriticReport:
    """Aggregated report from all critics."""

    metrics: List[CriticResult]
    overall_passed: bool
    summary: str

    @property
    def has_degenerate(self) -> bool:
        return any(m.degenerate for m in self.metrics)


def compute_vlc(
    voicings: Sequence[Sequence[int]],
    *,
    threshold: float = 3.0,
    ideal: float = 1.5,
    min_voicings: int = 2,
) -> CriticResult:
    """Voice Leading Cost — average semitone movement per chord change.

    Closes Loophole #3: fewer than ``min_voicings`` (default 2) non-empty
    chord voicings is treated as degenerate and fails with ``score=0.0``.
    """
    non_empty = [list(v) for v in voicings if v]
    if len(non_empty) < max(2, int(min_voicings)):
        return CriticResult(
            name="VLC",
            value=0.0,
            threshold=float(threshold),
            passed=False,
            details=(
                f"Degenerate: fewer than {max(2, int(min_voicings))} non-empty "
                "chord voicings — cannot measure voice leading."
            ),
            score=0.0,
            degenerate=True,
        )

    # Collapse consecutive identical voicings so repeated comping stabs measure
    # actual chord-to-chord voice leading rather than dragging VLC near 0.0.
    collapsed: List[List[int]] = []
    for raw_v in non_empty:
        sv = sorted(raw_v)
        if not collapsed or sv != collapsed[-1]:
            collapsed.append(sv)

    eff_threshold = max(0.5, float(threshold))
    if len(collapsed) < 2:
        return CriticResult(
            name="VLC",
            value=0.0,
            threshold=round(eff_threshold, 4),
            passed=True,
            details=(
                f"Avg voice-leading cost: 0.00 semitones/voice over 0 chord change(s) "
                f"({len(non_empty)} identical voicings; threshold <= {eff_threshold:.2f})."
            ),
            score=1.0,
            degenerate=False,
        )

    costs: List[float] = []
    for i in range(1, len(collapsed)):
        a = list(collapsed[i - 1])
        b = list(collapsed[i])

        while len(a) < len(b):
            a.append(a[-1] if a else 60)
        while len(b) < len(a):
            b.append(b[-1] if b else 60)

        cost = sum(abs(x - y) for x, y in zip(a, b)) / max(len(a), 1)
        costs.append(cost)

    avg_cost = statistics.mean(costs)
    passed = avg_cost <= eff_threshold

    # Smooth [0, 1] score: <= ideal -> 1.0, decays linearly to 0.0 at 3x threshold
    if avg_cost <= ideal:
        norm_score = 1.0
    else:
        max_zero = max(eff_threshold * 3.0, ideal + 1.0)
        norm_score = max(0.0, min(1.0, 1.0 - (avg_cost - ideal) / (max_zero - ideal)))

    details = (
        f"Avg voice-leading cost: {avg_cost:.2f} semitones/voice over "
        f"{len(costs)} transition(s) (threshold <= {eff_threshold:.2f}). "
        f"{'Smooth voice leading.' if passed else 'Large jumps detected — consider closer voicings.'}"
    )

    return CriticResult(
        name="VLC",
        value=round(avg_cost, 4),
        threshold=round(eff_threshold, 4),
        passed=passed,
        details=details,
        score=round(norm_score, 6),
        degenerate=False,
    )


def compute_bkas(
    bass_notes: Sequence[Dict[str, int]],
    kick_ticks: Sequence[int],
    tolerance_ticks: int = 60,
    *,
    mode: str = "lock",
    threshold: Optional[float] = None,
    band: Optional[Tuple[float, float, float]] = None,
    require_drums: bool = True,
) -> CriticResult:
    """Bass-Kick Alignment Score — genre-parameterized ``lock`` vs ``interweave``.

    Closes Loophole #3:
    - When ``kick_ticks`` is empty and ``require_drums=True`` (default),
      returns ``value=0.0, passed=False, score=0.0, degenerate=True``.
    - ``mode="lock"`` (Trap, G-Funk, Boom Bap): rewards high alignment
      (``raw >= threshold``, default ``0.70``).
    - ``mode="interweave"`` (Amapiano, Afro-syncopated): rewards bass weaving
      *between* kicks inside ``band`` (default ``(0.20, 0.40, 0.60)``).
    - ``mode="independent"`` (Jazz/Ethio-Jazz): wider band (default ``(0.15, 0.50, 0.85)``).
    """
    norm_mode = (mode or "lock").strip().lower()
    if norm_mode not in ("lock", "interweave", "independent", "walking", "drone"):
        norm_mode = "lock"

    if norm_mode == "interweave":
        eff_band = band if band is not None else (0.20, 0.40, 0.60)
        eff_threshold = eff_band[0] if threshold is None else float(threshold)
    elif norm_mode in ("independent", "walking"):
        eff_band = band if band is not None else (0.20, 0.55, 0.85)
        eff_threshold = eff_band[0] if threshold is None else float(threshold)
    elif norm_mode == "drone":
        eff_band = band if band is not None else (0.0, 0.50, 1.0)
        eff_threshold = eff_band[0] if threshold is None else float(threshold)
    else:
        eff_threshold = 0.70 if threshold is None else float(threshold)
        eff_band = band

    if not kick_ticks:
        if require_drums:
            return CriticResult(
                name="BKAS",
                value=0.0,
                threshold=round(eff_threshold, 4),
                passed=False,
                details="Degenerate: no kick events on drum-requiring genre.",
                score=0.0,
                degenerate=True,
            )
        return CriticResult(
            name="BKAS",
            value=1.0,
            threshold=0.0,
            passed=True,
            details="Drumless genre — bass-kick alignment not required.",
            score=1.0,
            degenerate=False,
        )

    if not bass_notes:
        return CriticResult(
            name="BKAS",
            value=0.0,
            threshold=round(eff_threshold, 4),
            passed=False,
            details="Degenerate: no bass notes present to align with kicks.",
            score=0.0,
            degenerate=True,
        )

    bass_ticks = sorted(bn.get("tick", bn.get("start_tick", 0)) for bn in bass_notes)

    aligned = 0
    for kt in kick_ticks:
        for bt in bass_ticks:
            if abs(kt - bt) <= tolerance_ticks:
                aligned += 1
                break

    raw_ratio = aligned / float(len(kick_ticks))

    if norm_mode in ("interweave", "independent", "walking", "drone"):
        assert eff_band is not None
        a, mu, b = eff_band
        passed = a <= raw_ratio <= b
        norm_score = score_triangular_band(raw_ratio, a, mu, b)
        details = (
            f"{aligned}/{len(kick_ticks)} kick hits aligned with bass "
            f"(mode={norm_mode}, band=[{a:.2f}, {mu:.2f}, {b:.2f}], tolerance ±{tolerance_ticks} ticks). "
            f"Raw alignment: {raw_ratio:.1%}, band score: {norm_score:.3f}. "
            f"{'Authentic bass-kick relationship.' if passed else 'Bass-kick relationship outside genre band.'}"
        )
    else:
        passed = raw_ratio >= eff_threshold
        if eff_band is not None:
            norm_score = score_triangular_band(raw_ratio, eff_band[0], eff_band[1], eff_band[2])
        else:
            norm_score = max(0.0, min(1.0, raw_ratio))
        details = (
            f"{aligned}/{len(kick_ticks)} kick hits aligned with bass "
            f"(mode=lock, tolerance ±{tolerance_ticks} ticks, threshold >= {eff_threshold:.2f}). "
            f"Score: {raw_ratio:.1%}. "
            f"{'Good bass-kick lock.' if passed else 'Bass and kick are misaligned — tighten pocket.'}"
        )

    return CriticResult(
        name="BKAS",
        value=round(raw_ratio, 4),
        threshold=round(eff_threshold, 4),
        passed=passed,
        details=details,
        score=round(norm_score, 6),
        degenerate=False,
    )


def _pearson_correlation(xs: Sequence[float], ys: Sequence[float]) -> float:
    """Pearson correlation coefficient. Returns 0.0 on degenerate input."""
    n = min(len(xs), len(ys))
    if n < 2:
        return 0.0

    xs_slice, ys_slice = list(xs[:n]), list(ys[:n])
    mean_x = statistics.mean(xs_slice)
    mean_y = statistics.mean(ys_slice)

    num = sum((x - mean_x) * (y - mean_y) for x, y in zip(xs_slice, ys_slice))
    den_x = math.sqrt(sum((x - mean_x) ** 2 for x in xs_slice))
    den_y = math.sqrt(sum((y - mean_y) ** 2 for y in ys_slice))

    if den_x == 0.0 or den_y == 0.0:
        return 0.0
    return num / (den_x * den_y)


def compute_adc(
    tension_curve: Sequence[float],
    note_density_per_beat: Sequence[float],
    *,
    threshold: float = 0.6,
) -> CriticResult:
    """Arrangement Density Curve — Pearson correlation between tension and density."""
    eff_threshold = float(threshold)

    n = min(len(tension_curve), len(note_density_per_beat))
    if n < 2:
        return CriticResult(
            name="ADC",
            value=0.0,
            threshold=eff_threshold,
            passed=False,
            details="Not enough data points to compute correlation.",
            score=0.0,
            degenerate=True,
        )

    r = _pearson_correlation(tension_curve[:n], note_density_per_beat[:n])
    passed = r >= eff_threshold
    norm_score = max(0.0, min(1.0, 0.5 * (r + 1.0)))

    details = (
        f"Pearson r between tension and density over {n} time-slices: "
        f"{r:.3f} (threshold >= {eff_threshold:.2f}). "
        f"{'Density follows tension well.' if passed else 'Density is decoupled from tension — revise arrangement.'}"
    )

    return CriticResult(
        name="ADC",
        value=round(r, 4),
        threshold=eff_threshold,
        passed=passed,
        details=details,
        score=round(norm_score, 6),
        degenerate=False,
    )


def run_all_critics(
    voicings: Optional[Sequence[Sequence[int]]] = None,
    bass_notes: Optional[Sequence[Dict[str, int]]] = None,
    kick_ticks: Optional[Sequence[int]] = None,
    tolerance_ticks: int = 60,
    tension_curve: Optional[Sequence[float]] = None,
    note_density_per_beat: Optional[Sequence[float]] = None,
    *,
    vlc_threshold: float = 3.0,
    bkas_mode: str = "lock",
    bkas_threshold: Optional[float] = None,
    bkas_band: Optional[Tuple[float, float, float]] = None,
    require_drums: bool = True,
    adc_threshold: float = 0.6,
) -> CriticReport:
    """Run VLC, BKAS, and ADC critics and return a unified ``CriticReport``."""
    metrics: List[CriticResult] = [
        compute_vlc(voicings or [], threshold=vlc_threshold),
        compute_bkas(
            bass_notes or [],
            kick_ticks or [],
            tolerance_ticks,
            mode=bkas_mode,
            threshold=bkas_threshold,
            band=bkas_band,
            require_drums=require_drums,
        ),
        compute_adc(
            tension_curve or [],
            note_density_per_beat or [],
            threshold=adc_threshold,
        ),
    ]

    overall = all(m.passed for m in metrics)
    passed_count = sum(1 for m in metrics if m.passed)
    total = len(metrics)

    lines = [f"  {m.name}: {'PASS' if m.passed else 'FAIL'} ({m.value:.3f})" for m in metrics]
    summary = (
        f"Quality gate: {passed_count}/{total} critics passed"
        f" — {'ALL PASS' if overall else 'GATE FAILED'}.\n"
        + "\n".join(lines)
    )

    logger.info("Critics report: %d/%d passed", passed_count, total)
    return CriticReport(metrics=metrics, overall_passed=overall, summary=summary)
