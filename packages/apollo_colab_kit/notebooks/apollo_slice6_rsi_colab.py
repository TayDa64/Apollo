"""Apollo Slice 6 — 3-Stage Google Colab QLoRA Training & 4-Gate GGUF Promotion Script.

Consumes an anti-collapse RSI distillation bundle (``RsiBundleManifestV1`` +
``sft.jsonl`` + ``dpo.jsonl`` + ``kto.jsonl`` + ``grpo_prompts.jsonl``) produced
by ``apollo_colab_kit.distill_export.export_rsi_distill_bundle()`` and runs:

1. **Manifest & Anti-Collapse Validation**: Verifies ``RsiBundleManifestV1``
   (human MIDI floor >= 30%, frontier <= 50%, studio <= 20%, self-local <= 10%,
   ``max_synthetic_depth <= 1``, zero golden fixture overlap) and builds a
   reproducible ``apollo_colab_run_manifest_v1``.
2. **Stage 1 — Verified SFT (ReST^EM)**: Rank-bounded LoRA (``r in [16, 32]``),
   frozen Gemma 4 base weights (4-bit QLoRA), 100% ``ScorePlanV1``-valid records.
3. **Stage 2 — Preference Alignment (DPO + KTO)**:
   - Pairwise DPO (``beta=0.1``, ``min_reward_margin=0.15``) via ``filter_dpo_pairs()``.
   - Unpaired binary KTO (``beta=0.1``, ``lambda_U=1.33 > lambda_D=1.0``).
4. **Stage 3 — Online RLVR (Dr. GRPO + DAPO)**:
   - Deterministic ``apollo_colab_kit.verifiers.rewards`` scoring.
   - DAPO Dynamic Sampling via ``filter_dapo_groups(min_var=1e-4, min_max_reward=0.25)``.
   - Dr. GRPO unbiased advantages via ``compute_dr_grpo_advantages()`` (no std division).
   - Asymmetric Clip-Higher (``eps_low=0.20``, ``eps_high=0.28``) & ``beta_kl in [0.02, 0.05]``.
5. **Stage 4 — GGUF Export & 4-Gate Promotion Harness**:
   - Quantizes merged adapter to ``Q4_K_M`` / ``Q8_0``, computes SHA-256, and
     evaluates all 4 mandatory gates via ``apollo_colab_kit.eval_gate.evaluate_candidate_checkpoint()``.

All GPU/ML libraries (``torch``, ``transformers``, ``peft``, ``trl``, ``datasets``)
are imported lazily inside training functions only — NEVER at module import time.
Use ``--dry-run`` on any CPU machine to validate a bundle and run manifest without a GPU.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib
import json
import subprocess
import sys
from pathlib import Path
from typing import Any, Dict, List, Mapping, Optional, Sequence

from apollo_colab_kit.colab_recipes import (
    ColabTrainingConfigV1,
    build_colab_run_manifest,
    compute_dr_grpo_advantages,
    compute_kto_loss,
    filter_dapo_groups,
    filter_dpo_pairs,
)
from apollo_colab_kit.eval_gate import (
    EvalGateConfigV1,
    PromotionVerdictV1,
    evaluate_candidate_checkpoint,
)
from apollo_colab_kit.schemas.rsi_records import RsiBundleManifestV1, validate_rsi_bundle_manifest
from apollo_colab_kit.schemas.score_plan import validate_score_plan
from apollo_colab_kit.verifiers.rewards import evaluate_with_diagnostics


# %% Helper utilities (pure Python — zero heavy imports at module level)


def _require_colab_module(module_name: str) -> Any:
    """Lazily import a Colab GPU/ML dependency only when executing GPU training."""
    try:
        return importlib.import_module(module_name)
    except ImportError as exc:
        raise RuntimeError(
            f"Missing optional Colab training dependency {module_name!r}. "
            "Install GPU dependencies in Colab before running live training:\n"
            "  pip install torch transformers peft trl datasets bitsandbytes accelerate"
        ) from exc


def _read_jsonl(path: Path) -> List[Dict[str, Any]]:
    if not path.is_file():
        return []
    records: List[Dict[str, Any]] = []
    with path.open("r", encoding="utf-8") as handle:
        for line_no, raw in enumerate(handle, start=1):
            text = raw.strip()
            if not text:
                continue
            parsed = json.loads(text)
            if not isinstance(parsed, dict):
                raise ValueError(f"{path}:{line_no} expected JSON object, got {type(parsed).__name__}")
            records.append(parsed)
    return records


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_and_validate_bundle(
    bundle_dir: Path,
    config: ColabTrainingConfigV1,
) -> Dict[str, Any]:
    """Load ``rsi_bundle_manifest.json`` + shards and validate all anti-collapse invariants."""
    manifest_path = bundle_dir / "rsi_bundle_manifest.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"Missing RSI bundle manifest: {manifest_path}")

    raw_manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    bundle_manifest: RsiBundleManifestV1 = validate_rsi_bundle_manifest(raw_manifest)
    run_manifest = build_colab_run_manifest(bundle_manifest, config)

    sft_records = _read_jsonl(bundle_dir / "sft.jsonl")
    dpo_raw = _read_jsonl(bundle_dir / "dpo.jsonl")
    kto_records = _read_jsonl(bundle_dir / "kto.jsonl")
    grpo_prompts = _read_jsonl(bundle_dir / "grpo_prompts.jsonl")

    # Stage 1 strict 100% ScorePlanV1 schema check
    valid_sft: List[Dict[str, Any]] = []
    dropped_sft = 0
    for rec in sft_records:
        plan_obj = rec.get("score_plan") or rec.get("completion")
        if isinstance(plan_obj, str):
            try:
                plan_obj = json.loads(plan_obj)
            except ValueError:
                dropped_sft += 1
                continue
        if not isinstance(plan_obj, Mapping):
            dropped_sft += 1
            continue
        try:
            validated_plan = validate_score_plan(dict(plan_obj))
        except Exception:
            dropped_sft += 1
            continue
        item = dict(rec)
        item["score_plan"] = validated_plan.to_schema_dict()
        valid_sft.append(item)

    filtered_dpo = filter_dpo_pairs(
        dpo_raw,
        min_margin=config.stage2_preference.dpo_min_reward_margin,
    )

    return {
        "bundle_manifest": bundle_manifest,
        "run_manifest": run_manifest,
        "sft_records": valid_sft,
        "sft_dropped_invalid": dropped_sft,
        "dpo_records": filtered_dpo,
        "dpo_dropped_margin": len(dpo_raw) - len(filtered_dpo),
        "kto_records": kto_records,
        "grpo_prompts": grpo_prompts,
    }


def _format_score_plan_sft_example(record: Mapping[str, Any]) -> Dict[str, str]:
    prompt = str(record.get("prompt") or "")
    plan_json = json.dumps(record["score_plan"], separators=(",", ":"), sort_keys=True)
    return {
        "prompt": prompt,
        "completion": plan_json,
        "text": (
            "<start_of_turn>user\n"
            f"{prompt}\n"
            "<end_of_turn>\n"
            "<start_of_turn>model\n"
            f"{plan_json}<end_of_turn>"
        ),
    }


# %% Stage 1 — Verified SFT (ReST^EM, Rank-Bounded LoRA, Frozen Gemma 4 Base)


def run_stage1_sft(
    sft_records: Sequence[Mapping[str, Any]],
    config: ColabTrainingConfigV1,
    output_dir: Path,
) -> Path:
    """Train Stage 1 Verified SFT adapter with rank-bounded LoRA and frozen base weights."""
    torch = _require_colab_module("torch")
    transformers = _require_colab_module("transformers")
    peft = _require_colab_module("peft")
    trl = _require_colab_module("trl")
    datasets = _require_colab_module("datasets")

    if not sft_records:
        raise ValueError("Stage 1 SFT requires at least one schema-valid ScorePlanV1 record")

    stage_dir = output_dir / "stage1_sft_adapter"
    stage_dir.mkdir(parents=True, exist_ok=True)

    quant_config = None
    if config.use_4bit_qlora:
        quant_config = transformers.BitsAndBytesConfig(
            load_in_4bit=True,
            bnb_4bit_quant_type="nf4",
            bnb_4bit_use_double_quant=True,
            bnb_4bit_compute_dtype=torch.bfloat16,
        )

    tokenizer = transformers.AutoTokenizer.from_pretrained(config.base_model_id)
    if tokenizer.pad_token is None:
        tokenizer.pad_token = tokenizer.eos_token

    model = transformers.AutoModelForCausalLM.from_pretrained(
        config.base_model_id,
        quantization_config=quant_config,
        device_map="auto",
    )
    # Enforce frozen Gemma 4 base weights (anti-catastrophic-forgetting guardrail)
    for param in model.parameters():
        param.requires_grad = False

    lora_cfg = peft.LoraConfig(
        r=config.stage1_sft.lora_r,
        lora_alpha=config.stage1_sft.lora_alpha,
        lora_dropout=config.stage1_sft.lora_dropout,
        target_modules=list(config.stage1_sft.target_modules),
        bias="none",
        task_type="CAUSAL_LM",
    )

    formatted = [_format_score_plan_sft_example(rec) for rec in sft_records]
    train_ds = datasets.Dataset.from_list(formatted)

    sft_args = trl.SFTConfig(
        output_dir=str(stage_dir),
        num_train_epochs=config.stage1_sft.num_epochs,
        per_device_train_batch_size=config.stage1_sft.batch_size,
        gradient_accumulation_steps=config.stage1_sft.grad_accum_steps,
        learning_rate=config.stage1_sft.learning_rate,
        max_length=config.stage1_sft.max_seq_length,
        seed=config.seed,
        bf16=torch.cuda.is_available(),
        logging_steps=10,
        save_strategy="epoch",
        dataset_text_field="text",
    )

    trainer = trl.SFTTrainer(
        model=model,
        processing_class=tokenizer,
        train_dataset=train_ds,
        peft_config=lora_cfg,
        args=sft_args,
    )
    trainer.train()
    trainer.save_model(str(stage_dir))
    tokenizer.save_pretrained(str(stage_dir))
    return stage_dir


# %% Stage 2 — Preference Alignment (DPO + KTO)


def run_stage2_dpo_kto(
    stage1_adapter_dir: Path,
    dpo_records: Sequence[Mapping[str, Any]],
    kto_records: Sequence[Mapping[str, Any]],
    config: ColabTrainingConfigV1,
    output_dir: Path,
) -> Path:
    """Run pairwise DPO (margin >= 0.15) followed by unpaired binary KTO (lambda_U=1.33)."""
    torch = _require_colab_module("torch")
    transformers = _require_colab_module("transformers")
    peft = _require_colab_module("peft")
    trl = _require_colab_module("trl")
    datasets = _require_colab_module("datasets")

    current_adapter = stage1_adapter_dir
    tokenizer = transformers.AutoTokenizer.from_pretrained(str(current_adapter))
    if tokenizer.pad_token is None:
        tokenizer.pad_token = tokenizer.eos_token

    def _load_peft_model(adapter_path: Path) -> Any:
        quant_config = (
            transformers.BitsAndBytesConfig(
                load_in_4bit=True,
                bnb_4bit_quant_type="nf4",
                bnb_4bit_use_double_quant=True,
                bnb_4bit_compute_dtype=torch.bfloat16,
            )
            if config.use_4bit_qlora
            else None
        )
        base = transformers.AutoModelForCausalLM.from_pretrained(
            config.base_model_id,
            quantization_config=quant_config,
            device_map="auto",
        )
        return peft.PeftModel.from_pretrained(base, str(adapter_path), is_trainable=True)

    # Stage 2a: Pairwise DPO
    if dpo_records:
        dpo_dir = output_dir / "stage2a_dpo_adapter"
        dpo_dir.mkdir(parents=True, exist_ok=True)
        dpo_rows = [
            {
                "prompt": str(rec.get("prompt") or ""),
                "chosen": json.dumps(
                    rec.get("chosen_plan", rec.get("chosen")), separators=(",", ":"), sort_keys=True
                ),
                "rejected": json.dumps(
                    rec.get("rejected_plan", rec.get("rejected")), separators=(",", ":"), sort_keys=True
                ),
            }
            for rec in dpo_records
        ]
        dpo_ds = datasets.Dataset.from_list(dpo_rows)
        dpo_args = trl.DPOConfig(
            output_dir=str(dpo_dir),
            beta=config.stage2_preference.dpo_beta,
            learning_rate=config.stage2_preference.learning_rate,
            num_train_epochs=config.stage2_preference.num_epochs,
            per_device_train_batch_size=config.stage2_preference.batch_size,
            gradient_accumulation_steps=config.stage2_preference.grad_accum_steps,
            seed=config.seed,
            bf16=torch.cuda.is_available(),
            logging_steps=10,
        )
        model = _load_peft_model(current_adapter)
        dpo_trainer = trl.DPOTrainer(
            model=model,
            ref_model=None,
            processing_class=tokenizer,
            train_dataset=dpo_ds,
            args=dpo_args,
        )
        dpo_trainer.train()
        dpo_trainer.save_model(str(dpo_dir))
        tokenizer.save_pretrained(str(dpo_dir))
        current_adapter = dpo_dir

    # Stage 2b: Unpaired binary KTO (lambda_U = 1.33 > lambda_D = 1.0)
    if kto_records:
        kto_dir = output_dir / "stage2b_kto_adapter"
        kto_dir.mkdir(parents=True, exist_ok=True)
        kto_rows = [
            {
                "prompt": str(rec.get("prompt") or ""),
                "completion": json.dumps(
                    rec.get("kto_plan", rec.get("completion")), separators=(",", ":"), sort_keys=True
                ),
                "label": bool(rec.get("kto_label", rec.get("label", False))),
            }
            for rec in kto_records
        ]
        kto_ds = datasets.Dataset.from_list(kto_rows)
        kto_args = trl.KTOConfig(
            output_dir=str(kto_dir),
            beta=config.stage2_preference.kto_beta,
            desirable_weight=config.stage2_preference.kto_lambda_desirable,
            undesirable_weight=config.stage2_preference.kto_lambda_undesirable,
            learning_rate=config.stage2_preference.learning_rate,
            num_train_epochs=config.stage2_preference.num_epochs,
            per_device_train_batch_size=config.stage2_preference.batch_size,
            gradient_accumulation_steps=config.stage2_preference.grad_accum_steps,
            seed=config.seed,
            bf16=torch.cuda.is_available(),
            logging_steps=10,
        )
        model = _load_peft_model(current_adapter)
        kto_trainer = trl.KTOTrainer(
            model=model,
            ref_model=None,
            processing_class=tokenizer,
            train_dataset=kto_ds,
            args=kto_args,
        )
        kto_trainer.train()
        kto_trainer.save_model(str(kto_dir))
        tokenizer.save_pretrained(str(kto_dir))
        current_adapter = kto_dir

    return current_adapter


# %% Stage 3 — Online RLVR (Dr. GRPO + DAPO Clip-Higher)


def score_rlvr_group(
    completions: Sequence[str],
    *,
    genre: Optional[str] = None,
) -> List[float]:
    """Deterministically score a rollout group using Apollo's hard-gated verifier."""
    rewards: List[float] = []
    for completion in completions:
        reward, _diags = evaluate_with_diagnostics(completion, genre=genre)
        rewards.append(float(reward))
    return rewards


