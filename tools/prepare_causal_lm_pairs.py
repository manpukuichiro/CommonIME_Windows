"""Generate ~400,000 leakage-free (context, reading, expected) pairs for direct Causal LM IME fine-tuning.

Uses fugashi + UniDic (katakana -> hiragana conversion of node.feature.kana) so readings are
linguistically accurate and preserve punctuation (、。！？) just like real IME input & AJIMEE-Bench.

100% license-clean sources:
- Japanese Wikipedia (CC BY-SA 4.0, build/wikipedia-corpus/*.jsonl.gz)
- Tatoeba (CC BY 2.0 FR, build/jpn_sentences_detailed.tsv.bz2)
- Supplemental & Daily government prose (CC BY 4.0 / Gov Std 2.0, train split only)
- Synthetic business/dialogue/homophone sentences (Apache 2.0, build/clean-corpora/synthetic_llmjp37b.jsonl)

Strict anti-leakage:
- Excludes all page IDs in third_party/wikipedia-benchmark/excluded_page_ids.txt
- Excludes every reading & reference surface from AJIMEE-Bench, Wikipedia benchmark,
  Tatoeba regression, supplemental heldout, and daily regression suites.
"""

from __future__ import annotations

import argparse
import bz2
import gzip
import json
import random
import re
import time
import unicodedata
from pathlib import Path
from typing import List, Set, Tuple

import fugashi

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_UNIDIC = Path.home() / "Downloads" / "unidic-cwj-202512_full"

ALLOWED_SURFACE_RE = re.compile(
    r"^[\u3041-\u3096\u30A1-\u30F6\u30FC\u3400-\u4DBF\u4E00-\u9FFF々〆ヶ、。！？「」・ー]+$"
)
KANA_ONLY_RE = re.compile(r"^[\u3041-\u3096\u30FC、。！？「」・ー]+$")


def kata_to_hira(s: str) -> str:
    out = []
    for ch in s:
        c = ord(ch)
        if 0x30A1 <= c <= 0x30F6:
            out.append(chr(c - 0x60))
        else:
            out.append(ch)
    return "".join(out)


def sentence_to_reading(tagger: fugashi.GenericTagger, text: str) -> str | None:
    text = unicodedata.normalize("NFKC", text).strip()
    if not (6 <= len(text) <= 80):
        return None
    if not ALLOWED_SURFACE_RE.match(text):
        return None
    if not any("\u4e00" <= ch <= "\u9fff" for ch in text):
        return None

    parts: List[str] = []
    for node in tagger(text):
        surf = node.surface
        if not surf:
            continue
        # Punctuation stays as-is in reading
        if all(ch in "、。！？「」・ー" for ch in surf):
            parts.append(surf)
            continue
        # Pure hiragana/katakana surface -> direct hiragana reading
        if all(("\u3041" <= ch <= "\u3096") or ("\u30A1" <= ch <= "\u30F6") or ch == "ー" for ch in surf):
            parts.append(kata_to_hira(surf))
            continue
        # UniDic feature: kana is index 6 in standard unidic-cwj (or feature.kana)
        feats = node.feature
        kana = None
        if len(feats) > 6 and feats[6] and feats[6] != "*":
            kana = feats[6]
        elif len(feats) > 9 and feats[9] and feats[9] != "*":
            kana = feats[9]
        if not kana:
            return None
        hira = kata_to_hira(kana)
        if not all(("\u3041" <= ch <= "\u3096") or ch == "ー" for ch in hira):
            return None
        parts.append(hira)

    reading = "".join(parts)
    if not (6 <= len(reading) <= 110) or not KANA_ONLY_RE.match(reading):
        return None
    return reading


