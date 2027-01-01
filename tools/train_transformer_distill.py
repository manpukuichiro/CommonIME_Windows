"""Stage 2 (Distillation): Distill llm-jp-3-1.8b teacher log-probs into pure-C++20 TinyTransformerReranker.

Trains the student purely on standalone semantic scoring (no Stage-1 crutch during training):
  loss = (1 - gold_w) * KL(softmax(teacher_logp / T) || softmax(student_logits / T)) * T^2
       + gold_w       * CrossEntropy(student_logits, gold_idx)

Exports compact CMTR v1 int8 binary (~0.96 MB for 3L d=128) for pure C++20 inference.
"""

from __future__ import annotations

import argparse
import json
import math
import random
import time
from pathlib import Path
from typing import List, Tuple

import torch
import torch.nn.functional as F

from transformer_reranker_model import (
    PAD_ID,
    CharTokenizer,
    TinyTransformerEncoder,
    TinyTransformerReranker,
    export_reranker_binary,
)


def load_distill_data(
    path: Path, exclude_readings: set[str] | None = None
) -> Tuple[List[dict], List[dict]]:
    train_groups: List[dict] = []
    dev_groups: List[dict] = []
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            obj = json.loads(line)
            if len(obj["surfaces"]) < 2:
                continue
            obj.setdefault("loss_weight", 1.0)
            if obj["split"] == "dev":
                dev_groups.append(obj)
            else:
                if exclude_readings and obj.get("reading") in exclude_readings:
                    continue
                train_groups.append(obj)
    return train_groups, dev_groups


def load_hard_negatives(
    path: Path, loss_weight: float, exclude_readings: set[str] | None = None
) -> List[dict]:
    groups: List[dict] = []
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            obj = json.loads(line)
            if len(obj.get("surfaces", [])) < 2 or "teacher_logp" not in obj:
                continue
            if exclude_readings and obj.get("reading") in exclude_readings:
                continue
            obj["loss_weight"] = float(loss_weight)
            groups.append(obj)
    return groups


def load_eval_readings(paths: List[Path]) -> set[str]:
    readings: set[str] = set()
    for p in paths:
        if not p.exists():
            continue
        with p.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                r = json.loads(line).get("reading", "")
                if r:
                    readings.add(r)
    return readings


def collate(
    groups: List[dict],
    tokenizer: CharTokenizer,
    max_len: int,
    device: torch.device,
) -> Tuple[torch.Tensor, torch.Tensor, List[int], torch.Tensor, torch.Tensor, torch.Tensor]:
    all_ids: List[List[int]] = []
    all_bounds: List[Tuple[int, int]] = []
    sizes: List[int] = []
    teacher_lp: List[float] = []
    stage1_z: List[float] = []
    golds: List[int] = []

    max_batch_len = 1
    for g in groups:
        sz = len(g["surfaces"])
        sizes.append(sz)
        golds.append(int(g["gold"]))
        teacher_lp.extend(g["teacher_logp"])
        s1 = g.get("stage1_z")
        if s1 is not None and len(s1) == sz:
            stage1_z.extend(s1)
        else:
            stage1_z.extend([0.0] * sz)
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

    return (
        input_ids.to(device, non_blocking=True),
        cand_mask.to(device, non_blocking=True),
        sizes,
        torch.tensor(teacher_lp, dtype=torch.float32, device=device),
        torch.tensor(stage1_z, dtype=torch.float32, device=device),
        torch.tensor(golds, dtype=torch.long, device=device),
    )


def z_norm_tensor(x: torch.Tensor) -> torch.Tensor:
    mean = x.mean()
    std = torch.sqrt(((x - mean) ** 2).mean() + 1e-6)
    return (x - mean) / std


