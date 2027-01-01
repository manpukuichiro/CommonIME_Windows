"""Stage 1: Build character vocabulary & pretrain TinyTransformerMLM on Japanese corpora.

Uses:
- build/wikipedia-corpus/jawiki-*.jsonl.gz (Japanese Wikipedia articles)
- build/rerank/multidomain-pairs.jsonl (Tatoeba, gov, daily, Wikipedia phrases)

Runs on RTX 3060 in bfloat16 AMP (~4-6 min for 20,000 steps of batch 256).
"""

from __future__ import annotations

import argparse
import gzip
import json
import math
import random
import re
import time
from collections import Counter
from pathlib import Path
from typing import Iterator, List

import torch
import torch.nn.functional as F

from transformer_reranker_model import (
    CLS_ID,
    MASK_ID,
    PAD_ID,
    SEP_ID,
    SPECIAL_COUNT,
    CharTokenizer,
    TinyTransformerEncoder,
    TinyTransformerMLM,
)

SENTENCE_SPLIT_RE = re.compile(r"[。！？\n]+")


def iter_wikipedia_sentences(wiki_dir: Path, max_articles_per_file: int = 0) -> Iterator[str]:
    files = sorted(wiki_dir.glob("*.jsonl.gz"))
    for path in files:
        count = 0
        with gzip.open(path, "rt", encoding="utf-8", errors="ignore") as f:
            for line in f:
                if not line.strip():
                    continue
                try:
                    obj = json.loads(line)
                except json.JSONDecodeError:
                    continue
                paragraphs = obj.get("paragraphs")
                if paragraphs:
                    for paragraph in paragraphs:
                        for seg in paragraph:
                            seg = seg.strip()
                            if 12 <= len(seg) <= 120:
                                yield seg
                else:
                    text = obj.get("text") or obj.get("body") or ""
                    for seg in SENTENCE_SPLIT_RE.split(text):
                        seg = seg.strip()
                        if 12 <= len(seg) <= 120:
                            yield seg
                count += 1
                if max_articles_per_file > 0 and count >= max_articles_per_file:
                    break


def iter_multidomain_sentences(pairs_path: Path) -> Iterator[str]:
    if not pairs_path.exists():
        return
    with pairs_path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError:
                continue
            if obj.get("split") != "train":
                continue
            text = (obj.get("context") or "") + (obj.get("expected") or "")
            text = text.strip()
            if len(text) >= 8:
                yield text


def build_vocab(wiki_dir: Path, pairs_path: Path, vocab_size: int) -> CharTokenizer:
    counter: Counter[str] = Counter()
    # Always include full basic hiragana, katakana, ASCII printable, and common punctuation
    for cp in range(0x3041, 0x3097):  # hiragana
        counter[chr(cp)] += 1_000_000
    for cp in range(0x30A1, 0x30FD):  # katakana + ー
        counter[chr(cp)] += 1_000_000
    for ch in "ー・、。「」『』（）！？：；…―〜～－＋＝／％＆＠＃＄￥0123456789０１２３４５６７８９ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz":
        counter[ch] += 1_000_000

    for text in iter_multidomain_sentences(pairs_path):
        for ch in text:
            if 0x20 <= ord(ch) <= 0xFFFF:
                counter[ch] += 5

    for idx, text in enumerate(iter_wikipedia_sentences(wiki_dir, max_articles_per_file=25000)):
        for ch in text:
            if 0x20 <= ord(ch) <= 0xFFFF:
                counter[ch] += 1
        if idx >= 400_000:
            break

    top_chars = [ch for ch, _ in counter.most_common(vocab_size - SPECIAL_COUNT)]
    return CharTokenizer(top_chars)


def load_training_pool(
    wiki_dir: Path, pairs_path: Path, max_wiki_sentences: int, seed: int
) -> List[str]:
    rng = random.Random(seed)
    pool: List[str] = []
    # Add multidomain sentences (3x upsampled so daily/Tatoeba/gov style is well represented)
    md = list(iter_multidomain_sentences(pairs_path))
    pool.extend(md)
    pool.extend(md)
    pool.extend(md)

    wiki_count = 0
    for seg in iter_wikipedia_sentences(wiki_dir):
        pool.append(seg)
        wiki_count += 1
        if wiki_count >= max_wiki_sentences:
            break
    rng.shuffle(pool)
    return pool


