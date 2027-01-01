#!/usr/bin/env python3
"""Build a balanced, leakage-free multi-domain (reading, context, expected) dataset
for retraining CommonIME's neural reranker across Wikipedia, Tatoeba, Supplemental,
and Daily prose — using only workspace assets and training splits.
"""

from __future__ import annotations

import gzip
import hashlib
import json
import random
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAGIC = b"CIDIC001"

CLAUSE_SPLIT_RE = re.compile(r"[、。！？!?；;\n\r「」『』（）()［］【】・…—―]+")
PURE_JAPANESE_RE = re.compile(r"^[\u3041-\u3096\u30A1-\u30F6\u30FC\u3400-\u4DBF\u4E00-\u9FFF々〆ヶ]+$")
HIRAGANA_RE = re.compile(r"^[\u3041-\u3096\u30FC]+$")
KATAKANA_RE = re.compile(r"^[\u30A1-\u30F6\u30FC]+$")


def katakana_to_hiragana(text: str) -> str:
    out = []
    for ch in text:
        code = ord(ch)
        if 0x30A1 <= code <= 0x30F6:
            out.append(chr(code - 0x60))
        else:
            out.append(ch)
    return "".join(out)


def load_surface_to_reading(dict_path: Path) -> dict[str, tuple[str, int]]:
    """Build surface -> (best_reading, word_cost) from CommonIME dictionary binary."""
    data = dict_path.read_bytes()
    if data[:8] != MAGIC:
        raise ValueError("Invalid dictionary magic")
    version, group_count = struct.unpack_from("<II", data, 8)
    header_size = 24 if version == 6 else 16
    fixed_size = 12 if version == 6 else 10
    offsets = struct.unpack_from(f"<{group_count}I", data, header_size)

    best: dict[str, tuple[str, int]] = {}
    for offset in offsets:
        rlen, count = struct.unpack_from("<HH", data, offset)
        reading = data[offset + 4 : offset + 4 + rlen].decode("utf-8")
        pos = offset + 4 + rlen
        # Only use main dictionary entries (skip trailing single-kanji fallback tails)
        limit = min(count, 16)
        for _ in range(limit):
            cost, slen = struct.unpack_from("<iH", data, pos)
            surface = data[pos + fixed_size : pos + fixed_size + slen].decode("utf-8")
            pos += fixed_size + slen
            prev = best.get(surface)
            if prev is None or cost < prev[1]:
                best[surface] = (reading, cost)
    return best


def surface_to_reading_dp(text: str, vocab: dict[str, tuple[str, int]]) -> str | None:
    """Convert a clean Japanese clause surface to its hiragana reading via DP."""
    if not text or not PURE_JAPANESE_RE.match(text):
        return None
    if HIRAGANA_RE.match(text):
        return text
    if KATAKANA_RE.match(text):
        return katakana_to_hiragana(text)

    n = len(text)
    inf = 10**15
    dp = [inf] * (n + 1)
    prev = [-1] * (n + 1)
    chosen_reading = [""] * (n + 1)
    dp[0] = 0

    for i in range(n):
        if dp[i] >= inf:
            continue
        max_end = min(n, i + 16)
        for j in range(i + 1, max_end + 1):
            sub = text[i:j]
            hit = vocab.get(sub)
            if hit is not None:
                reading, cost = hit
                cand = dp[i] + max(cost, -5000) + 2500
                if cand < dp[j]:
                    dp[j] = cand
                    prev[j] = i
                    chosen_reading[j] = reading
            elif HIRAGANA_RE.match(sub) and (j - i) <= 6:
                cand = dp[i] + 5500 + (j - i) * 600
                if cand < dp[j]:
                    dp[j] = cand
                    prev[j] = i
                    chosen_reading[j] = sub
            elif KATAKANA_RE.match(sub) and (j - i) <= 12:
                cand = dp[i] + 4500 + (j - i) * 300
                if cand < dp[j]:
                    dp[j] = cand
                    prev[j] = i
                    chosen_reading[j] = katakana_to_hiragana(sub)

    if dp[n] >= inf:
        return None
    parts = []
    cur = n
    while cur > 0:
        parts.append(chosen_reading[cur])
        cur = prev[cur]
    parts.reverse()
    reading = "".join(parts)
    if not (2 <= len(reading) <= 36) or not HIRAGANA_RE.match(reading):
        return None
    return reading


