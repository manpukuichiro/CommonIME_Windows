"""Generate a strictly balanced, leakage-free multi-domain candidate dataset from clean corpora:
- SNOW T15 & T23 (CC BY 4.0)           : ~15,000 groups (everyday Japanese)
- Aozora Bunko modern (CC BY 4.0 / PD) : ~10,000 groups (narrative & dialogue)
- Synthetic llm-jp-3-3.7b (Apache 2.0) : ~10,000 groups (business, daily, homophones)
- Existing clean scored groups         : ~49,000 groups (Tatoeba, Gov/Daily, Wikipedia)
Total: ~84,000 balanced groups where Wikipedia is a minority (~25%) instead of 75%!

Strict anti-leakage: excludes all readings/surfaces from AJIMEE-Bench, Wikipedia benchmark,
Tatoeba regression, supplemental heldout, and daily regression suites.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import random
import time
from pathlib import Path
from typing import Dict, List, Set, Tuple

from generate_stage1_groups_large import (
    ROOT,
    extract_clauses_48,
    load_exclusions,
    run_stage1_worker,
)
from prepare_multidomain_reranker_pairs import load_surface_to_reading


def sample_pairs_from_jsonl(
    jsonl_path: Path,
    target: int,
    vocab: Dict[str, Tuple[str, int]],
    banned_readings: Set[str],
    banned_surfaces: Set[str],
    seen_keys: Set[Tuple[str, str]],
    rng: random.Random,
) -> List[dict]:
    if not jsonl_path.exists():
        return []
    lines = [json.loads(ln) for ln in jsonl_path.open("r", encoding="utf-8") if ln.strip()]
    rng.shuffle(lines)
    out: List[dict] = []
    for rec in lines:
        text = rec.get("text", "")
        domain = rec.get("domain", jsonl_path.stem)
        extracted = extract_clauses_48(text, "", vocab)
        if not extracted:
            continue
        # Prefer clauses with at least 1 kanji and length >= 3 readings
        rng.shuffle(extracted)
        for reading, ctx, surf in extracted:
            if (
                reading in banned_readings
                or surf in banned_surfaces
                or len(reading) < 3
                or len(reading) > 36
            ):
                continue
            if not any("\u4e00" <= ch <= "\u9fff" for ch in surf):
                continue
            key = (reading, ctx[-24:])
            if key in seen_keys:
                continue
            seen_keys.add(key)
            out.append(
                {
                    "reading": reading,
                    "context": ctx[-48:],
                    "expected": surf,
                    "domain": domain,
                }
            )
            if len(out) >= target:
                return out
            break  # 1 clause per sentence for maximum diversity
    return out


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--snow", type=Path, default=Path("build/clean-corpora/snow_t15_t23.jsonl"))
    parser.add_argument("--aozora", type=Path, default=Path("build/clean-corpora/aozora_modern.jsonl"))
    parser.add_argument("--synth", type=Path, default=Path("build/clean-corpora/synthetic_llmjp37b.jsonl"))
    parser.add_argument("--existing", type=Path, default=Path("build/transformer/teacher_scores_llmjp37b_150k.jsonl"))
    parser.add_argument("--snow-target", type=int, default=14000)
    parser.add_argument("--aozora-target", type=int, default=10000)
    parser.add_argument("--synth-target", type=int, default=12000)
    parser.add_argument("--top-k", type=int, default=8)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--out", type=Path, default=Path("build/transformer/candidates_balanced_new.jsonl"))
    parser.add_argument("--seed", type=int, default=20270101)
    args = parser.parse_args()

    t0 = time.time()
    rng = random.Random(args.seed)
    _, banned_readings, banned_surfaces = load_exclusions()

    seen_keys: Set[Tuple[str, str]] = set()
    if args.existing.exists():
        with args.existing.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                seen_keys.add((rec["reading"], rec["context"][-24:]))
    print(f"Loaded {len(seen_keys):,} existing keys to deduplicate against", flush=True)

    vocab = load_surface_to_reading(ROOT / "assets/commonime-unidic.bin")
    snow_pairs = sample_pairs_from_jsonl(
        args.snow, args.snow_target, vocab, banned_readings, banned_surfaces, seen_keys, rng
    )
    aozora_pairs = sample_pairs_from_jsonl(
        args.aozora, args.aozora_target, vocab, banned_readings, banned_surfaces, seen_keys, rng
    )
    synth_pairs = sample_pairs_from_jsonl(
        args.synth, args.synth_target, vocab, banned_readings, banned_surfaces, seen_keys, rng
    )
    print(
        f"Sampled new clean pairs: SNOW={len(snow_pairs):,}, Aozora={len(aozora_pairs):,}, "
        f"Synthetic={len(synth_pairs):,} (total={len(snow_pairs)+len(aozora_pairs)+len(synth_pairs):,})",
        flush=True,
    )

    new_pairs = snow_pairs + aozora_pairs + synth_pairs
    rng.shuffle(new_pairs)

    t1 = time.time()
    exe_path = ROOT / "artifacts/x64/Release/CoreTests.exe"
    assets_dir = ROOT / "assets"
    chunk = (len(new_pairs) + args.workers - 1) // args.workers
    slices = [new_pairs[i : i + chunk] for i in range(0, len(new_pairs), chunk)]

    groups: List[dict] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [
            ex.submit(run_stage1_worker, idx, sl, args.top_k, exe_path, assets_dir)
            for idx, sl in enumerate(slices)
        ]
        for fut in concurrent.futures.as_completed(futs):
            groups.extend(fut.result())

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8") as f:
        for g in groups:
            g["split"] = "train"
            f.write(json.dumps(g, ensure_ascii=False) + "\n")

    print(
        f"Saved {len(groups):,} new balanced live-Stage-1 groups -> {args.out} "
        f"(stage1={time.time()-t1:.1f}s, total={time.time()-t0:.1f}s)",
        flush=True,
    )


if __name__ == "__main__":
    main()
