"""Stage 2: Train TinyTransformerReranker on multi-domain candidate groups & export CMTR v1 int8 binary.

Reads:
- build/transformer/vocab.txt
- build/transformer/mlm_encoder.pt (from Stage 1 MLM pretraining)
- build/rerank/v7-candidates-dictfreq.tsv (candidate groups with Stage-1 features & gold index)
- assets/commonime-reranker.bin (6-weight linear reranker for Stage-1 baseline score)

Trains a residual 2nd-stage Transformer reranker:
  combined_logit_i = stage1_weight * z_stage1_i + transformer_score(context, cand_i)
using ListNet / cross-entropy loss over top-K candidates per group.
"""

from __future__ import annotations

import argparse
import math
import random
import struct
import time
from dataclasses import dataclass
from pathlib import Path
from typing import List, Tuple

import numpy as np
import torch
import torch.nn.functional as F

from transformer_reranker_model import (
    PAD_ID,
    CharTokenizer,
    TinyTransformerEncoder,
    TinyTransformerReranker,
    export_reranker_binary,
)


@dataclass
class CandidateGroup:
    domain: str
    reading: str
    context: str
    gold_index: int
    surfaces: List[str]
    stage1_z: List[float]


def load_linear_weights(path: Path) -> np.ndarray:
    data = path.read_bytes()
    # Format: magic(4) + 6 int32 weights (28 bytes total)
    if len(data) == 28:
        weights = struct.unpack("<6i", data[4:28])
        return np.array(weights, dtype=np.float64)
    raise ValueError(f"Unexpected linear reranker size: {len(data)}")


def decode_hex(s: str) -> str:
    if not s:
        return ""
    return bytes.fromhex(s).decode("utf-8", errors="ignore")