def make_mlm_batch(
    sentences: List[str],
    tokenizer: CharTokenizer,
    max_len: int,
    rng: random.Random,
    device: torch.device,
) -> tuple[torch.Tensor, torch.Tensor]:
    B = len(sentences)
    input_ids = torch.full((B, max_len), PAD_ID, dtype=torch.long)
    labels = torch.full((B, max_len), -100, dtype=torch.long)
    vocab_size = tokenizer.vocab_size

    for i, text in enumerate(sentences):
        # Random window if sentence > max_len - 2
        if len(text) > max_len - 2:
            start = rng.randint(0, len(text) - (max_len - 2))
            text = text[start : start + max_len - 2]
        ids = [CLS_ID] + tokenizer.encode_text(text) + [SEP_ID]
        L = len(ids)
        input_ids[i, :L] = torch.tensor(ids, dtype=torch.long)

        # Mask 15% of content tokens (positions 1..L-2), slightly favoring kanji
        content_positions = list(range(1, L - 1))
        if not content_positions:
            continue
        num_mask = max(1, int(round(len(content_positions) * 0.15)))
        chosen = rng.sample(content_positions, min(num_mask, len(content_positions)))
        for pos in chosen:
            orig = ids[pos]
            labels[i, pos] = orig
            r = rng.random()
            if r < 0.80:
                input_ids[i, pos] = MASK_ID
            elif r < 0.90:
                input_ids[i, pos] = rng.randint(SPECIAL_COUNT, vocab_size - 1)
            # else 10% unchanged

    return input_ids.to(device, non_blocking=True), labels.to(device, non_blocking=True)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--wiki-dir", type=Path, default=Path("build/wikipedia-corpus"))
    parser.add_argument("--pairs-path", type=Path, default=Path("build/rerank/multidomain-pairs.jsonl"))
    parser.add_argument("--out-dir", type=Path, default=Path("build/transformer"))
    parser.add_argument("--vocab-size", type=int, default=4096)
    parser.add_argument("--max-len", type=int, default=64)
    parser.add_argument("--d-model", type=int, default=128)
    parser.add_argument("--n-heads", type=int, default=4)
    parser.add_argument("--n-layers", type=int, default=3)
    parser.add_argument("--d-ff", type=int, default=256)
    parser.add_argument("--max-wiki-sentences", type=int, default=600_000)
    parser.add_argument("--steps", type=int, default=15_000)
    parser.add_argument("--batch-size", type=int, default=256)
    parser.add_argument("--lr", type=float, default=1.5e-3)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--ckpt-name", type=str, default="mlm_encoder.pt")
    args = parser.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    vocab_path = args.out_dir / "vocab.txt"
    ckpt_path = args.out_dir / args.ckpt_name

    t0 = time.time()
    if vocab_path.exists():
        tokenizer = CharTokenizer.load(vocab_path)
        print(f"Loaded existing vocab ({tokenizer.vocab_size} tokens) from {vocab_path}", flush=True)
    else:
        print("Building character vocabulary...", flush=True)
        tokenizer = build_vocab(args.wiki_dir, args.pairs_path, args.vocab_size)
        tokenizer.save(vocab_path)
        print(f"Saved vocab ({tokenizer.vocab_size} tokens) to {vocab_path} in {time.time()-t0:.1f}s", flush=True)

    print(f"Loading training sentences (max_wiki={args.max_wiki_sentences})...", flush=True)
    t1 = time.time()
    pool = load_training_pool(args.wiki_dir, args.pairs_path, args.max_wiki_sentences, args.seed)
    print(f"Loaded {len(pool):,} sentences in {time.time()-t1:.1f}s", flush=True)

    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    print(f"Training TinyTransformerMLM on {device}...", flush=True)
    torch.manual_seed(args.seed)
    rng = random.Random(args.seed)

    encoder = TinyTransformerEncoder(
        vocab_size=tokenizer.vocab_size,
        max_seq_len=args.max_len,
        d_model=args.d_model,
        n_heads=args.n_heads,
        n_layers=args.n_layers,
        d_ff=args.d_ff,
        dropout=0.1,
    )
    model = TinyTransformerMLM(encoder).to(device)
    total_params = sum(p.numel() for p in model.parameters())
    print(f"Total parameters: {total_params:,}", flush=True)

    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=0.01, betas=(0.9, 0.98))
    warmup_steps = min(500, args.steps // 10)

    def lr_lambda(step: int) -> float:
        if step < warmup_steps:
            return float(step + 1) / float(max(1, warmup_steps))
        progress = float(step - warmup_steps) / float(max(1, args.steps - warmup_steps))
        return max(0.05, 0.5 * (1.0 + math.cos(math.pi * progress)))

    scheduler = torch.optim.lr_scheduler.LambdaLR(optimizer, lr_lambda)
    use_amp = device.type == "cuda"
    amp_dtype = torch.bfloat16 if (use_amp and torch.cuda.is_bf16_supported()) else torch.float16

    model.train()
    pool_idx = 0
    running_loss = 0.0
    t_train = time.time()

    for step in range(1, args.steps + 1):
        if pool_idx + args.batch_size > len(pool):
            rng.shuffle(pool)
            pool_idx = 0
        batch_texts = pool[pool_idx : pool_idx + args.batch_size]
        pool_idx += args.batch_size

        input_ids, labels = make_mlm_batch(batch_texts, tokenizer, args.max_len, rng, device)
        optimizer.zero_grad(set_to_none=True)
        with torch.amp.autocast(device_type=device.type, dtype=amp_dtype, enabled=use_amp):
            logits = model(input_ids)
            loss = F.cross_entropy(logits.view(-1, logits.size(-1)), labels.view(-1), ignore_index=-100)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        optimizer.step()
        scheduler.step()

        running_loss += float(loss.item())
        if step % 1000 == 0 or step == args.steps:
            avg_loss = running_loss / (1000 if step % 1000 == 0 else (step % 1000))
            running_loss = 0.0
            elapsed = time.time() - t_train
            sps = step / max(elapsed, 1e-6)
            print(
                f"step {step:5d}/{args.steps} | loss={avg_loss:.4f} | lr={scheduler.get_last_lr()[0]:.6f} | {sps:.1f} steps/s | {elapsed:.1f}s",
                flush=True,
            )

    torch.save(
        {
            "config": {
                "vocab_size": tokenizer.vocab_size,
                "max_seq_len": args.max_len,
                "d_model": args.d_model,
                "n_heads": args.n_heads,
                "n_layers": args.n_layers,
                "d_ff": args.d_ff,
            },
            "encoder_state_dict": encoder.state_dict(),
        },
        ckpt_path,
    )
    print(f"Saved pretrained encoder to {ckpt_path}", flush=True)


if __name__ == "__main__":
    main()