def load_exclusions() -> Tuple[Set[int], Set[str], Set[str]]:
    excluded_pages: Set[int] = set()
    excl_path = ROOT / "third_party/wikipedia-benchmark/excluded_page_ids.txt"
    if excl_path.is_file():
        for line in excl_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line.isdigit():
                excluded_pages.add(int(line))

    banned_readings: Set[str] = set()
    banned_surfaces: Set[str] = set()
    for rel in (
        "third_party/wikipedia-benchmark/cases.jsonl",
        "third_party/ajimee-bench/cases.jsonl",
        "build/benchmark/continuation-dev.jsonl",
        "build/benchmark/regression/tatoeba-general.jsonl",
        "build/benchmark/regression/supplemental-heldout.jsonl",
        "build/benchmark/regression/daily-jma-weather.jsonl",
        "build/benchmark/regression/daily-maff-food.jsonl",
        "build/benchmark/regression/daily-mhlw-work.jsonl",
    ):
        p = ROOT / rel
        if not p.is_file():
            continue
        with p.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                c = json.loads(line)
                r = c.get("reading", "")
                if r:
                    banned_readings.add(r)
                for ref in c.get("references", ()):
                    banned_surfaces.add(unicodedata.normalize("NFKC", ref).strip())
    return excluded_pages, banned_readings, banned_surfaces


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--unidic", type=Path, default=DEFAULT_UNIDIC)
    parser.add_argument("--wiki-target", type=int, default=220000)
    parser.add_argument("--tatoeba-target", type=int, default=120000)
    parser.add_argument("--out", type=Path, default=Path("build/causal-ime/train_pairs.jsonl"))
    parser.add_argument("--seed", type=int, default=20270101)
    args = parser.parse_args()

    t0 = time.time()
    rng = random.Random(args.seed)
    excluded_pages, banned_readings, banned_surfaces = load_exclusions()
    print(
        f"Exclusions: {len(excluded_pages):,} wiki pages, "
        f"{len(banned_readings):,} eval readings, {len(banned_surfaces):,} eval surfaces",
        flush=True,
    )

    tagger = fugashi.GenericTagger(f'-r NUL -d "{args.unidic}"')
    seen: Set[Tuple[str, str]] = set()
    rows: List[dict] = []

    def try_add(text: str, ctx: str, domain: str) -> bool:
        norm = unicodedata.normalize("NFKC", text).strip()
        if norm in banned_surfaces:
            return False
        reading = sentence_to_reading(tagger, norm)
        if reading is None or reading in banned_readings:
            return False
        ctx_clean = unicodedata.normalize("NFKC", ctx).strip()[-48:]
        key = (reading, ctx_clean[-20:])
        if key in seen:
            return False
        seen.add(key)
        rows.append({"reading": reading, "context": ctx_clean, "expected": norm, "domain": domain})
        # Also create a 25% chance of context-split continuation pair for long sentences!
        if len(norm) >= 20 and "、" in norm[6:-6] and rng.random() < 0.35:
            cut = norm.find("、", 6)
            if 6 <= cut <= len(norm) - 7:
                head = norm[: cut + 1]
                tail = norm[cut + 1 :]
                tail_r = sentence_to_reading(tagger, tail)
                if tail_r is not None and tail_r not in banned_readings:
                    new_ctx = (ctx_clean + head)[-48:]
                    key2 = (tail_r, new_ctx[-20:])
                    if key2 not in seen:
                        seen.add(key2)
                        rows.append({"reading": tail_r, "context": new_ctx, "expected": tail, "domain": domain})
        return True

    # 1. Tatoeba (CC BY 2.0 FR)
    t_cnt = 0
    tat_path = ROOT / "build/jpn_sentences_detailed.tsv.bz2"
    with bz2.open(tat_path, "rt", encoding="utf-8") as f:
        for line in f:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 3 and fields[1] == "jpn":
                if try_add(fields[2], "", "tatoeba"):
                    t_cnt += 1
                    if t_cnt >= args.tatoeba_target:
                        break
    print(f"Tatoeba pairs: {t_cnt:,} (total rows={len(rows):,}, {time.time()-t0:.1f}s)", flush=True)

    # 2. Supplemental & Daily government prose (train split only)
    g_cnt = 0
    for dom, rel in (
        ("supplemental", "third_party/supplemental-corpus/sentences.jsonl"),
        ("daily", "third_party/daily-corpus/sentences.jsonl"),
    ):
        p = ROOT / rel
        if not p.is_file():
            continue
        with p.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                if rec.get("split") != "train":
                    continue
                if try_add(rec["text"], "", dom):
                    g_cnt += 1
    print(f"Gov/Daily pairs: {g_cnt:,} (total rows={len(rows):,}, {time.time()-t0:.1f}s)", flush=True)

    # 3. Synthetic Apache-2.0 business/dialogue/homophone sentences
    s_cnt = 0
    synth_path = ROOT / "build/clean-corpora/synthetic_llmjp37b.jsonl"
    if synth_path.is_file():
        with synth_path.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                if try_add(rec["text"], "", rec.get("domain", "synth")):
                    s_cnt += 1
    print(f"Synthetic pairs: {s_cnt:,} (total rows={len(rows):,}, {time.time()-t0:.1f}s)", flush=True)

    # 4. Japanese Wikipedia (CC BY-SA 4.0) across all 7 shards with preceding sentence context!
    shard_paths = sorted((ROOT / "build/wikipedia-corpus").glob("*.jsonl.gz"))
    per_shard = args.wiki_target // max(1, len(shard_paths)) + 100
    w_cnt = 0
    for shard_path in shard_paths:
        s_added = 0
        with gzip.open(shard_path, "rt", encoding="utf-8", errors="ignore") as f:
            for line_idx, line in enumerate(f):
                if line_idx % 3 != 0:
                    continue
                try:
                    art = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if art.get("pageid") in excluded_pages:
                    continue
                for para in art.get("paragraphs", [])[:2]:
                    prev_ctx = ""
                    for sent in para[:3]:
                        use_ctx = prev_ctx if rng.random() < 0.5 else ""
                        if try_add(sent, use_ctx, "wikipedia"):
                            s_added += 1
                            w_cnt += 1
                        prev_ctx = sent[-48:]
                        if s_added >= per_shard:
                            break
                    if s_added >= per_shard:
                        break
                if s_added >= per_shard:
                    break
        print(f"  {shard_path.name}: +{s_added:,} (total wiki={w_cnt:,})", flush=True)

    rng.shuffle(rows)
    dev_n = 2000
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8") as f:
        for idx, r in enumerate(rows):
            r["split"] = "dev" if idx < dev_n else "train"
            f.write(json.dumps(r, ensure_ascii=False) + "\n")

    print(
        f"Saved {len(rows):,} total pairs ({len(rows)-dev_n:,} train / {dev_n:,} dev) "
        f"-> {args.out} in {time.time()-t0:.1f}s",
        flush=True,
    )


if __name__ == "__main__":
    main()