def extract_clauses_from_sentence(sentence: str, prev_context: str, vocab: dict[str, tuple[str, int]]):
    """Yield (reading, context, surface) pairs for clauses + mid-clause continuations."""
    results = []
    pos = 0
    for match in CLAUSE_SPLIT_RE.finditer(sentence):
        end = match.start()
        if end > pos:
            clause = sentence[pos:end]
            ctx = (prev_context + sentence[:pos])[-32:]
            reading = surface_to_reading_dp(clause, vocab)
            if reading is not None:
                results.append((reading, ctx, clause))
                # Also create a mid-clause continuation example (split after a particle)
                for p in ("の", "を", "に", "が", "は", "で", "と"):
                    idx = clause.find(p, 2)
                    if 2 <= idx <= len(clause) - 3:
                        tail = clause[idx + 1 :]
                        tail_read = surface_to_reading_dp(tail, vocab)
                        if tail_read is not None and 2 <= len(tail_read) <= 24:
                            results.append((tail_read, (ctx + clause[: idx + 1])[-32:], tail))
                        break
        pos = match.end()
    if pos < len(sentence):
        clause = sentence[pos:]
        ctx = (prev_context + sentence[:pos])[-32:]
        reading = surface_to_reading_dp(clause, vocab)
        if reading is not None:
            results.append((reading, ctx, clause))
    return results


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")
    rng = random.Random(20261203)
    vocab = load_surface_to_reading(ROOT / "assets/commonime-unidic.bin")
    print(f"Loaded {len(vocab)} surface->reading entries", flush=True)

    excluded_pages = set()
    excl_path = ROOT / "third_party/wikipedia-benchmark/excluded_page_ids.txt"
    if excl_path.is_file():
        for line in excl_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line.isdigit():
                excluded_pages.add(int(line))

    # Also exclude every exact dev/test reading+reference pair from benchmarks & regression suites
    banned_surfaces = set()
    for p in (
        ROOT / "third_party/wikipedia-benchmark/cases.jsonl",
        ROOT / "third_party/ajimee-bench/cases.jsonl",
        ROOT / "build/benchmark/continuation-dev.jsonl",
        ROOT / "build/benchmark/regression/tatoeba-general.jsonl",
        ROOT / "build/benchmark/regression/supplemental-heldout.jsonl",
        ROOT / "build/benchmark/regression/daily-jma-weather.jsonl",
        ROOT / "build/benchmark/regression/daily-maff-food.jsonl",
        ROOT / "build/benchmark/regression/daily-mhlw-work.jsonl",
    ):
        if not p.is_file():
            continue
        with p.open(encoding="utf-8") as f:
            for line in f:
                c = json.loads(line)
                for ref in c.get("references", ()):
                    banned_surfaces.add(ref)

    pairs: list[dict] = []
    seen = set()

    def add_pair(reading: str, context: str, expected: str, domain: str, split: str) -> bool:
        if expected in banned_surfaces or len(reading) < 2 or len(reading) > 36:
            return False
        key = (reading, context[-16:], expected)
        if key in seen:
            return False
        seen.add(key)
        pairs.append({
            "reading": reading,
            "context": context[-32:],
            "expected": expected,
            "domain": domain,
            "split": split,
        })
        return True

    # 1. Tatoeba pairs from existing build/rerank/examples.jsonl (already audit-excluded)
    tatoeba_count = 0
    with (ROOT / "build/rerank/examples.jsonl").open(encoding="utf-8") as f:
        for line in f:
            rec = json.loads(line)
            if rec.get("split") == "test":
                continue
            sp = "validation" if rec.get("split") == "development" else "train"
            if add_pair(rec["reading"], rec.get("context", ""), rec["expected"], "tatoeba", sp):
                tatoeba_count += 1
    print(f"Tatoeba pairs: {tatoeba_count}", flush=True)

    # 2. Supplemental & Daily corpora (strictly split == "train")
    supp_count = 0
    for domain, path in (
        ("supplemental", ROOT / "third_party/supplemental-corpus/sentences.jsonl"),
        ("daily", ROOT / "third_party/daily-corpus/sentences.jsonl"),
    ):
        with path.open(encoding="utf-8") as f:
            for line in f:
                rec = json.loads(line)
                if rec.get("split") != "train":
                    continue
                for reading, ctx, surf in extract_clauses_from_sentence(rec["text"], "", vocab):
                    h = hashlib.md5((reading + surf).encode("utf-8")).digest()[0]
                    sp = "validation" if h < 20 else "train"
                    if add_pair(reading, ctx, surf, domain, sp):
                        supp_count += 1
    print(f"Supplemental + Daily pairs: {supp_count}", flush=True)

    # 3. Wikipedia corpus (diverse sampling across all 7 shards, target 26,000 pairs)
    wiki_target = 26000
    wiki_count = 0
    shard_paths = sorted((ROOT / "build/wikipedia-corpus").glob("*.jsonl.gz"))
    per_shard_target = wiki_target // max(1, len(shard_paths)) + 100
    for shard_path in shard_paths:
        shard_added = 0
        with gzip.open(shard_path, "rt", encoding="utf-8") as f:
            for line_idx, line in enumerate(f):
                # Deterministic stride across the whole shard for topic diversity
                if line_idx % 17 != 0:
                    continue
                article = json.loads(line)
                if article.get("pageid") in excluded_pages:
                    continue
                paragraphs = article.get("paragraphs", [])
                if not paragraphs:
                    continue
                para = paragraphs[line_idx % len(paragraphs)]
                prev_ctx = ""
                for sent in para[:3]:
                    extracted = extract_clauses_from_sentence(sent, prev_ctx, vocab)
                    prev_ctx = sent[-32:]
                    if not extracted:
                        continue
                    reading, ctx, surf = extracted[line_idx % len(extracted)]
                    h = hashlib.md5(f"{article['pageid']}:{reading}:{surf}".encode("utf-8")).digest()[0]
                    sp = "validation" if h < 20 else "train"
                    if add_pair(reading, ctx, surf, "wikipedia", sp):
                        shard_added += 1
                        wiki_count += 1
                        if shard_added >= per_shard_target:
                            break
                if shard_added >= per_shard_target:
                    break
        print(f"  {shard_path.name}: +{shard_added} (total wiki={wiki_count})", flush=True)

    rng.shuffle(pairs)
    out_path = ROOT / "build/rerank/multidomain-pairs.jsonl"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("w", encoding="utf-8", newline="\n") as out:
        for row in pairs:
            out.write(json.dumps(row, ensure_ascii=False) + "\n")
    train_n = sum(1 for r in pairs if r["split"] == "train")
    val_n = sum(1 for r in pairs if r["split"] == "validation")
    print(f"Wrote {len(pairs)} pairs (train={train_n}, val={val_n}) -> {out_path}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
