"""Mine rank 2-5 hard negatives for the 2nd-stage TinyTransformerReranker and score with llm-jp-3-1.8b.

Strict anti-leakage:
  Excludes every group whose reading appears in AJIMEE-Bench (all splits) or Tatoeba regression.

Pipeline:
  1. Load already-scored train groups from teacher_scores_llmjp_full.jsonl (never touching dev split).
  2. Load unscored candidate groups from v7-candidates-dictfreq.tsv, examples.jsonl,
     and build/neural-reranker-examples.jsonl (deduplicated against existing train+dev keys and eval sets).
  3. Score all candidate groups with the current distilled student (distilled_best.pt) on GPU.
  4. Identify rank 2-5 hard negatives (0-indexed gold rank in [1, 4]) under:
       - Runtime-like blend: (1 - alpha) * z(stage1) + alpha * z(student)  [blend_miss]
       - Standalone student: student scores only                           [student_miss]
  5. Score any unscored mined hard negatives with llm-jp/llm-jp-3-1.8b (use_kernels=False, bfloat16).
  6. Filter out label-noise cases where even the teacher ranks gold outside top-2, and save to
     build/transformer/hard_negatives_llmjp.jsonl.
"""

from __future__ import annotations

import argparse
import json
import struct
import time
from pathlib import Path
from typing import Dict, List, Set, Tuple

import numpy as np
import torch
import torch.nn.functional as F
from transformers import AutoModelForCausalLM, AutoTokenizer

from score_teacher_llmjp import (
    load_examples_jsonl,
    load_linear_weights,
    load_tsv_groups,
    score_batch,
)
from transformer_reranker_model import (
    PAD_ID,
    CharTokenizer,
    TinyTransformerEncoder,
    TinyTransformerReranker,
)


def load_eval_readings(ajimee_path: Path, tatoeba_path: Path) -> Set[str]:
    readings: Set[str] = set()
    for p in (ajimee_path, tatoeba_path):
        if not p.exists():
            continue
        with p.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                obj = json.loads(line)
                r = obj.get("reading", "")
                if r:
                    readings.add(r)
    return readings


def z_norm(vals: np.ndarray) -> np.ndarray:
    if len(vals) == 0:
        return vals
    mean = float(vals.mean())
    std = float(vals.std())
    if std < 1e-6:
        return np.zeros_like(vals, dtype=np.float64)
    return (vals - mean) / std


@torch.no_grad()
def score_groups_with_student(
    model: TinyTransformerReranker,
    groups: List[dict],
    tokenizer: CharTokenizer,
    max_len: int,
    device: torch.device,
    batch_groups: int = 64,
) -> List[List[float]]:
    model.eval()
    use_amp = device.type == "cuda"
    amp_dtype = torch.bfloat16 if (use_amp and torch.cuda.is_bf16_supported()) else torch.float16
    results: List[List[float]] = []

    for start in range(0, len(groups), batch_groups):
        batch = groups[start : start + batch_groups]
        all_ids: List[List[int]] = []
        all_bounds: List[Tuple[int, int]] = []
        sizes: List[int] = []
        max_batch_len = 1

        for g in batch:
            sizes.append(len(g["surfaces"]))
            ctx = g["context"]
            for surf in g["surfaces"]:
                ids, cs, ce = tokenizer.encode_pair(ctx, surf, max_len=max_len)
                all_ids.append(ids)
                all_bounds.append((cs, ce))
                if len(ids) > max_batch_len:
                    max_batch_len = len(ids)

        N = len(all_ids)
        input_ids = torch.full((N, max_batch_len), PAD_ID, dtype=torch.long)
        cand_mask = torch.zeros((N, max_batch_len), dtype=torch.bool)
        for i, (ids, (cs, ce)) in enumerate(zip(all_ids, all_bounds)):
            input_ids[i, : len(ids)] = torch.tensor(ids, dtype=torch.long)
            cand_mask[i, cs:ce] = True

        input_ids = input_ids.to(device, non_blocking=True)
        cand_mask = cand_mask.to(device, non_blocking=True)
        with torch.amp.autocast(device_type=device.type, dtype=amp_dtype, enabled=use_amp):
            scores = model.score_sequences(input_ids, cand_mask).float().cpu().tolist()

        offset = 0
        for sz in sizes:
            results.append(scores[offset : offset + sz])
            offset += sz

    return results


