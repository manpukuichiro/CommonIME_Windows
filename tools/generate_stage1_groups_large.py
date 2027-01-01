"""Generate ~150,000 leakage-free multi-domain candidate groups using live Stage-1 (linear + v7 neural).

Strictly license-clean corpora only:
- Existing training groups (build/transformer/teacher_scores_llmjp_full.jsonl)
- Japanese Wikipedia (CC BY-SA 4.0, build/wikipedia-corpus/*.jsonl.gz)
- Supplemental & Daily open corpora (CC BY 4.0 / Gov Standard License 2.0, third_party/*-corpus/)

Strict anti-leakage:
- Excludes all readings & reference surfaces from AJIMEE-Bench, Wikipedia benchmark,
  Tatoeba regression, supplemental heldout, and daily regression suites.
- Excludes all page IDs listed in third_party/wikipedia-benchmark/excluded_page_ids.txt.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import gzip
import json
import random
import subprocess
import time
from pathlib import Path
from typing import Dict, List, Set, Tuple

from prepare_multidomain_reranker_pairs import (
    CLAUSE_SPLIT_RE,
    load_surface_to_reading,
    surface_to_reading_dp,
)

ROOT = Path(__file__).resolve().parents[1]


def to_hex(s: str) -> str:
    return s.encode("utf-8").hex() if s else ""


def from_hex(h: str) -> str:
    return bytes.fromhex(h).decode("utf-8", errors="ignore") if h else ""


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
        with p.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                c = json.loads(line)
                r = c.get("reading", "")
                if r:
                    banned_readings.add(r)
                for ref in c.get("references", ()):
                    banned_surfaces.add(ref)
    return excluded_pages, banned_readings, banned_surfaces


def extract_clauses_48(sentence: str, prev_context: str, vocab: Dict[str, Tuple[str, int]]):
    """Yield (reading, context_48, surface) pairs for clauses + mid-clause continuations."""
    results = []
    pos = 0
    for match in CLAUSE_SPLIT_RE.finditer(sentence):
        end = match.start()
        if end > pos:
            clause = sentence[pos:end]
            ctx = (prev_context + sentence[:pos])[-48:]
            reading = surface_to_reading_dp(clause, vocab)
            if reading is not None:
                results.append((reading, ctx, clause))
                for p in ("の", "を", "に", "が", "は", "で", "と"):
                    idx = clause.find(p, 2)
                    if 2 <= idx <= len(clause) - 3:
                        tail = clause[idx + 1 :]
                        tail_read = surface_to_reading_dp(tail, vocab)
                        if tail_read is not None and 2 <= len(tail_read) <= 24:
                            results.append((tail_read, (ctx + clause[: idx + 1])[-48:], tail))
                        break
        pos = match.end()
    if pos < len(sentence):
        clause = sentence[pos:]
        ctx = (prev_context + sentence[:pos])[-48:]
        reading = surface_to_reading_dp(clause, vocab)
        if reading is not None:
            results.append((reading, ctx, clause))
    return results


def run_stage1_worker(
    worker_id: int,
    pairs: List[dict],
    top_k: int,
    exe_path: Path,
    assets_dir: Path,
) -> List[dict]:
    cmd = [
        str(exe_path),
        str(assets_dir / "commonime-unidic.bin"),
        str(assets_dir / "commonime-language-model.bin"),
        str(assets_dir / "commonime-reranker.bin"),
        str(assets_dir / "commonime-neural-reranker.bin"),
        "--reranker-server",
    ]
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
        encoding="utf-8",
    )
    assert proc.stdin is not None and proc.stdout is not None
    groups: List[dict] = []
    t_w = time.time()
    for idx, p in enumerate(pairs, 1):
        proc.stdin.write(f"{to_hex(p['reading'])}\t{to_hex(p['context'])}\t{max(12, top_k)}\n")
        proc.stdin.flush()
        resp = proc.stdout.readline()
        if not resp:
            break
        raw_items = [x for x in resp.rstrip("\r\n").split("\t") if x]
        surfaces: List[str] = []
        for item in raw_items:
            surf_hex = item.split(":", 1)[0]
            surf = from_hex(surf_hex)
            if surf and surf not in surfaces:
                surfaces.append(surf)
        expected = p["expected"]
        if len(surfaces) < 2:
            continue
        if expected in surfaces:
            gold_idx = surfaces.index(expected)
            if gold_idx < top_k:
                sel = surfaces[:top_k]
            else:
                sel = surfaces[: top_k - 1] + [expected]
        else:
            sel = surfaces[: top_k - 1] + [expected]
        gold_pos = sel.index(expected)
        n = len(sel)
        ranks = [float(n - 1 - i) for i in range(n)]
        mean_r = sum(ranks) / n
        std_r = (sum((r - mean_r) ** 2 for r in ranks) / n) ** 0.5
        z = [0.0] * n if std_r < 1e-6 else [(r - mean_r) / std_r for r in ranks]
        groups.append(
            {
                "domain": p["domain"],
                "reading": p["reading"],
                "context": p["context"],
                "gold": gold_pos,
                "surfaces": sel,
                "stage1_z": z,
            }
        )
        if idx % 5000 == 0 or idx == len(pairs):
            rate = idx / max(time.time() - t_w, 1e-6)
            print(f"  [worker {worker_id}] {idx:,}/{len(pairs):,} ({rate:.0f} q/s)", flush=True)
    proc.stdin.close()
    proc.wait(timeout=15)
    return groups


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--existing", type=Path, default=Path("build/transformer/teacher_scores_llmjp_full.jsonl"))
    parser.add_argument("--target-new", type=int, default=105000)
    parser.add_argument("--top-k", type=int, default=8)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--out", type=Path, default=Path("build/transformer/candidates_150k.jsonl"))
    parser.add_argument("--seed", type=int, default=20261231)
    args = parser.parse_args()

    t0 = time.time()
    excluded_pages, banned_readings, banned_surfaces = load_exclusions()
    print(
        f"Exclusions: {len(excluded_pages):,} wiki pages, "
        f"{len(banned_readings):,} eval readings, {len(banned_surfaces):,} eval surfaces",
        flush=True,
    )

    seen_keys: Set[Tuple[str, str]] = set()
    existing_groups: List[dict] = []
    if args.existing.exists():
        with args.existing.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                if rec["reading"] in banned_readings:
                    continue
                key = (rec["reading"], rec["context"][-24:])
                if key in seen_keys:
                    continue
                seen_keys.add(key)
                existing_groups.append(
                    {
                        "domain": rec.get("domain", "existing"),
                        "reading": rec["reading"],
                        "context": rec["context"],
                        "gold": int(rec["gold"]),
                        "surfaces": rec["surfaces"],
                        "stage1_z": rec.get("stage1_z", []),
                        "split": rec.get("split", "train"),
                    }
                )
    print(f"Kept {len(existing_groups):,} existing clean groups from {args.existing}", flush=True)

    vocab = load_surface_to_reading(ROOT / "assets/commonime-unidic.bin")
    print(f"Loaded {len(vocab):,} surface->reading entries in {time.time()-t0:.1f}s", flush=True)

    new_pairs: List[dict] = []

    def add_pair(reading: str, context: str, expected: str, domain: str) -> bool:
        if (
            reading in banned_readings
            or expected in banned_surfaces
            or len(reading) < 3
            or len(reading) > 36
        ):
            return False
        key = (reading, context[-24:])
        if key in seen_keys:
            return False
        seen_keys.add(key)
        new_pairs.append(
            {
                "reading": reading,
                "context": context[-48:],
                "expected": expected,
                "domain": domain,
            }
        )
        return True

    # 1. Supplemental & Daily open corpora (all clean train sentences)
    supp_n = 0
    for domain, path in (
        ("supplemental", ROOT / "third_party/supplemental-corpus/sentences.jsonl"),
        ("daily", ROOT / "third_party/daily-corpus/sentences.jsonl"),
    ):
        if not path.is_file():
            continue
        with path.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                if rec.get("split") != "train":
                    continue
                for reading, ctx, surf in extract_clauses_48(rec["text"], "", vocab):
                    if add_pair(reading, ctx, surf, domain):
                        supp_n += 1
    print(f"Extracted {supp_n:,} new Supplemental + Daily pairs", flush=True)

    # 2. Wikipedia (CC BY-SA 4.0) diverse stride across all 7 shards
    wiki_need = max(0, args.target_new - len(new_pairs))
    shard_paths = sorted((ROOT / "build/wikipedia-corpus").glob("*.jsonl.gz"))
    per_shard = wiki_need // max(1, len(shard_paths)) + 500
    wiki_n = 0
    for shard_path in shard_paths:
        shard_added = 0
        with gzip.open(shard_path, "rt", encoding="utf-8", errors="ignore") as f:
            for line_idx, line in enumerate(f):
                if line_idx % 5 != 0:
                    continue
                try:
                    article = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if article.get("pageid") in excluded_pages:
                    continue
                paragraphs = article.get("paragraphs", [])
                if not paragraphs:
                    continue
                para = paragraphs[line_idx % len(paragraphs)]
                prev_ctx = ""
                for sent in para[:4]:
                    extracted = extract_clauses_48(sent, prev_ctx, vocab)
                    prev_ctx = sent[-48:]
                    if not extracted:
                        continue
                    reading, ctx, surf = extracted[line_idx % len(extracted)]
                    if add_pair(reading, ctx, surf, "wikipedia"):
                        shard_added += 1
                        wiki_n += 1
                        if shard_added >= per_shard:
                            break
                if shard_added >= per_shard:
                    break
        print(f"  {shard_path.name}: +{shard_added:,} (total wiki={wiki_n:,})", flush=True)

    rng = random.Random(args.seed)
    rng.shuffle(new_pairs)
    if len(new_pairs) > args.target_new:
        new_pairs = new_pairs[: args.target_new]
    print(
        f"Running live Stage-1 (CoreTests --reranker-server x{args.workers}) on {len(new_pairs):,} new pairs...",
        flush=True,
    )

    t1 = time.time()
    exe_path = ROOT / "artifacts/x64/Release/CoreTests.exe"
    assets_dir = ROOT / "assets"
    chunk = (len(new_pairs) + args.workers - 1) // args.workers
    slices = [new_pairs[i : i + chunk] for i in range(0, len(new_pairs), chunk)]

    new_groups: List[dict] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [
            ex.submit(run_stage1_worker, idx, sl, args.top_k, exe_path, assets_dir)
            for idx, sl in enumerate(slices)
        ]
        for fut in concurrent.futures.as_completed(futs):
            new_groups.extend(fut.result())

    print(
        f"Generated {len(new_groups):,} live Stage-1 candidate groups in {time.time()-t1:.1f}s",
        flush=True,
    )

    # Combine existing + new; preserve existing dev split (~2,480 groups) so Dev metrics are comparable!
    all_groups = existing_groups + [{**g, "split": "train"} for g in new_groups]
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8") as f:
        for g in all_groups:
            f.write(json.dumps(g, ensure_ascii=False) + "\n")

    dev_n = sum(1 for g in all_groups if g.get("split") == "dev")
    print(
        f"Saved {len(all_groups):,} total groups ({len(all_groups)-dev_n:,} train / {dev_n:,} dev) "
        f"to {args.out} in {time.time()-t0:.1f}s",
        flush=True,
    )


if __name__ == "__main__":
    main()
