"""End-to-end local GGUF smoke test & 5-genre audio benchmark for Apollo.

Starts local ``llama-server.exe`` on a loopback port with GPU offloading,
queries Apollo's ``RemoteOpenAICompatibleNeuralAdapter`` (``neural_io_v1``),
validates the returned ``ScorePlanV1`` with ``apollo_colab_kit.verifiers``,
binds the full plan via ``score_plan_adapter.build_arrangement_from_plan``,
renders multi-track MIDI + hybrid/SoundFont WAV, and reports ``OutputAnalyzer``
spectral and drum-presence metrics.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
import urllib.request
from pathlib import Path
from typing import Any, Dict, List, Tuple

os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

REPO_ROOT = Path(__file__).resolve().parent.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from apollo_colab_kit.verifiers import composite_grpo_reward, genre_rules_reward, schema_reward
from multimodal_gen.audio_renderer import AudioRenderer
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.score_plan_adapter import (
    build_arrangement_from_plan,
    score_plan_to_parsed_prompt,
    score_plan_to_performance_score,
)
from multimodal_gen.synthesizers.neural_runtime import NeuralBackendConfig, create_neural_runtime


BENCHMARK_5GENRE_PROMPTS: List[Tuple[str, str]] = [
    (
        "g_funk",
        "smooth g-funk west coast beat at 92 bpm in G minor with funky bassline and talkbox lead",
    ),
    (
        "boom_bap",
        "dusty 90s boom bap hip hop beat at 90 bpm in D minor with warm rhodes chords and punchy acoustic drums",
    ),
    (
        "ethio_jazz",
        "soulful ethio-jazz groove at 104 bpm in A minor with tenor sax, rhodes, krar, upright bass and kebero",
    ),
    (
        "trap_soul",
        "late night moody trap soul beat at 86 bpm in F minor with warm rhodes chords, lush pad and controlled 808",
    ),
    (
        "house",
        "uplifting deep house club groove at 124 bpm in C minor with four on the floor kick, pumping bass and rhodes stabs",
    ),
]


def _wait_for_health(base_url: str, timeout_s: float = 90.0) -> None:
    deadline = time.perf_counter() + timeout_s
    last_err: object = None
    while time.perf_counter() < deadline:
        try:
            with urllib.request.urlopen(f"{base_url}/health", timeout=2.0) as resp:
                if resp.status == 200:
                    body = json.loads(resp.read().decode("utf-8"))
                    if body.get("status") == "ok":
                        return
        except Exception as exc:
            last_err = exc
        time.sleep(0.5)
    raise RuntimeError(f"llama-server did not become healthy within {timeout_s}s (last error: {last_err})")


def _run_single_prompt(
    runtime: Any,
    *,
    request_id: str,
    prompt: str,
    expected_genre: str,
    out_dir: Path,
    render_audio: bool,
    use_fluidsynth: bool,
    retry_runtime: Any = None,
) -> Dict[str, Any]:
    out_dir.mkdir(parents=True, exist_ok=True)
    resp = runtime.generate_plan({"request_id": request_id, "prompt": prompt})
    if (not resp.success or resp.score_plan is None) and retry_runtime is not None:
        print(
            f"[{expected_genre}] Initial attempt skipped ({resp.skip_reason}); retrying once with alternate sampling...",
            flush=True,
        )
        resp = retry_runtime.generate_plan({"request_id": f"{request_id}-retry", "prompt": prompt})

    print(
        f"[{expected_genre}] Neural response: success={resp.success} "
        f"latency={resp.latency_ms:.1f}ms usage={resp.usage}",
        flush=True,
    )
    if not resp.success or resp.score_plan is None:
        print(f"[{expected_genre}] FAILED: skip_reason={resp.skip_reason} error={resp.error_message}", flush=True)
        return {
            "expected_genre": expected_genre,
            "prompt": prompt,
            "success": False,
            "error": resp.error_message or resp.skip_reason,
        }

    plan_dict = resp.score_plan.to_schema_dict()
    plan_path = out_dir / "score_plan.json"
    plan_path.write_text(json.dumps(plan_dict, indent=2), encoding="utf-8")

    r_schema = schema_reward(plan_dict)
    r_genre = genre_rules_reward(plan_dict, genre=expected_genre)
    breakdown = composite_grpo_reward(plan_dict, genre=expected_genre)
    print(
        f"[{expected_genre}] ScorePlanV1 verified: bpm={plan_dict.get('bpm')} key={plan_dict.get('key')} "
        f"mode={plan_dict.get('mode')} genre={plan_dict.get('genre')} "
        f"sections={len(plan_dict.get('sections', []))} tracks={len(plan_dict.get('tracks', []))}",
        flush=True,
    )
    print(
        f"[{expected_genre}] Verifier rewards: schema={r_schema:.4f} genre_rules={r_genre:.4f} "
        f"total={breakdown.total_reward:.4f}",
        flush=True,
    )

    parsed = score_plan_to_parsed_prompt(plan_dict)
    # Keep target genre aligned when model emits an alias (e.g., ethiopian -> ethio_jazz)
    if not parsed.genre:
        parsed.genre = expected_genre
    perf_score = score_plan_to_performance_score(plan_dict)
    arrangement = build_arrangement_from_plan(plan_dict, parsed)
    print(
        f"[{expected_genre}] Adapted Arrangement: {arrangement.total_bars} bars, "
        f"{len(perf_score.sections)} sections, {len(arrangement.chord_map)} chords",
        flush=True,
    )

    midi_gen = MidiGenerator()
    midi_file = midi_gen.generate(arrangement, parsed)
    midi_path = out_dir / "apollo_smoke.mid"
    midi_file.save(str(midi_path))
    print(
        f"[{expected_genre}] Rendered MIDI: {midi_path} ({midi_path.stat().st_size:,} bytes, "
        f"{len(midi_file.tracks)} tracks)",
        flush=True,
    )

    result: Dict[str, Any] = {
        "expected_genre": expected_genre,
        "predicted_genre": plan_dict.get("genre"),
        "prompt": prompt,
        "success": True,
        "latency_ms": round(float(resp.latency_ms), 1),
        "schema_reward": round(float(r_schema), 4),
        "genre_rules_reward": round(float(r_genre), 4),
        "total_reward": round(float(breakdown.total_reward), 4),
        "midi_path": str(midi_path),
        "midi_tracks": len(midi_file.tracks),
        "total_bars": arrangement.total_bars,
    }

    if render_audio:
        renderer = AudioRenderer(use_fluidsynth=use_fluidsynth, genre=expected_genre, enable_hybrid_stems=True)
        wav_path = out_dir / "apollo_smoke.wav"
        rendered_ok = renderer.render_midi_file(str(midi_path), str(wav_path), parsed)
        report = renderer.get_last_render_report() or {}
        audio_analysis = report.get("audio_analysis") or {}
        spectral = audio_analysis.get("spectral") or {}
        drums = audio_analysis.get("drums") or {}
        issues = [str(i.get("message", "")) for i in (audio_analysis.get("issues") or [])]

        report_path = out_dir / "render_report.json"
        report_path.write_text(json.dumps(report, indent=2, default=str), encoding="utf-8")

        audio_passed = bool(rendered_ok and audio_analysis.get("passed", False))
        print(
            f"[{expected_genre}] Rendered WAV : {wav_path} ({wav_path.stat().st_size:,} bytes) "
            f"path={report.get('renderer_path')} audio_pass={audio_passed} "
            f"score={audio_analysis.get('genre_match_score')} "
            f"centroid={spectral.get('centroid_hz')}Hz flatness={spectral.get('flatness')} "
            f"drum_presence={drums.get('percussive_ratio')}",
            flush=True,
        )
        for iss in issues:
            print(f"    - {iss}", flush=True)

        result.update(
            {
                "wav_path": str(wav_path),
                "renderer_path": report.get("renderer_path"),
                "track_backends": report.get("hybrid_track_backends", []),
                "audio_passed": audio_passed,
                "genre_match_score": audio_analysis.get("genre_match_score"),
                "centroid_hz": spectral.get("centroid_hz"),
                "rolloff_hz": spectral.get("rolloff_hz"),
                "flatness": spectral.get("flatness"),
                "sub_bass_energy_ratio": spectral.get("sub_bass_energy_ratio"),
                "drum_presence": drums.get("percussive_ratio"),
                "onset_density": drums.get("onset_density"),
                "issues": issues,
            }
        )
        result["success"] = bool(result["success"] and audio_passed)

    return result


def main(argv: List[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Apollo local GGUF end-to-end smoke test & 5-genre benchmark")
    parser.add_argument(
        "--model",
        type=Path,
        default=REPO_ROOT / "models" / "gemma-4-E4B-it.Q4_K_M.gguf",
        help="Path to local GGUF model",
    )
    parser.add_argument(
        "--server-bin",
        type=Path,
        default=REPO_ROOT / "tools" / "llama-cpp" / "llama-server.exe",
        help="Path to llama-server executable",
    )
    parser.add_argument("--port", type=int, default=8091)
    parser.add_argument(
        "--prompt",
        type=str,
        default="smooth g-funk west coast beat at 92 bpm in G minor with funky bassline and talkbox lead",
    )
    parser.add_argument("--expected-genre", type=str, default="g_funk")
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=REPO_ROOT / "output" / "apollo_gguf_smoke",
    )
    parser.add_argument("--no-audio", action="store_true", help="Skip WAV audio rendering")
    parser.add_argument("--no-fluidsynth", action="store_true", help="Force procedural-only audio rendering")
    parser.add_argument(
        "--benchmark-5genres",
        action="store_true",
        help="Boot llama-server once and run end-to-end verification across g_funk, boom_bap, ethio_jazz, trap_soul, and house",
    )
    args = parser.parse_args(argv)

    if not args.model.is_file():
        raise FileNotFoundError(f"GGUF model not found: {args.model}")
    if not args.server_bin.is_file():
        raise FileNotFoundError(f"llama-server binary not found: {args.server_bin}")

    out_root = (REPO_ROOT / "output" / "apollo_gguf_benchmark") if (
        args.benchmark_5genres and args.output_dir == REPO_ROOT / "output" / "apollo_gguf_smoke"
    ) else args.output_dir
    out_root.mkdir(parents=True, exist_ok=True)
    log_path = out_root / "llama_server.log"

    cmd = [
        str(args.server_bin),
        "-m",
        str(args.model),
        "--host",
        "127.0.0.1",
        "--port",
        str(args.port),
        "-c",
        "4096",
        "-ngl",
        "99",
        "--reasoning-budget",
        "0",
    ]

    print(f"Starting llama-server on 127.0.0.1:{args.port} with {args.model.name} ...", flush=True)
    with log_path.open("w", encoding="utf-8") as log_fh:
        proc = subprocess.Popen(cmd, stdout=log_fh, stderr=subprocess.STDOUT)
        try:
            t_boot = time.perf_counter()
            base_url = f"http://127.0.0.1:{args.port}"
            _wait_for_health(base_url, timeout_s=90.0)
            print(f"llama-server healthy in {time.perf_counter() - t_boot:.2f}s", flush=True)

            cfg = NeuralBackendConfig(
                backend_name="apollo_gemma4_local_server",
                transport="remote_http",
                enabled=True,
                model_id="apollo-gemma-4-e4b-q4km",
                endpoint_url=f"{base_url}/v1/chat/completions",
                temperature=0.0,
                max_tokens=2048,
                timeout_seconds=120.0,
            )
            retry_cfg = NeuralBackendConfig(
                backend_name="apollo_gemma4_local_server",
                transport="remote_http",
                enabled=True,
                model_id="apollo-gemma-4-e4b-q4km",
                endpoint_url=f"{base_url}/v1/chat/completions",
                temperature=0.15,
                max_tokens=2048,
                timeout_seconds=120.0,
            )
            runtime = create_neural_runtime(cfg)
            retry_runtime = create_neural_runtime(retry_cfg)

            if args.benchmark_5genres:
                results: List[Dict[str, Any]] = []
                for idx, (genre_name, prompt_text) in enumerate(BENCHMARK_5GENRE_PROMPTS, start=1):
                    res = _run_single_prompt(
                        runtime,
                        request_id=f"bench-{idx}-{genre_name}",
                        prompt=prompt_text,
                        expected_genre=genre_name,
                        out_dir=out_root / genre_name,
                        render_audio=not args.no_audio,
                        use_fluidsynth=not args.no_fluidsynth,
                        retry_runtime=retry_runtime,
                    )
                    results.append(res)

                all_passed = all(bool(r.get("success")) for r in results)
                summary = {
                    "all_passed": all_passed,
                    "passed_count": sum(1 for r in results if r.get("success")),
                    "total_count": len(results),
                    "use_fluidsynth": not args.no_fluidsynth,
                    "results": results,
                }
                summary_path = out_root / "benchmark_5genres_summary.json"
                summary_path.write_text(json.dumps(summary, indent=2), encoding="utf-8")
                print(
                    f"\n5-Genre Benchmark Complete: {summary['passed_count']}/{summary['total_count']} passed "
                    f"(summary: {summary_path})",
                    flush=True,
                )
                return 0 if all_passed else 1

            single = _run_single_prompt(
                runtime,
                request_id="smoke-1",
                prompt=args.prompt,
                expected_genre=args.expected_genre,
                out_dir=out_root,
                render_audio=not args.no_audio,
                use_fluidsynth=not args.no_fluidsynth,
                retry_runtime=retry_runtime,
            )
            return 0 if single.get("success") else 1
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()


if __name__ == "__main__":
    raise SystemExit(main())