def load_candidate_groups(
    tsv_path: Path,
    linear_weights: np.ndarray,
    top_k: int = 12,
    max_train: int = 0,
) -> Tuple[List[CandidateGroup], List[CandidateGroup]]:
    train_groups: List[CandidateGroup] = []
    dev_groups: List[CandidateGroup] = []

    with tsv_path.open("r", encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\r\n").split("\t")
            if len(parts) < 6:
                continue
            split = parts[0]
            if split not in ("train", "dev"):
                continue
            if split == "train" and max_train > 0 and len(train_groups) >= max_train:
                continue

            domain = parts[1]
            reading = decode_hex(parts[2])
            context = decode_hex(parts[3])
            try:
                gold_idx = int(parts[4])
            except ValueError:
                continue

            raw_cands = parts[5:]
            if gold_idx < 0 or gold_idx >= len(raw_cands) or len(raw_cands) < 2:
                continue

            surfaces: List[str] = []
            scores: List[float] = []
            for item in raw_cands:
                cparts = item.split(":")
                if len(cparts) < 2:
                    continue
                surf = decode_hex(cparts[0])
                feat_strs = cparts[1].split(",")
                if len(feat_strs) != 6:
                    continue
                feats = np.array([float(x) for x in feat_strs], dtype=np.float64)
                # Lower linear cost is better
                linear_cost = float(np.dot(feats, linear_weights))
                surfaces.append(surf)
                scores.append(linear_cost)

            if gold_idx >= len(surfaces) or len(surfaces) < 2:
                continue

            # Sort by linear_cost ascending (Stage-1 ranking)
            order = sorted(range(len(surfaces)), key=lambda i: scores[i])
            top_indices = order[:top_k]
            if gold_idx not in top_indices:
                if split == "train":
                    # Include gold in train so the model learns from hard misses too
                    top_indices = top_indices[: top_k - 1] + [gold_idx]
                else:
                    # In dev, keep true top-K only; gold unreachable -> mark -1
                    pass

            sel_surfaces = [surfaces[i] for i in top_indices]
            sel_costs = np.array([scores[i] for i in top_indices], dtype=np.float64)
            new_gold = top_indices.index(gold_idx) if gold_idx in top_indices else -1

            # Normalize Stage-1 cost to z-score where HIGHER is better
            mean_c = float(sel_costs.mean())
            std_c = float(sel_costs.std())
            if std_c < 1e-6:
                z = [0.0] * len(sel_surfaces)
            else:
                z = [float(-(c - mean_c) / std_c) for c in sel_costs]

            group = CandidateGroup(
                domain=domain,
                reading=reading,
                context=context,
                gold_index=new_gold,
                surfaces=sel_surfaces,
                stage1_z=z,
            )
            if split == "train":
                train_groups.append(group)
            else:
                dev_groups.append(group)

    return train_groups, dev_groups


def collate_groups(
    groups: List[CandidateGroup],
    tokenizer: CharTokenizer,
    max_len: int,
    device: torch.device,
) -> Tuple[torch.Tensor, torch.Tensor, List[int], torch.Tensor, torch.Tensor]:
    all_ids: List[List[int]] = []
    all_bounds: List[Tuple[int, int]] = []
    group_sizes: List[int] = []
    stage1_z: List[float] = []
    gold_indices: List[int] = []

    max_batch_len = 1
    for g in groups:
        group_sizes.append(len(g.surfaces))
        gold_indices.append(g.gold_index)
        stage1_z.extend(g.stage1_z)
        for surf in g.surfaces:
            ids, cs, ce = tokenizer.encode_pair(g.context, surf, max_len=max_len)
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

    return (
        input_ids.to(device, non_blocking=True),
        cand_mask.to(device, non_blocking=True),
        group_sizes,
        torch.tensor(stage1_z, dtype=torch.float32, device=device),
        torch.tensor(gold_indices, dtype=torch.long, device=device),
    )


@torch.no_grad()
def evaluate_dev(
    model: TinyTransformerReranker,
    dev_groups: List[CandidateGroup],
    tokenizer: CharTokenizer,
    max_len: int,
    device: torch.device,
    batch_groups: int = 32,
) -> Tuple[float, float, float]:
    model.eval()
    stage1_ok = 0
    rerank_ok = 0
    reachable = 0
    total = len(dev_groups)
    use_amp = device.type == "cuda"
    amp_dtype = torch.bfloat16 if (use_amp and torch.cuda.is_bf16_supported()) else torch.float16

    for start in range(0, total, batch_groups):
        batch = dev_groups[start : start + batch_groups]
        input_ids, cand_mask, sizes, s1_z, golds = collate_groups(
            batch, tokenizer, max_len, device
        )
        with torch.amp.autocast(device_type=device.type, dtype=amp_dtype, enabled=use_amp):
            nn_scores = model.score_sequences(input_ids, cand_mask)
        combined = model.stage1_weight * s1_z + nn_scores.float()

        offset = 0
        for g_idx, sz in enumerate(sizes):
            gold = int(golds[g_idx].item())
            if gold >= 0:
                reachable += 1
                if gold == 0:
                    stage1_ok += 1
                pred = int(torch.argmax(combined[offset : offset + sz]).item())
                if pred == gold:
                    rerank_ok += 1
            offset += sz

    s1_acc = 100.0 * stage1_ok / max(1, total)
    rr_acc = 100.0 * rerank_ok / max(1, total)
    reach_pct = 100.0 * reachable / max(1, total)
    return s1_acc, rr_acc, reach_pct


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tsv", type=Path, default=Path("build/rerank/v7-candidates-dictfreq.tsv"))
    parser.add_argument("--linear-bin", type=Path, default=Path("assets/commonime-reranker.bin"))
    parser.add_argument("--vocab", type=Path, default=Path("build/transformer/vocab.txt"))
    parser.add_argument("--mlm-ckpt", type=Path, default=Path("build/transformer/mlm_encoder.pt"))
    parser.add_argument("--out-dir", type=Path, default=Path("build/transformer"))
    parser.add_argument("--top-k", type=int, default=12)
    parser.add_argument("--max-train", type=int, default=0)
    parser.add_argument("--epochs", type=int, default=5)
    parser.add_argument("--batch-groups", type=int, default=32)
    parser.add_argument("--lr", type=float, default=3e-4)
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()

    tokenizer = CharTokenizer.load(args.vocab)
    ckpt = torch.load(args.mlm_ckpt, map_location="cpu", weights_only=True)
    cfg = ckpt["config"]
    max_len = int(cfg["max_seq_len"])

    print("Loading candidate groups...", flush=True)
    t0 = time.time()
    linear_w = load_linear_weights(args.linear_bin)
    train_groups, dev_groups = load_candidate_groups(
        args.tsv, linear_w, top_k=args.top_k, max_train=args.max_train
    )
    if not dev_groups and len(train_groups) > 1000:
        split_rng = random.Random(args.seed)
        split_rng.shuffle(train_groups)
        dev_count = max(1000, len(train_groups) // 10)
        dev_groups = train_groups[:dev_count]
        train_groups = train_groups[dev_count:]
    print(
        f"Loaded {len(train_groups):,} train groups and {len(dev_groups):,} dev groups in {time.time()-t0:.1f}s",
        flush=True,
    )

    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    torch.manual_seed(args.seed)
    rng = random.Random(args.seed)

    encoder = TinyTransformerEncoder(
        vocab_size=cfg["vocab_size"],
        max_seq_len=max_len,
        d_model=cfg["d_model"],
        n_heads=cfg["n_heads"],
        n_layers=cfg["n_layers"],
        d_ff=cfg["d_ff"],
        dropout=0.1,
    )
    encoder.load_state_dict(ckpt["encoder_state_dict"])
    model = TinyTransformerReranker(encoder).to(device)

    s1_acc, init_rr, reach = evaluate_dev(model, dev_groups, tokenizer, max_len, device)
    print(
        f"Before training | Dev Stage-1 Acc@1={s1_acc:.2f}% | Init Rerank={init_rr:.2f}% | Top-{args.top_k} Reach={reach:.2f}%",
        flush=True,
    )

    optimizer = torch.optim.AdamW(
        [
            {"params": model.encoder.parameters(), "lr": args.lr},
            {"params": model.score_head.parameters(), "lr": args.lr * 3.0},
            {"params": [model.stage1_weight], "lr": args.lr * 3.0, "weight_decay": 0.0},
        ],
        weight_decay=0.01,
    )
    steps_per_epoch = math.ceil(len(train_groups) / args.batch_groups)
    total_steps = steps_per_epoch * args.epochs
    warmup_steps = min(300, total_steps // 10)

    def lr_lambda(step: int) -> float:
        if step < warmup_steps:
            return float(step + 1) / float(max(1, warmup_steps))
        progress = float(step - warmup_steps) / float(max(1, total_steps - warmup_steps))
        return max(0.05, 0.5 * (1.0 + math.cos(math.pi * progress)))

    scheduler = torch.optim.lr_scheduler.LambdaLR(optimizer, lr_lambda)
    use_amp = device.type == "cuda"
    amp_dtype = torch.bfloat16 if (use_amp and torch.cuda.is_bf16_supported()) else torch.float16

    best_dev = -1.0
    best_pt = args.out_dir / "reranker_best.pt"
    best_bin = args.out_dir / "commonime-transformer-reranker.bin"

    for epoch in range(1, args.epochs + 1):
        model.train()
        rng.shuffle(train_groups)
        t_ep = time.time()
        loss_sum = 0.0
        n_batches = 0

        for start in range(0, len(train_groups), args.batch_groups):
            batch = train_groups[start : start + args.batch_groups]
            input_ids, cand_mask, sizes, s1_z, golds = collate_groups(
                batch, tokenizer, max_len, device
            )
            optimizer.zero_grad(set_to_none=True)
            with torch.amp.autocast(device_type=device.type, dtype=amp_dtype, enabled=use_amp):
                nn_scores = model.score_sequences(input_ids, cand_mask)
                combined = model.stage1_weight * s1_z + nn_scores
                losses = []
                offset = 0
                for g_idx, sz in enumerate(sizes):
                    logits = combined[offset : offset + sz].unsqueeze(0)
                    target = golds[g_idx].unsqueeze(0)
                    losses.append(F.cross_entropy(logits, target))
                    offset += sz
                loss = torch.stack(losses).mean()
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            optimizer.step()
            scheduler.step()

            loss_sum += float(loss.item())
            n_batches += 1

        s1_acc, rr_acc, _ = evaluate_dev(model, dev_groups, tokenizer, max_len, device)
        w1 = float(model.stage1_weight.detach().cpu().item())
        print(
            f"Epoch {epoch}/{args.epochs} | train_loss={loss_sum/max(1,n_batches):.4f} | "
            f"dev Stage-1={s1_acc:.2f}% -> Rerank={rr_acc:.2f}% ({rr_acc-s1_acc:+.2f}pt) | "
            f"w_stage1={w1:.3f} | {time.time()-t_ep:.1f}s",
            flush=True,
        )
        if rr_acc > best_dev:
            best_dev = rr_acc
            torch.save(
                {"config": cfg, "state_dict": model.state_dict(), "dev_acc": best_dev},
                best_pt,
            )
            size_bytes = export_reranker_binary(model, tokenizer, best_bin)
            print(
                f"  -> New best! Exported int8 binary to {best_bin} ({size_bytes:,} bytes)",
                flush=True,
            )

    print(f"Done. Best Dev Acc@1 = {best_dev:.2f}% (Stage-1 = {s1_acc:.2f}%)", flush=True)


if __name__ == "__main__":
    main()