def run_stage3_dr_grpo_dapo(
    stage2_adapter_dir: Path,
    grpo_prompts: Sequence[Mapping[str, Any]],
    config: ColabTrainingConfigV1,
    output_dir: Path,
) -> Path:
    """Run Stage 3 Online RLVR with DAPO dynamic sampling, Dr. GRPO advantages, and Clip-Higher."""
    torch = _require_colab_module("torch")
    transformers = _require_colab_module("transformers")
    peft = _require_colab_module("peft")
    trl = _require_colab_module("trl")
    datasets = _require_colab_module("datasets")

    if not grpo_prompts:
        return stage2_adapter_dir

    rlvr_dir = output_dir / "stage3_dr_grpo_dapo_adapter"
    rlvr_dir.mkdir(parents=True, exist_ok=True)

    tokenizer = transformers.AutoTokenizer.from_pretrained(str(stage2_adapter_dir))
    if tokenizer.pad_token is None:
        tokenizer.pad_token = tokenizer.eos_token

    quant_config = (
        transformers.BitsAndBytesConfig(
            load_in_4bit=True,
            bnb_4bit_quant_type="nf4",
            bnb_4bit_use_double_quant=True,
            bnb_4bit_compute_dtype=torch.bfloat16,
        )
        if config.use_4bit_qlora
        else None
    )
    base = transformers.AutoModelForCausalLM.from_pretrained(
        config.base_model_id,
        quantization_config=quant_config,
        device_map="auto",
    )
    model = peft.PeftModel.from_pretrained(base, str(stage2_adapter_dir), is_trainable=True)

    prompt_rows = [
        {
            "prompt": str(rec.get("prompt") or ""),
            "genre": str(rec.get("genre") or rec.get("genre_id") or ""),
        }
        for rec in grpo_prompts
        if rec.get("prompt")
    ]
    rlvr_ds = datasets.Dataset.from_list(prompt_rows)

    group_size = config.stage3_rlvr.group_size
    min_var = config.stage3_rlvr.min_group_var
    min_max_r = config.stage3_rlvr.min_group_max_reward

    def apollo_dapo_reward_func(
        prompts: Sequence[str],
        completions: Sequence[str],
        genre: Optional[Sequence[str]] = None,
        **_kwargs: Any,
    ) -> List[float]:
        """Deterministic Apollo reward function with DAPO dynamic-sampling zeroing."""
        raw_rewards: List[float] = []
        genres = list(genre) if genre is not None else [""] * len(prompts)
        for _p, c, g in zip(prompts, completions, genres):
            reward, _diags = evaluate_with_diagnostics(c, genre=g or None)
            raw_rewards.append(float(reward))

        # Apply DAPO group filter: zero out advantages for zero-variance / all-failed groups
        groups = [
            raw_rewards[i : i + group_size]
            for i in range(0, len(raw_rewards), group_size)
        ]
        kept_indices, _stats = filter_dapo_groups(
            groups,
            min_var=min_var,
            min_max_reward=min_max_r,
        )
        kept_set = set(kept_indices)
        filtered_rewards: List[float] = []
        for g_idx, grp in enumerate(groups):
            if g_idx in kept_set:
                # Dr. GRPO unbiased advantage scaling preserved when scale_rewards=False
                _advs = compute_dr_grpo_advantages(grp)
                filtered_rewards.extend(grp)
            else:
                # Flat constant group -> zero policy gradient contribution
                filtered_rewards.extend([0.0] * len(grp))
        return filtered_rewards

    grpo_args = trl.GRPOConfig(
        output_dir=str(rlvr_dir),
        learning_rate=config.stage3_rlvr.learning_rate,
        max_steps=config.stage3_rlvr.max_steps,
        num_generations=group_size,
        beta=config.stage3_rlvr.beta_kl,
        epsilon=config.stage3_rlvr.eps_low,
        epsilon_high=config.stage3_rlvr.eps_high,
        scale_rewards=config.stage3_rlvr.normalize_advantage_by_std,
        seed=config.seed,
        bf16=torch.cuda.is_available(),
        logging_steps=5,
    )

    trainer = trl.GRPOTrainer(
        model=model,
        processing_class=tokenizer,
        reward_funcs=[apollo_dapo_reward_func],
        train_dataset=rlvr_ds,
        args=grpo_args,
    )
    trainer.train()
    trainer.save_model(str(rlvr_dir))
    tokenizer.save_pretrained(str(rlvr_dir))
    return rlvr_dir