def rank_of_gold(scores: np.ndarray, gold: int) -> int:
    """Return 0-indexed rank of gold (higher score = better)."""
    order = np.argsort(-scores, kind="stable")
    pos = np.where(order == gold)[0]
    return int(pos[0]) if len(pos) > 0 else len(scores)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--scored-data", type=Path, default=Path("build/transformer/teacher_scores_llmjp_full.jsonl"))
    parser.add_argument("--tsv", type=Path, default=Path("build/rerank/v7-candidates-dictfreq.tsv"))
    parser.add_argument("--examples-jsonl", type=Path, default=Path("build/rerank/examples.jsonl"))
    parser.add_argument("--neural-examples", type=Path, default=Path("build/neural-reranker-examples.jsonl"))
    parser.add_argument("--linear-bin", type=Path, default=Path("assets/commonime-reranker.bin"))
    parser.add_argument("--student-ckpt", type=Path, default=Path("build/transformer/distilled_best.pt"))
    parser.add_argument("--vocab", type=Path, default=Path("build/transformer/vocab.txt"))
    parser.add_argument("--ajimee", type=Path, default=Path("third_party/ajimee-bench/cases.jsonl"))
    parser.add_argument("--tatoeba", type=Path, default=Path("build/benchmark/regression/tatoeba-general.jsonl"))
    parser.add_argument("--teacher-model", type=str, default="llm-jp/llm-jp-3-1.8b")
    parser.add_argument("--out", type=Path, default=Path("build/transformer/hard_negatives_llmjp.jsonl"))
    parser.add_argument("--alpha", type=float, default=0.35)
    parser.add_argument("--top-k", type=int, default=8)
    parser.add_argument("--batch-seqs", type=int, default=192)
    parser.add_argument("--max-teacher-rank", type=int, default=1, help="Keep hard negatives where teacher ranks gold <= this 0-indexed rank (1 = top-2)")
    args = parser.parse_args()

    t0 = time.time()
    eval_readings = load_eval_readings(args.ajimee, args.tatoeba)
    print(f"Loaded {len(eval_readings):,} excluded eval readings (AJIMEE + Tatoeba)", flush=True)

    # 1. Load existing scored data (keep train for mining; reserve dev keys so we never leak dev)
    seen_keys: Set[Tuple[str, str]] = set()
    scored_train: List[dict] = []
    skipped_eval = 0
    with args.scored_data.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            rec = json.loads(line)
            key = (rec["reading"], rec["context"])
            seen_keys.add(key)
            if rec.get("split") == "dev":
                continue
            if rec["reading"] in eval_readings:
                skipped_eval += 1
                continue
            if len(rec.get("surfaces", [])) >= 2:
                scored_train.append(rec)
    print(
        f"Loaded {len(scored_train):,} existing scored train groups (excluded {skipped_eval} eval-overlapping)",
        flush=True,
    )

    # 2. Load additional unscored candidate groups from training dumps
    linear_w = load_linear_weights(args.linear_bin)
    raw_extra: List[dict] = []
    if args.tsv.exists():
        raw_extra.extend(load_tsv_groups(args.tsv, linear_w, args.top_k, seen_keys))
    if args.examples_jsonl.exists():
        raw_extra.extend(load_examples_jsonl(args.examples_jsonl, args.top_k, seen_keys))
    if args.neural_examples.exists():
        raw_extra.extend(load_examples_jsonl(args.neural_examples, args.top_k, seen_keys))

    unscored_extra = [g for g in raw_extra if g["reading"] not in eval_readings and len(g["surfaces"]) >= 2]
    print(
        f"Loaded {len(unscored_extra):,} NEW unscored candidate groups (filtered {len(raw_extra)-len(unscored_extra)} eval-overlapping)",
        flush=True,
    )

    # 3. Load current distilled student and score both pools
    tokenizer = CharTokenizer.load(args.vocab)
    ckpt = torch.load(args.student_ckpt, map_location="cpu", weights_only=True)
    cfg = ckpt["config"]
    max_len = int(cfg["max_seq_len"])
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")

    encoder = TinyTransformerEncoder(
        vocab_size=cfg["vocab_size"],
        max_seq_len=max_len,
        d_model=cfg["d_model"],
        n_heads=cfg["n_heads"],
        n_layers=cfg["n_layers"],
        d_ff=cfg["d_ff"],
        dropout=0.0,
    )
    student = TinyTransformerReranker(encoder)
    student.load_state_dict(ckpt["state_dict"])
    student = student.to(device)
    student.eval()

    def mine_pool(pool: List[dict], pool_name: str) -> List[dict]:
        if not pool:
            return []
        ts = time.time()
        all_s = score_groups_with_student(student, pool, tokenizer, max_len, device, batch_groups=64)
        mined: List[dict] = []
        blend_miss_cnt = 0
        student_miss_cnt = 0
        for g, s_list in zip(pool, all_s):
            gold = int(g["gold"])
            s_arr = np.array(s_list, dtype=np.float64)
            z1 = z_norm(np.array(g["stage1_z"], dtype=np.float64))
            z2 = z_norm(s_arr)
            blend = (1.0 - args.alpha) * z1 + args.alpha * z2

            r_student = rank_of_gold(s_arr, gold)
            r_blend = rank_of_gold(blend, gold)

            is_blend_hn = 1 <= r_blend <= 4
            is_student_hn = 1 <= r_student <= 4
            if is_blend_hn or is_student_hn:
                if is_blend_hn:
                    blend_miss_cnt += 1
                if is_student_hn:
                    student_miss_cnt += 1
                rec = dict(g)
                rec["split"] = "train"
                rec["student_rank"] = r_student
                rec["blend_rank"] = r_blend
                rec["hard_source"] = pool_name
                rec["hard_kind"] = "both" if (is_blend_hn and is_student_hn) else ("blend" if is_blend_hn else "student")
                mined.append(rec)

        print(
            f"[{pool_name}] Scored {len(pool):,} groups in {time.time()-ts:.1f}s -> "
            f"{len(mined):,} rank 2-5 hard negatives (blend_miss={blend_miss_cnt:,}, student_miss={student_miss_cnt:,})",
            flush=True,
        )
        return mined

    mined_scored = mine_pool(scored_train, "existing_train")
    mined_unscored = mine_pool(unscored_extra, "new_unscored")

    # Free student VRAM before loading llm-jp-3-1.8b
    del student
    if device.type == "cuda":
        torch.cuda.empty_cache()

    # 4. Score newly mined unscored hard negatives with llm-jp/llm-jp-3-1.8b
    if mined_unscored:
        print(f"Loading teacher {args.teacher_model} to score {len(mined_unscored):,} new hard-negative groups...", flush=True)
        tok = AutoTokenizer.from_pretrained(args.teacher_model)
        bos_id = tok.bos_token_id if tok.bos_token_id is not None else (tok.eos_token_id or 0)
        pad_id = tok.pad_token_id if tok.pad_token_id is not None else (tok.eos_token_id or 0)
        teacher = AutoModelForCausalLM.from_pretrained(
            args.teacher_model, dtype=torch.bfloat16, use_kernels=False
        ).to(device)
        teacher.eval()

        flat_seqs: List[Tuple[List[int], int]] = []
        group_spans: List[Tuple[int, int]] = []
        for g in mined_unscored:
            ctx = g["context"][-28:] if g["context"] else ""
            ctx_ids = tok.encode(ctx, add_special_tokens=False) if ctx else []
            start_pos = 1 + len(ctx_ids)
            begin = len(flat_seqs)
            for surf in g["surfaces"]:
                full_ids = [bos_id] + tok.encode(ctx + surf, add_special_tokens=False)
                if len(full_ids) < 2:
                    full_ids.append(pad_id)
                flat_seqs.append((full_ids, start_pos))
            group_spans.append((begin, len(flat_seqs)))

        total_seqs = len(flat_seqs)
        order = sorted(range(total_seqs), key=lambda idx: len(flat_seqs[idx][0]))
        all_scores: List[float] = [0.0] * total_seqs

        t1 = time.time()
        print(f"Scoring {total_seqs:,} length-sorted sequences (batch={args.batch_seqs})...", flush=True)
        for start in range(0, total_seqs, args.batch_seqs):
            end = min(total_seqs, start + args.batch_seqs)
            batch_idx = order[start:end]
            batch_seqs = [flat_seqs[idx] for idx in batch_idx]
            batch_out = score_batch(teacher, pad_id, batch_seqs, device)
            for idx, val in zip(batch_idx, batch_out):
                all_scores[idx] = val
            if (start // args.batch_seqs) % 25 == 0 or end == total_seqs:
                elapsed = time.time() - t1
                rate = end / max(elapsed, 1e-6)
                eta = (total_seqs - end) / max(rate, 1e-6)
                print(
                    f"  {end:7d}/{total_seqs:,} ({100.0*end/total_seqs:5.1f}%) | {rate:.0f} seq/s | ETA {eta:.0f}s",
                    flush=True,
                )

        for g, (b, e) in zip(mined_unscored, group_spans):
            g["teacher_logp"] = all_scores[b:e]

    # 5. Filter out label-noise cases where even llm-jp-3-1.8b ranks gold worse than max_teacher_rank
    all_mined = mined_scored + mined_unscored
    kept: List[dict] = []
    dropped_noise = 0
    teacher_top1 = 0
    for rec in all_mined:
        t_arr = np.array(rec["teacher_logp"], dtype=np.float64)
        t_rank = rank_of_gold(t_arr, int(rec["gold"]))
        rec["teacher_rank"] = t_rank
        if t_rank <= args.max_teacher_rank:
            kept.append(rec)
            if t_rank == 0:
                teacher_top1 += 1
        else:
            dropped_noise += 1

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8") as f:
        for rec in kept:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")

    n_existing = sum(1 for r in kept if r["hard_source"] == "existing_train")
    n_new = sum(1 for r in kept if r["hard_source"] == "new_unscored")
    print(
        f"Saved {len(kept):,} clean rank 2-5 hard negatives to {args.out} "
        f"(existing_train={n_existing:,}, new_unscored={n_new:,}, dropped_teacher_disagree={dropped_noise:,}, "
        f"teacher_top1={100.0*teacher_top1/max(1,len(kept)):.1f}%) in {time.time()-t0:.1f}s",
        flush=True,
    )


if __name__ == "__main__":
    main()
