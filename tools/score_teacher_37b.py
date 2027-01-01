"""Score candidate groups with llm-jp/llm-jp-3-3.7b (Apache 2.0) in bfloat16 on RTX 3060.

Features:
- Uses up to 48-char preceding context (matching max_seq_len=96 student).
- Length-sorted dynamic batching with automatic resume from partial output JSONL.
- Windows-safe: loads with use_kernels=False (no triton dependency).
"""

from __future__ import annotations

import argparse
import json
import time
from pathlib import Path
from typing import List, Set, Tuple

import numpy as np
import torch
import torch.nn.functional as F
from transformers import AutoModelForCausalLM, AutoTokenizer


@torch.no_grad()
def score_batch(
    model: AutoModelForCausalLM,
    pad_id: int,
    seqs: List[Tuple[List[int], int]],
    device: torch.device,
) -> List[float]:
    max_len = max(len(ids) for ids, _ in seqs)
    B = len(seqs)
    input_ids = torch.full((B, max_len), pad_id, dtype=torch.long)
    attn_mask = torch.zeros((B, max_len), dtype=torch.long)
    for i, (ids, _) in enumerate(seqs):
        L = len(ids)
        input_ids[i, :L] = torch.tensor(ids, dtype=torch.long)
        attn_mask[i, :L] = 1

    input_ids = input_ids.to(device, non_blocking=True)
    attn_mask = attn_mask.to(device, non_blocking=True)

    logits = model(input_ids=input_ids, attention_mask=attn_mask, use_cache=False).logits
    shift_logits = logits[:, :-1, :]
    shift_labels = input_ids[:, 1:]
    B_s, Lm1, V = shift_logits.shape
    token_lp = -F.cross_entropy(
        shift_logits.reshape(-1, V),
        shift_labels.reshape(-1),
        reduction="none",
    ).view(B_s, Lm1).float()

    out: List[float] = []
    for i, (ids, start) in enumerate(seqs):
        L = len(ids)
        s = max(1, min(start, L - 1))
        out.append(float(token_lp[i, s - 1 : L - 1].sum().item()))
    return out


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", type=str, default="llm-jp/llm-jp-3-3.7b")
    parser.add_argument("--in-jsonl", type=Path, default=Path("build/transformer/candidates_150k.jsonl"))
    parser.add_argument("--out", type=Path, default=Path("build/transformer/teacher_scores_llmjp37b_150k.jsonl"))
    parser.add_argument("--batch-seqs", type=int, default=48)
    parser.add_argument("--chunk-groups", type=int, default=15000)
    parser.add_argument("--max-ctx", type=int, default=48)
    args = parser.parse_args()

    t0 = time.time()
    done_keys: Set[Tuple[str, str]] = set()
    if args.out.exists():
        with args.out.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                done_keys.add((rec["reading"], rec["context"]))
        print(f"Resuming: {len(done_keys):,} groups already scored in {args.out}", flush=True)

    todo: List[dict] = []
    with args.in_jsonl.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            g = json.loads(line)
            if (g["reading"], g["context"]) in done_keys:
                continue
            if len(g.get("surfaces", [])) >= 2:
                todo.append(g)
    print(f"Pending groups to score with {args.model}: {len(todo):,}", flush=True)
    if not todo:
        print("All groups already scored!", flush=True)
        return

    print(f"Loading teacher {args.model} (bfloat16, use_kernels=False)...", flush=True)
    tok = AutoTokenizer.from_pretrained(args.model)
    bos_id = tok.bos_token_id if tok.bos_token_id is not None else (tok.eos_token_id or 0)
    pad_id = tok.pad_token_id if tok.pad_token_id is not None else (tok.eos_token_id or 0)
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    model = AutoModelForCausalLM.from_pretrained(
        args.model, dtype=torch.bfloat16, use_kernels=False
    ).to(device)
    model.eval()
    print(f"Loaded {args.model} on {device} in {time.time()-t0:.1f}s", flush=True)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    total_scored = 0
    teacher_ok = 0
    t_start = time.time()

    for c_start in range(0, len(todo), args.chunk_groups):
        chunk = todo[c_start : c_start + args.chunk_groups]
        flat_seqs: List[Tuple[List[int], int]] = []
        group_spans: List[Tuple[int, int]] = []

        for g in chunk:
            ctx = g["context"][-args.max_ctx :] if g["context"] else ""
            ctx_ids = tok.encode(ctx, add_special_tokens=False) if ctx else []
            start_pos = 1 + len(ctx_ids)
            begin = len(flat_seqs)
            for surf in g["surfaces"]:
                full_ids = [bos_id] + tok.encode(ctx + surf, add_special_tokens=False)
                if len(full_ids) < 2:
                    full_ids.append(pad_id)
                flat_seqs.append((full_ids, start_pos))
            group_spans.append((begin, len(flat_seqs)))

        n_seqs = len(flat_seqs)
        order = sorted(range(n_seqs), key=lambda idx: len(flat_seqs[idx][0]))
        all_scores: List[float] = [0.0] * n_seqs

        t_chunk = time.time()
        for start in range(0, n_seqs, args.batch_seqs):
            end = min(n_seqs, start + args.batch_seqs)
            b_idx = order[start:end]
            b_seqs = [flat_seqs[idx] for idx in b_idx]
            b_out = score_batch(model, pad_id, b_seqs, device)
            for idx, val in zip(b_idx, b_out):
                all_scores[idx] = val
            if (start // args.batch_seqs) % 100 == 0 or end == n_seqs:
                el = time.time() - t_chunk
                rate = end / max(el, 1e-6)
                print(
                    f"  chunk {c_start//args.chunk_groups + 1} | {end:7d}/{n_seqs:,} seqs ({100.0*end/n_seqs:5.1f}%) | {rate:.0f} seq/s",
                    flush=True,
                )

        with args.out.open("a", encoding="utf-8") as out_f:
            for g, (b, e) in zip(chunk, group_spans):
                lp = all_scores[b:e]
                g_out = dict(g)
                g_out["teacher_logp"] = lp
                out_f.write(json.dumps(g_out, ensure_ascii=False) + "\n")
                total_scored += 1
                if int(np.argmax(lp)) == int(g["gold"]):
                    teacher_ok += 1

        elapsed = time.time() - t_start
        g_rate = total_scored / max(elapsed, 1e-6)
        eta = (len(todo) - total_scored) / max(g_rate, 1e-6)
        print(
            f"[Progress] {total_scored:,}/{len(todo):,} groups ({100.0*total_scored/len(todo):.1f}%) | "
            f"Teacher Top-1={100.0*teacher_ok/max(1,total_scored):.2f}% | ETA {eta/60:.1f} min",
            flush=True,
        )

    print(
        f"Done scoring {total_scored:,} groups in {(time.time()-t_start)/60:.1f} min | "
        f"Teacher Top-1={100.0*teacher_ok/max(1,total_scored):.2f}%",
        flush=True,
    )


if __name__ == "__main__":
    main()