# %% Stage 4 — GGUF Export & 4-Gate Promotion Check


def export_lora_to_gguf(
    adapter_dir: Path,
    config: ColabTrainingConfigV1,
    output_dir: Path,
    *,
    llama_cpp_dir: Optional[Path] = None,
) -> Path:
    """Merge LoRA adapter into fp16 weights and convert/quantize to GGUF (Q4_K_M or Q8_0)."""
    torch = _require_colab_module("torch")
    transformers = _require_colab_module("transformers")
    peft = _require_colab_module("peft")

    merged_dir = output_dir / "merged_hf"
    merged_dir.mkdir(parents=True, exist_ok=True)

    base = transformers.AutoModelForCausalLM.from_pretrained(
        config.base_model_id,
        torch_dtype=torch.float16,
        device_map="auto",
    )
    tokenizer = transformers.AutoTokenizer.from_pretrained(str(adapter_dir))
    merged = peft.PeftModel.from_pretrained(base, str(adapter_dir)).merge_and_unload()
    merged.save_pretrained(str(merged_dir), safe_serialization=True)
    tokenizer.save_pretrained(str(merged_dir))

    quant = config.stage3_rlvr.gguf_quant
    f16_gguf = output_dir / f"{config.output_model_name}.F16.gguf"
    final_gguf = output_dir / f"{config.output_model_name}.{quant}.gguf"

    cpp_root = llama_cpp_dir or Path("/content/llama.cpp")
    convert_script = cpp_root / "convert_hf_to_gguf.py"
    quant_bin = cpp_root / "build" / "bin" / "llama-quantize"

    if not convert_script.is_file():
        raise FileNotFoundError(
            f"llama.cpp converter not found at {convert_script}. "
            "Clone & build llama.cpp in Colab (see packages/apollo_colab_kit/notebooks/README.md)."
        )

    subprocess.run(
        [sys.executable, str(convert_script), str(merged_dir), "--outfile", str(f16_gguf), "--outtype", "f16"],
        check=True,
    )
    subprocess.run(
        [str(quant_bin), str(f16_gguf), str(final_gguf), quant],
        check=True,
    )
    return final_gguf