@torch.no_grad()
def evaluate(
    model: TinyTransformerReranker,
    dev_groups: List[dict],
    tokenizer: CharTokenizer,
    max_len: int,
    device: torch.device,
    batch_groups: int = 32,
    fusion_alpha: float = 0.40,
    fusion_top_k: int = 4,
) -> Tuple[float, float, float, float]:
    model.eval()
    student_ok = 0
    teacher_ok = 0
    agree_teacher = 0
    fusion_ok = 0
    total = len(dev_groups)
    use_amp = device.type == "cuda"
    amp_dtype = torch.bfloat16 if (use_amp and torch.cuda.is_bf16_supported()) else torch.float16

    for start in range(0, total, batch_groups):
        batch = dev_groups[start : start + batch_groups]
        input_ids, cand_mask, sizes, t_lp, s1_z, golds = collate(batch, tokenizer, max_len, device)
        with torch.amp.autocast(device_type=device.type, dtype=amp_dtype, enabled=use_amp):
            s_scores = model.score_sequences(input_ids, cand_mask).float()

        offset = 0
        for g_idx, sz in enumerate(sizes):
            gold = int(golds[g_idx].item())
            s_g = s_scores[offset : offset + sz]
            t_g = t_lp[offset : offset + sz]
            s1_g = s1_z[offset : offset + sz]
            s_pred = int(torch.argmax(s_g).item())
            t_pred = int(torch.argmax(t_g).item())
            if s_pred == gold:
                student_ok += 1
            if t_pred == gold:
                teacher_ok += 1
            if s_pred == t_pred:
                agree_teacher += 1

            k = min(sz, fusion_top_k)
            if k >= 2:
                z1_k = z_norm_tensor(s1_g[:k])
                z2_k = z_norm_tensor(s_g[:k])
                f_pred = int(torch.argmax(z1_k + fusion_alpha * z2_k).item())
                if f_pred == gold:
                    fusion_ok += 1
            offset += sz

    return (
        100.0 * student_ok / max(1, total),
        100.0 * teacher_ok / max(1, total),
        100.0 * agree_teacher / max(1, total),
        100.0 * fusion_ok / max(1, total),
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--data", type=Path, default=Path("build/transformer/teacher_scores_llmjp.jsonl"))
    parser.add_argument("--hard-data", type=Path, default=None, help="Optional mined rank 2-5 hard negatives JSONL")
    parser.add_argument("--hard-repeat", type=int, default=2, help="How many times to add hard negatives to train")
    parser.add_argument("--hard-loss-weight", type=float, default=1.5, help="Per-group loss weight for hard negatives")
    parser.add_argument("--exclude-ajimee", type=Path, default=Path("third_party/ajimee-bench/cases.jsonl"))
    parser.add_argument("--exclude-tatoeba", type=Path, default=Path("build/benchmark/regression/tatoeba-general.jsonl"))
    parser.add_argument("--vocab", type=Path, default=Path("build/transformer/vocab.txt"))
    parser.add_argument("--mlm-ckpt", type=Path, default=Path("build/transformer/mlm_encoder.pt"))
    parser.add_argument("--init-ckpt", type=Path, default=None, help="Optional full reranker checkpoint to warm-start from")
    parser.add_argument("--out-dir", type=Path, default=Path("build/transformer"))
    parser.add_argument("--out-pt", type=Path, default=None)
    parser.add_argument("--out-bin", type=Path, default=None)
    parser.add_argument("--blend-alpha", type=float, default=0.40)
    parser.add_argument("--fusion-weight", type=float, default=0.0, help="Weight for Stage-1 Top-4 residual fusion loss (e.g. 0.65)")
    parser.add_argument("--fusion-top-k", type=int, default=4)
    parser.add_argument("--fusion-scale", type=float, default=2.5, help="Logit temperature scale on z1 + alpha*z2")
    parser.add_argument("--fusion-jitter", type=float, default=0.15, help="Gaussian noise std on z1 for Stage-1 robustness")
    parser.add_argument("--epochs", type=int, default=8)
    parser.add_argument("--batch-groups", type=int, default=32)
    parser.add_argument("--lr", type=float, default=3e-4)
    parser.add_argument("--temperature", type=float, default=2.0)
    parser.add_argument("--gold-weight", type=float, default=0.35)
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()

    tokenizer = CharTokenizer.load(args.vocab)
    if args.init_ckpt is not None:
        init_ckpt = torch.load(args.init_ckpt, map_location="cpu", weights_only=True)
        cfg = init_ckpt["config"]
    else:
        ckpt = torch.load(args.mlm_ckpt, map_location="cpu", weights_only=True)
        cfg = ckpt["config"]
    max_len = int(cfg["max_seq_len"])

    exclude_readings = load_eval_readings([args.exclude_ajimee, args.exclude_tatoeba])
    train_groups, dev_groups = load_distill_data(args.data, exclude_readings=exclude_readings)
    if args.hard_data is not None and args.hard_data.exists():
        hard_groups = load_hard_negatives(
            args.hard_data, loss_weight=args.hard_loss_weight, exclude_readings=exclude_readings
        )
        for _ in range(max(1, args.hard_repeat)):
            train_groups.extend(hard_groups)
        print(
            f"Added {len(hard_groups):,} hard negatives x{args.hard_repeat} "
            f"(loss_weight={args.hard_loss_weight:.2f})",
            flush=True,
        )
    print(
        f"Loaded {len(train_groups):,} train and {len(dev_groups):,} dev distilled groups "
        f"(excluded {len(exclude_readings):,} eval readings)",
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
    if args.init_ckpt is not None:
        model = TinyTransformerReranker(encoder)
        model.load_state_dict(init_ckpt["state_dict"])
        model = model.to(device)
        print(f"Warm-started full reranker from {args.init_ckpt}", flush=True)
    else:
        encoder.load_state_dict(ckpt["encoder_state_dict"])
        model = TinyTransformerReranker(encoder).to(device)
    with torch.no_grad():
        model.stage1_weight.fill_(1.0)

    s_acc, t_acc, agree, f_acc = evaluate(
        model, dev_groups, tokenizer, max_len, device,
        fusion_alpha=args.blend_alpha, fusion_top_k=args.fusion_top_k,
    )
    print(
        f"Before distill | Dev Student={s_acc:.2f}% | Fusion@Top{args.fusion_top_k}={f_acc:.2f}% | "
        f"Teacher(llm-jp-3-1.8b)={t_acc:.2f}% | Agree={agree:.2f}%",
        flush=True,
    )

    optimizer = torch.optim.AdamW(
        [
            {"params": model.encoder.parameters(), "lr": args.lr},
            {"params": model.score_head.parameters(), "lr": args.lr * 3.0},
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
    best_pt = args.out_pt if args.out_pt is not None else (args.out_dir / "distilled_best.pt")
    best_bin = args.out_bin if args.out_bin is not None else (args.out_dir / "commonime-transformer-distilled.bin")
    T = args.temperature
    gw = args.gold_weight

    for epoch in range(1, args.epochs + 1):
        model.train()
        rng.shuffle(train_groups)
        t_ep = time.time()
        loss_sum = 0.0
        n_batches = 0

        for start in range(0, len(train_groups), args.batch_groups):
            batch = train_groups[start : start + args.batch_groups]
            input_ids, cand_mask, sizes, t_lp, s1_z, golds = collate(batch, tokenizer, max_len, device)
            optimizer.zero_grad(set_to_none=True)
            with torch.amp.autocast(device_type=device.type, dtype=amp_dtype, enabled=use_amp):
                s_scores = model.score_sequences(input_ids, cand_mask)
                losses = []
                offset = 0
                fw = args.fusion_weight
                for g_idx, sz in enumerate(sizes):
                    s_g = s_scores[offset : offset + sz].float()
                    t_g = t_lp[offset : offset + sz].float()
                    s1_g = s1_z[offset : offset + sz].float()
                    gold_i = int(golds[g_idx].item())

                    # Standalone anchor distillation loss
                    t_probs = F.softmax(t_g / T, dim=0)
                    s_logp = F.log_softmax(s_g / T, dim=0)
                    kl_loss = F.kl_div(s_logp, t_probs, reduction="sum") * (T * T)
                    ce_loss = F.cross_entropy(s_g.unsqueeze(0), golds[g_idx].unsqueeze(0))
                    standalone_loss = (1.0 - gw) * kl_loss + gw * ce_loss

                    # Stage-1 residual fusion loss matching runtime Top-K z1 + alpha * z2
                    if fw > 0.0 and sz >= 2 and gold_i < args.fusion_top_k:
                        k = min(sz, args.fusion_top_k)
                        z1_k = z_norm_tensor(s1_g[:k])
                        if args.fusion_jitter > 0.0:
                            z1_k = z1_k + torch.randn_like(z1_k) * args.fusion_jitter
                        z2_k = z_norm_tensor(s_g[:k])
                        blend_logits = (z1_k + args.blend_alpha * z2_k) * args.fusion_scale
                        t_probs_k = F.softmax(t_g[:k] / T, dim=0)
                        b_logp_k = F.log_softmax(blend_logits / T, dim=0)
                        f_kl = F.kl_div(b_logp_k, t_probs_k, reduction="sum") * (T * T)
                        f_ce = F.cross_entropy(blend_logits.unsqueeze(0), golds[g_idx].unsqueeze(0))
                        fusion_loss = (1.0 - gw) * f_kl + gw * f_ce
                        group_loss = (1.0 - fw) * standalone_loss + fw * fusion_loss
                    else:
                        group_loss = standalone_loss

                    w_g = float(batch[g_idx].get("loss_weight", 1.0))
                    losses.append(w_g * group_loss)
                    offset += sz
                loss = torch.stack(losses).mean()
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            optimizer.step()
            scheduler.step()
            loss_sum += float(loss.item())
            n_batches += 1

        s_acc, t_acc, agree, f_acc = evaluate(
            model, dev_groups, tokenizer, max_len, device,
            fusion_alpha=args.blend_alpha, fusion_top_k=args.fusion_top_k,
        )
        print(
            f"Epoch {epoch}/{args.epochs} | loss={loss_sum/max(1,n_batches):.4f} | "
            f"dev Student={s_acc:.2f}% | Fusion@Top{args.fusion_top_k}={f_acc:.2f}% "
            f"(Teacher={t_acc:.2f}%, Agree={agree:.2f}%) | {time.time()-t_ep:.1f}s",
            flush=True,
        )
        metric = f_acc if args.fusion_weight > 0.0 else s_acc
        if metric > best_dev:
            best_dev = metric
            torch.save(
                {"config": cfg, "state_dict": model.state_dict(), "dev_acc": s_acc, "dev_fusion_acc": f_acc},
                best_pt,
            )
            size_bytes = export_reranker_binary(model, tokenizer, best_bin, blend_alpha=args.blend_alpha)
            print(f"  -> New best ({best_dev:.2f}%)! Exported {best_bin} ({size_bytes:,} bytes)", flush=True)

    print(f"Done. Best Dev Metric = {best_dev:.2f}%", flush=True)


if __name__ == "__main__":
    main()
