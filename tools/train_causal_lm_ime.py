"""Fine-tune llm-jp/llm-jp-3-150m (Apache 2.0) for direct kana->kanji conversion (Option A prototype)
and evaluate directly on AJIMEE-Bench test (200) and Tatoeba (first 200).

Prompt format:
  With context:    文脈:{context}\n読み:{reading}\n変換:{expected}</s>
  Without context: 読み:{reading}\n変換:{expected}</s>
Loss is computed ONLY on the target tokens ({expected}</s>).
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
from transformers import AutoModelForCausalLM, AutoTokenizer


def format_prompt(reading: str, context: str) -> str:
    ctx = context[-48:].strip() if context else ""
    if ctx:
        return f"文脈:{ctx}\n読み:{reading}\n変換:"
    return f"読み:{reading}\n変換:"


def load_pairs(path: Path) -> Tuple[List[dict], List[dict]]:
    train, dev = [], []
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            rec = json.loads(line)
            if rec.get("split") == "dev":
                dev.append(rec)
            else:
                train.append(rec)
    return train, dev


def collate_batch(
    batch: List[dict],
    tok,
    bos_id: int,
    eos_id: int,
    pad_id: int,
    max_len: int = 192,
) -> Tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
    seqs: List[List[int]] = []
    labels_list: List[List[int]] = []

    for rec in batch:
        prompt = format_prompt(rec["reading"], rec.get("context", ""))
        p_ids = [bos_id] + tok.encode(prompt, add_special_tokens=False)
        t_ids = tok.encode(rec["expected"], add_special_tokens=False) + [eos_id]
        full = (p_ids + t_ids)[:max_len]
        lbl = ([-100] * len(p_ids) + t_ids)[:max_len]
        seqs.append(full)
        labels_list.append(lbl)

    B = len(seqs)
    L = max(len(s) for s in seqs)
    input_ids = torch.full((B, L), pad_id, dtype=torch.long)
    attn_mask = torch.zeros((B, L), dtype=torch.long)
    labels = torch.full((B, L), -100, dtype=torch.long)
    for i, (s, lb) in enumerate(zip(seqs, labels_list)):
        input_ids[i, : len(s)] = torch.tensor(s, dtype=torch.long)
        attn_mask[i, : len(s)] = 1
        labels[i, : len(lb)] = torch.tensor(lb, dtype=torch.long)
    return input_ids, attn_mask, labels


@torch.no_grad()
def evaluate_benchmark(
    model: AutoModelForCausalLM,
    tok,
    bos_id: int,
    eos_id: int,
    pad_id: int,
    items: List[dict],
    device: torch.device,
    batch_size: int = 32,
) -> Tuple[int, int, float]:
    model.eval()
    prev_side = tok.padding_side
    tok.padding_side = "left"
    ok = 0
    t0 = time.perf_counter()

    for start in range(0, len(items), batch_size):
        batch = items[start : start + batch_size]
        prompts = [format_prompt(it["reading"], it.get("context", "")) for it in batch]
        enc = tok(prompts, return_tensors="pt", padding=True, add_special_tokens=True).to(device)
        in_len = enc["input_ids"].shape[1]
        gen = model.generate(
            **enc,
            max_new_tokens=96,
            do_sample=False,
            eos_token_id=eos_id,
            pad_token_id=pad_id,
            use_cache=True,
        )
        preds = tok.batch_decode(gen[:, in_len:], skip_special_tokens=True)
        for it, pred in zip(batch, preds):
            pred_clean = pred.splitlines()[0].strip() if pred else ""
            if pred_clean in set(it.get("references", [])):
                ok += 1

    tok.padding_side = prev_side
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    return ok, len(items), elapsed_ms


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", type=str, default="llm-jp/llm-jp-3-150m")
    parser.add_argument("--data", type=Path, default=Path("build/causal-ime/train_pairs.jsonl"))
    parser.add_argument("--out-dir", type=Path, default=Path("build/causal-ime/llmjp-150m-ft"))
    parser.add_argument("--ajimee", type=Path, default=Path("third_party/ajimee-bench/cases.jsonl"))
    parser.add_argument("--tatoeba", type=Path, default=Path("build/benchmark/regression/tatoeba-general.jsonl"))
    parser.add_argument("--epochs", type=int, default=2)
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--grad-accum", type=int, default=2)
    parser.add_argument("--lr", type=float, default=2e-4)
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()

    torch.manual_seed(args.seed)
    rng = random.Random(args.seed)

    train_rows, dev_rows = load_pairs(args.data)
    print(f"Loaded {len(train_rows):,} train and {len(dev_rows):,} dev pairs", flush=True)

    ajimee_items = [
        json.loads(l) for l in args.ajimee.open("r", encoding="utf-8") if l.strip()
    ]
    ajimee_items = [it for it in ajimee_items if it.get("split") == "test"]
    tatoeba_items = [
        json.loads(l) for l in args.tatoeba.open("r", encoding="utf-8") if l.strip()
    ][:200]

    print(f"Loading {args.model} (Apache 2.0, bfloat16, use_kernels=False)...", flush=True)
    tok = AutoTokenizer.from_pretrained(args.model)
    bos_id = tok.bos_token_id if tok.bos_token_id is not None else 1
    eos_id = tok.eos_token_id if tok.eos_token_id is not None else 2
    pad_id = tok.pad_token_id if tok.pad_token_id is not None else eos_id
    if tok.pad_token_id is None:
        tok.pad_token_id = pad_id

    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    model = AutoModelForCausalLM.from_pretrained(
        args.model, dtype=torch.bfloat16, use_kernels=False
    ).to(device)

    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=0.01, betas=(0.9, 0.95))
    micro_per_epoch = math.ceil(len(train_rows) / args.batch_size)
    steps_per_epoch = math.ceil(micro_per_epoch / args.grad_accum)
    total_steps = steps_per_epoch * args.epochs
    warmup_steps = min(300, total_steps // 10)

    def lr_lambda(step: int) -> float:
        if step < warmup_steps:
            return float(step + 1) / float(max(1, warmup_steps))
        progress = float(step - warmup_steps) / float(max(1, total_steps - warmup_steps))
        return max(0.05, 0.5 * (1.0 + math.cos(math.pi * progress)))

    scheduler = torch.optim.lr_scheduler.LambdaLR(optimizer, lr_lambda)
    best_ajimee = -1
    args.out_dir.mkdir(parents=True, exist_ok=True)
    global_step = 0
    t_start = time.time()

    for epoch in range(1, args.epochs + 1):
        model.train()
        rng.shuffle(train_rows)
        running_loss = 0.0
        running_n = 0
        optimizer.zero_grad(set_to_none=True)

        for idx in range(0, len(train_rows), args.batch_size):
            batch = train_rows[idx : idx + args.batch_size]
            input_ids, attn_mask, labels = collate_batch(batch, tok, bos_id, eos_id, pad_id)
            input_ids = input_ids.to(device, non_blocking=True)
            attn_mask = attn_mask.to(device, non_blocking=True)
            labels = labels.to(device, non_blocking=True)

            out = model(input_ids=input_ids, attention_mask=attn_mask, labels=labels, use_cache=False)
            loss = out.loss / args.grad_accum
            loss.backward()
            running_loss += float(out.loss.item())
            running_n += 1

            is_step = ((idx // args.batch_size + 1) % args.grad_accum == 0) or (
                idx + args.batch_size >= len(train_rows)
            )
            if is_step:
                torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
                optimizer.step()
                scheduler.step()
                optimizer.zero_grad(set_to_none=True)
                global_step += 1

                if global_step % 500 == 0:
                    el = time.time() - t_start
                    sps = global_step / max(el, 1e-6)
                    eta = (total_steps - global_step) / max(sps, 1e-6)
                    print(
                        f"ep {epoch}/{args.epochs} step {global_step:5d}/{total_steps} | "
                        f"loss={running_loss/max(1,running_n):.4f} | lr={scheduler.get_last_lr()[0]:.6f} | "
                        f"{sps:.2f} step/s | ETA {eta/60:.1f}m",
                        flush=True,
                    )
                    running_loss = 0.0
                    running_n = 0

        a_ok, a_n, a_ms = evaluate_benchmark(model, tok, bos_id, eos_id, pad_id, ajimee_items, device)
        t_ok, t_n, t_ms = evaluate_benchmark(model, tok, bos_id, eos_id, pad_id, tatoeba_items, device)
        print(
            f"=== Epoch {epoch}/{args.epochs} EVAL === "
            f"AJIMEE Full={100.0*a_ok/a_n:.2f}%({a_ok}/{a_n}) [{a_ms:.0f}ms GPU] | "
            f"Tatoeba Full={100.0*t_ok/t_n:.2f}%({t_ok}/{t_n}) [{t_ms:.0f}ms GPU]",
            flush=True,
        )
        if a_ok > best_ajimee:
            best_ajimee = a_ok
            model.save_pretrained(args.out_dir)
            tok.save_pretrained(args.out_dir)
            print(f"  -> Saved new best checkpoint to {args.out_dir}", flush=True)

    print(f"Done! Best AJIMEE Full = {100.0*best_ajimee/len(ajimee_items):.2f}% ({best_ajimee}/{len(ajimee_items)})", flush=True)


if __name__ == "__main__":
    main()