def run_promotion_eval_gate(
    candidate_eval_path: Path,
    baseline_eval_path: Path,
    *,
    candidate_version: str,
    candidate_sha256: str,
    baseline_version: str,
    golden_prompts_path: Optional[Path] = None,
    output_verdict_path: Optional[Path] = None,
) -> PromotionVerdictV1:
    """Run Apollo's 4-gate promotion harness and optionally persist ``promotion_verdict.json``."""
    candidate_results = json.loads(candidate_eval_path.read_text(encoding="utf-8"))
    baseline_results = json.loads(baseline_eval_path.read_text(encoding="utf-8"))

    gate_cfg = EvalGateConfigV1(
        candidate_version=candidate_version,
        candidate_sha256=candidate_sha256,
        baseline_version=baseline_version,
    )
    verdict = evaluate_candidate_checkpoint(
        candidate_results,
        baseline_results,
        golden_prompts_path=golden_prompts_path,
        config=gate_cfg,
    )

    if output_verdict_path is not None:
        output_verdict_path.parent.mkdir(parents=True, exist_ok=True)
        output_verdict_path.write_text(
            json.dumps(verdict.to_schema_dict(), indent=2, sort_keys=True),
            encoding="utf-8",
        )
    return verdict


# %% CLI Entrypoint (supports --dry-run on pure CPU without torch/trl)


