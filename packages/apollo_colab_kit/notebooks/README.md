# Apollo Slice 6 — Google Colab QLoRA & RLVR Training Notebooks

This directory contains Apollo's runnable Slow-Loop post-training script for upgrading **Apollo Local** (`Gemma 4` GGUF) from a verified `RsiBundleManifestV1` accumulation bundle without synthetic model collapse.

## Architecture Overview

`apollo_slice6_rsi_colab.py` executes the 3-stage post-training pipeline defined in the Apollo RSI Blueprint (§5.3), keeping `packages/apollo_colab_kit/` 100% pure Python at import time (all `torch`/`transformers`/`peft`/`trl`/`datasets` imports are strictly lazy inside GPU functions):

1. **Anti-Collapse Manifest Validation (`RsiBundleManifestV1`)**
   - Hard-enforces Gerstgrasser accumulation floors/caps before any training starts:
     - `human_midi_ratio >= 0.30` (permanent human MIDI anchor floor)
     - `frontier_distill_ratio <= 0.50`
     - `studio_pref_ratio <= 0.20`
     - `self_local_synthetic_ratio <= 0.10`
     - `max_synthetic_depth <= 1`
     - `golden_leakage_checked == True` and `golden_overlap_count == 0`
2. **Stage 1 — Verified SFT (`ReST^EM`)**
   - Consumes `sft.jsonl` filtered to 100% valid `ScorePlanV1` records.
   - Freezes Gemma 4 base weights (4-bit NF4 QLoRA) and trains a rank-bounded LoRA adapter (`r in [16, 32]`).
3. **Stage 2 — Preference Alignment (`DPO + KTO`)**
   - **DPO** (`beta=0.1`): filters `dpo.jsonl` via `filter_dpo_pairs(min_margin=0.15)` so only high-margin multi-take / Frontier-vs-Local pairs update weights.
   - **KTO** (`beta=0.1`, `lambda_undesirable=1.33 > lambda_desirable=1.0`): aligns on unpaired binary kept/undone studio feedback in `kto.jsonl` using Kahneman-Tversky loss aversion.
4. **Stage 3 — Online RLVR (`Dr. GRPO + DAPO`)**
   - Scores rollout groups on `grpo_prompts.jsonl` using Apollo's pure-Python deterministic verifier (`apollo_colab_kit.verifiers.rewards.evaluate_with_diagnostics`).
   - Applies **DAPO Dynamic Sampling** (`filter_dapo_groups(min_var=1e-4, min_max_reward=0.25)`) to discard zero-variance and all-failed groups.
   - Computes **Dr. GRPO unbiased advantages** (`A_i = R_i - mean(R)`, NO std division) with **Clip-Higher** (`eps_low=0.20`, `eps_high=0.28`) and `beta_kl in [0.02, 0.05]`.
5. **Stage 4 — GGUF Export & 4-Gate Promotion Harness (`eval_gate.py`)**
   - Merges the LoRA adapter, converts/quantizes to `Q4_K_M` or `Q8_0` via `llama.cpp`, computes SHA-256, and evaluates all 4 mandatory gates via `apollo_colab_kit.eval_gate.evaluate_candidate_checkpoint()`:
     1. **Gate 1 — Frozen Golden Regression**: 100% `ScorePlanV1` validity + zero regression on all 22 prompts in `tests/fixtures/golden_prompts.json`.
     2. **Gate 2 — Long-Tail Genre Adherence**: mean `R_det >= baseline + 0.02` and zero per-genre regression `> 0.03` on rare styles (`tezeta_6_8`, `ethio_jazz`, `eskista`, `g_funk`, `amapiano`, `neo_soul`).
     3. **Gate 3 — Diversity & Anti-Collapse**: mean inter-sample structural Jaccard `<= 0.45` and pitch-class/rhythmic entropy drop `<= 5%`.
     4. **Gate 4 — Runtime Contract**: 100% strict `neural_io_v1` pass rate and `p95_latency_ms <= 4500ms`.

---

## Quick Start in Google Colab (L4 / A100 Recommended)

### 1. Install `apollo-colab-kit` & GPU Dependencies

```bash
pip install -e ./packages/apollo_colab_kit
pip install torch transformers peft trl datasets bitsandbytes accelerate
```

*(Optional — for Stage 4 GGUF quantization inside Colab)*:

```bash
git clone https://github.com/ggml-org/llama.cpp /content/llama.cpp
cmake -S /content/llama.cpp -B /content/llama.cpp/build -DLLAMA_CURL=OFF
cmake --build /content/llama.cpp/build --target llama-quantize -j
```

### 2. Validate Bundle Locally or on CPU (`--dry-run`)

No GPU or `torch` required — validates `rsi_bundle_manifest.json`, checks all `sft.jsonl` records against `ScorePlanV1`, applies `filter_dpo_pairs`, and writes `colab_run_manifest.json`:

```bash
python packages/apollo_colab_kit/notebooks/apollo_slice6_rsi_colab.py \
  --bundle-dir /content/drive/MyDrive/apollo_rsi_bundle \
  --output-dir /content/apollo_run_out \
  --dry-run
```

### 3. Run Full 3-Stage Training + GGUF Export + 4-Gate Promotion Check

```bash
python packages/apollo_colab_kit/notebooks/apollo_slice6_rsi_colab.py \
  --bundle-dir /content/drive/MyDrive/apollo_rsi_bundle \
  --output-dir /content/apollo_run_out \
  --base-model google/gemma-4-E4B-it \
  --output-name apollo-gemma4-rsi-v1 \
  --gguf-quant Q4_K_M \
  --llama-cpp-dir /content/llama.cpp \
  --candidate-eval /content/apollo_run_out/candidate_eval.json \
  --baseline-eval /content/drive/MyDrive/apollo_baseline_eval.json \
  --golden-prompts tests/fixtures/golden_prompts.json
```

### 4. Promote Verified Checkpoint Back in Apollo Desktop

Copy the quantized `.gguf` and `promotion_verdict.json` (`approved: true`, `recommended_action: "promote"`) to your workstation and promote via Apollo's `rsi/promote_checkpoint` JSON-RPC endpoint (which re-verifies `verdict.approved == True` and the GGUF SHA-256 before atomically updating the active checkpoint pointer with 1-click rollback support).
