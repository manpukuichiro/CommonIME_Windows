"""Score CommonIME reranker candidate groups with llm-jp/llm-jp-3-1.8b (Apache 2.0).

Supports:
- Reusing previously scored groups from an existing JSONL cache (--reuse)
- Loading both v7-candidates-dictfreq.tsv AND build/rerank/examples.jsonl
- Length-sorted dynamic batching (~2.5x faster on RTX 3060 in bfloat16)
"""

from __future__ import annotations

import argparse
import json
import random
import struct
import time
from pathlib import Path
from typing import Dict, List, Set, Tuple

import numpy as np
import torch
import torch.nn.functional as F
from transformers import AutoModelForCausalLM, AutoTokenizer


def load_linear_weights(path: Path) -> np.ndarray:
    data = path.read_bytes()
    if len(data) == 28:
        return np.array(struct.unpack("<6i", data[4:28]), dtype=np.float64)
    raise ValueError(f"Unexpected linear reranker size: {len(data)}")


def decode_hex(s: str) -> str:
    return bytes.fromhex(s).decode("utf-8", errors="ignore") if s else ""


def load_tsv_groups(
    tsv_path: Path, linear_weights: np.ndarray, top_k: int, seen_keys: Set[Tuple[str, str]]
) -> List[dict]:
    groups: List[dict] = []
    with tsv_path.open("r", encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\r\n").split("\t")
            if len(parts) < 6:
                continue
            domain = parts[1]
            reading = decode_hex(parts[2])
            context = decode_hex(parts[3])
            key = (reading, context)
            if key in seen_keys:
                continue
            try:
                gold_idx = int(parts[4])
            except ValueError:
                continue
            raw_cands = parts[5:]
            if gold_idx < 0 or gold_idx >= len(raw_cands) or len(raw_cands) < 2:
                continue

            surfaces: List[str] = []
            costs: List[float] = []
            for item in raw_cands:
                cparts = item.split(":")
                if len(cparts) < 2:
                    continue
                surf = decode_hex(cparts[0])
                feat_strs = cparts[1].split(",")
                if len(feat_strs) != 6:
                    continue
                feats = np.array([float(x) for x in feat_strs], dtype=np.float64)
                surfaces.append(surf)
                costs.append(float(np.dot(feats, linear_weights)))

            if gold_idx >= len(surfaces) or len(surfaces) < 2:
                continue

            order = sorted(range(len(surfaces)), key=lambda i: costs[i])
            top_indices = order[:top_k]
            if gold_idx not in top_indices:
                top_indices = top_indices[: top_k - 1] + [gold_idx]

            sel_surfaces = [surfaces[i] for i in top_indices]
            sel_costs = np.array([costs[i] for i in top_indices], dtype=np.float64)
            new_gold = top_indices.index(gold_idx)

            mean_c = float(sel_costs.mean())
            std_c = float(sel_costs.std())
            z = [0.0] * len(sel_surfaces) if std_c < 1e-6 else [
                float(-(c - mean_c) / std_c) for c in sel_costs
            ]

            seen_keys.add(key)
            groups.append(
                {
                    "domain": domain,
                    "reading": reading,
                    "context": context,
                    "gold": new_gold,
                    "surfaces": sel_surfaces,
                    "stage1_z": z,
                }
            )
    return groups


def load_examples_jsonl(
    jsonl_path: Path, top_k: int, seen_keys: Set[Tuple[str, str]]
) -> List[dict]:
    if not jsonl_path.exists():
        return []
    groups: List[dict] = []
    with jsonl_path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            obj = json.loads(line)
            reading = obj.get("reading") or ""
            context = obj.get("context") or ""
            expected = obj.get("expected") or ""
            cands = obj.get("candidates") or []
            if not reading or not expected or len(cands) < 2:
                continue
            key = (reading, context)
            if key in seen_keys:
                continue

            surfaces = [c["surface"] for c in cands]
            costs = [float(c.get("base_score", 0.0)) for c in cands]
            if expected not in surfaces:
                continue
            gold_idx = surfaces.index(expected)

            order = sorted(range(len(surfaces)), key=lambda i: costs[i])
            top_indices = order[:top_k]
            if gold_idx not in top_indices:
                top_indices = top_indices[: top_k - 1] + [gold_idx]

            sel_surfaces = [surfaces[i] for i in top_indices]
            sel_costs = np.array([costs[i] for i in top_indices], dtype=np.float64)
            new_gold = top_indices.index(gold_idx)

            mean_c = float(sel_costs.mean())
            std_c = float(sel_costs.std())
            z = [0.0] * len(sel_surfaces) if std_c < 1e-6 else [
                float(-(c - mean_c) / std_c) for c in sel_costs
            ]

            seen_keys.add(key)
            groups.append(
                {
                    "domain": "examples",
                    "reading": reading,
                    "context": context,
                    "gold": new_gold,
                    "surfaces": sel_surfaces,
                    "stage1_z": z,
                }
            )
    return groups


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

    logits = model(input_ids=input_ids, attention_mask=attn_mask).logits
    shift_logits = logits[:, :-1, :].float()
    shift_labels = input_ids[:, 1:]
    log_probs = F.log_softmax(shift_logits, dim=-1)
    token_lp = log_probs.gather(2, shift_labels.unsqueeze(-1)).squeeze(-1)

    out: List[float] = []
    for i, (ids, start) in enumerate(seqs):
        L = len(ids)
        s = max(1, min(start, L - 1))
        out.append(float(token_lp[i, s - 1 : L - 1].sum().item()))
    return out


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", type=str, default="llm-jp/llm-jp-3-1.8b")
    parser.add_argument("--tsv", type=Path, default=Path("build/rerank/v7-candidates-dictfreq.tsv"))
    parser.add_argument("--examples-jsonl", type=Path, default=Path("build/rerank/examples.jsonl"))
    parser.add_argument("--linear-bin", type=Path, default=Path("assets/commonime-reranker.bin"))
    parser.add_argument("--reuse", type=Path, default=Path("build/transformer/teacher_scores_llmjp.jsonl"))
    parser.add_argument("--out", type=Path, default=Path("build/transformer/teacher_scores_llmjp_full.jsonl"))
    parser.add_argument("--top-k", type=int, default=8)
    parser.add_argument("--max-new-groups", type=int, default=45000)
    parser.add_argument("--batch-seqs", type=int, default=192)
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()

    t0 = time.time()
    seen_keys: Set[Tuple[str, str]] = set()
    reused_records: List[dict] = []
    if args.reuse.exists():
        with args.reuse.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                key = (rec["reading"], rec["context"])
                if key not in seen_keys:
                    seen_keys.add(key)
                    reused_records.append(rec)
        print(f"Reused {len(reused_records):,} already-scored groups from {args.reuse}", flush=True)

    linear_w = load_linear_weights(args.linear_bin)
    new_groups = load_tsv_groups(args.tsv, linear_w, args.top_k, seen_keys)
    new_groups.extend(load_examples_jsonl(args.examples_jsonl, args.top_k, seen_keys))
    rng = random.Random(args.seed)
    rng.shuffle(new_groups)
    if args.max_new_groups > 0 and len(new_groups) > args.max_new_groups:
        new_groups = new_groups[: args.max_new_groups]
    print(f"Loaded {len(new_groups):,} NEW groups to score in {time.time()-t0:.1f}s", flush=True)

    new_records: List[dict] = []
    if new_groups:
        print(f"Loading teacher {args.model}...", flush=True)
        tok = AutoTokenizer.from_pretrained(args.model)
        bos_id = tok.bos_token_id if tok.bos_token_id is not None else (tok.eos_token_id or 0)
        pad_id = tok.pad_token_id if tok.pad_token_id is not None else (tok.eos_token_id or 0)
        device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
        model = AutoModelForCausalLM.from_pretrained(
            args.model, dtype=torch.bfloat16, use_kernels=False
        ).to(device)
        model.eval()

        flat_seqs: List[Tuple[List[int], int]] = []
        group_spans: List[Tuple[int, int]] = []
        for g in new_groups:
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

        # Sort by sequence length for ~2.5x less padding waste!
        total_seqs = len(flat_seqs)
        order = sorted(range(total_seqs), key=lambda idx: len(flat_seqs[idx][0]))
        all_scores: List[float] = [0.0] * total_seqs

        print(f"Scoring {total_seqs:,} length-sorted sequences (batch={args.batch_seqs})...", flush=True)
        t1 = time.time()
        for start in range(0, total_seqs, args.batch_seqs):
            end = min(total_seqs, start + args.batch_seqs)
            batch_idx = order[start:end]
            batch_seqs = [flat_seqs[idx] for idx in batch_idx]
            batch_out = score_batch(model, pad_id, batch_seqs, device)
            for idx, val in zip(batch_idx, batch_out):
                all_scores[idx] = val
            if (start // args.batch_seqs) % 40 == 0 or end == total_seqs:
                elapsed = time.time() - t1
                rate = end / max(elapsed, 1e-6)
                eta = (total_seqs - end) / max(rate, 1e-6)
                print(
                    f"  {end:7d}/{total_seqs:,} ({100.0*end/total_seqs:5.1f}%) | {rate:.0f} seq/s | ETA {eta:.0f}s",
                    flush=True,
                )

        for g, (b, e) in zip(new_groups, group_spans):
            new_records.append(
                {
                    "split": "train",
                    "domain": g["domain"],
                    "reading": g["reading"],
                    "context": g["context"],
                    "gold": g["gold"],
                    "surfaces": g["surfaces"],
                    "stage1_z": g["stage1_z"],
                    "teacher_logp": all_scores[b:e],
                }
            )

    all_records = reused_records + new_records
    # Keep dev split consistent (~3,000 groups)
    rng.shuffle(all_records)
    dev_count = min(3000, max(1500, len(all_records) // 20))
    teacher_ok = 0
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8") as out_f:
        for i, rec in enumerate(all_records):
            rec["split"] = "dev" if i < dev_count else "train"
            if int(np.argmax(rec["teacher_logp"])) == rec["gold"]:
                teacher_ok += 1
            out_f.write(json.dumps(rec, ensure_ascii=False) + "\n")

    print(
        f"Saved {len(all_records):,} total groups ({len(all_records)-dev_count:,} train / {dev_count:,} dev) "
        f"to {args.out} | Teacher Top-1 Acc@1 = {100.0*teacher_ok/len(all_records):.2f}%",
        flush=True,
    )


if __name__ == "__main__":
    main()