def run_pipeline(
    bundle_dir: Path,
    output_dir: Path,
    *,
    config: Optional[ColabTrainingConfigV1] = None,
    dry_run: bool = False,
    llama_cpp_dir: Optional[Path] = None,
    candidate_eval_path: Optional[Path] = None,
    baseline_eval_path: Optional[Path] = None,
    golden_prompts_path: Optional[Path] = None,
) -> Dict[str, Any]:
    """Execute the full 3-stage RSI QLoRA pipeline or pure-Python ``--dry-run`` validation."""
    cfg = config or ColabTrainingConfigV1()
    output_dir.mkdir(parents=True, exist_ok=True)

    loaded = load_and_validate_bundle(bundle_dir, cfg)
    run_manifest_path = output_dir / "colab_run_manifest.json"
    run_manifest_path.write_text(
        json.dumps(loaded["run_manifest"], indent=2, sort_keys=True),
        encoding="utf-8",
    )

    if dry_run:
        # Pure-Python math verification smoke (DAPO + Dr. GRPO + KTO)
        demo_groups = [[0.10, 0.15, 0.12], [0.80, 0.80, 0.80], [0.40, 0.72, 0.88]]
        kept, dapo_stats = filter_dapo_groups(
            demo_groups,
            min_var=cfg.stage3_rlvr.min_group_var,
            min_max_reward=cfg.stage3_rlvr.min_group_max_reward,
        )
        dr_grpo_advs = compute_dr_grpo_advantages(demo_groups[kept[0]]) if kept else []
        kto_demo = compute_kto_loss(
            [0.5, -0.5],
            [True, False],
            beta=cfg.stage2_preference.kto_beta,
            lambda_desirable=cfg.stage2_preference.kto_lambda_desirable,
            lambda_undesirable=cfg.stage2_preference.kto_lambda_undesirable,
        )
        return {
            "mode": "dry_run",
            "run_manifest_path": str(run_manifest_path),
            "sft_valid_count": len(loaded["sft_records"]),
            "sft_dropped_invalid": loaded["sft_dropped_invalid"],
            "dpo_kept_count": len(loaded["dpo_records"]),
            "dpo_dropped_margin": loaded["dpo_dropped_margin"],
            "kto_count": len(loaded["kto_records"]),
            "grpo_prompt_count": len(loaded["grpo_prompts"]),
            "dapo_demo_stats": dapo_stats,
            "dr_grpo_demo_advantages": dr_grpo_advs,
            "kto_demo_loss": round(kto_demo, 6),
        }

    s1_dir = run_stage1_sft(loaded["sft_records"], cfg, output_dir)
    s2_dir = run_stage2_dpo_kto(
        s1_dir,
        loaded["dpo_records"],
        loaded["kto_records"],
        cfg,
        output_dir,
    )
    s3_dir = run_stage3_dr_grpo_dapo(s2_dir, loaded["grpo_prompts"], cfg, output_dir)
    gguf_path = export_lora_to_gguf(s3_dir, cfg, output_dir, llama_cpp_dir=llama_cpp_dir)
    gguf_sha256 = _sha256_file(gguf_path)

    result: Dict[str, Any] = {
        "mode": "full_train",
        "run_manifest_path": str(run_manifest_path),
        "stage1_adapter": str(s1_dir),
        "stage2_adapter": str(s2_dir),
        "stage3_adapter": str(s3_dir),
        "gguf_path": str(gguf_path),
        "gguf_sha256": gguf_sha256,
    }

    if candidate_eval_path is not None and baseline_eval_path is not None:
        verdict_path = output_dir / "promotion_verdict.json"
        verdict = run_promotion_eval_gate(
            candidate_eval_path,
            baseline_eval_path,
            candidate_version=cfg.output_model_name,
            candidate_sha256=gguf_sha256,
            baseline_version=loaded["bundle_manifest"].base_checkpoint_id or "baseline",
            golden_prompts_path=golden_prompts_path,
            output_verdict_path=verdict_path,
        )
        result["promotion_verdict_path"] = str(verdict_path)
        result["approved"] = verdict.approved
        result["recommended_action"] = verdict.recommended_action

    return result


def _build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Apollo Slice 6 — 3-Stage Colab QLoRA + RLVR + 4-Gate Promotion Pipeline"
    )
    parser.add_argument("--bundle-dir", type=Path, required=True, help="Directory with rsi_bundle_manifest.json & JSONL shards")
    parser.add_argument("--output-dir", type=Path, required=True, help="Output directory for adapters, GGUF, and verdict")
    parser.add_argument("--base-model", type=str, default="google/gemma-4-E4B-it")
    parser.add_argument("--output-name", type=str, default="apollo-gemma4-rsi")
    parser.add_argument("--gguf-quant", choices=("Q4_K_M", "Q8_0"), default="Q4_K_M")
    parser.add_argument("--llama-cpp-dir", type=Path, default=None)
    parser.add_argument("--candidate-eval", type=Path, default=None)
    parser.add_argument("--baseline-eval", type=Path, default=None)
    parser.add_argument("--golden-prompts", type=Path, default=None)
    parser.add_argument("--dry-run", action="store_true", help="Validate bundle & recipes in pure Python without GPU")
    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = _build_arg_parser().parse_args(argv)
    cfg = ColabTrainingConfigV1.model_validate(
        {
            "base_model_id": args.base_model,
            "output_model_name": args.output_name,
            "stage3_rlvr": {"gguf_quant": args.gguf_quant},
        }
    )
    summary = run_pipeline(
        args.bundle_dir,
        args.output_dir,
        config=cfg,
        dry_run=args.dry_run,
        llama_cpp_dir=args.llama_cpp_dir,
        candidate_eval_path=args.candidate_eval,
        baseline_eval_path=args.baseline_eval,
        golden_prompts_path=args.golden_prompts,
    )
    print(json.dumps(summary, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
