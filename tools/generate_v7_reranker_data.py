#!/usr/bin/env python3
"""Generate multi-domain Top-24 candidate groups for Neural Reranker v7 training."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]


def worker_run(args_tuple):
    server_cmd, items = args_tuple
    proc = subprocess.Popen(
        server_cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="ascii",
    )
    out_lines = []
    reached = 0
    linear_top1 = 0
    total = 0
    try:
        for item in items:
            reading = item["reading"]
            context = item.get("context", "")
            expected = item["expected"]
            domain = item.get("domain", "unknown")
            split = item.get("split", "train")
            r_hex = reading.encode("utf-8").hex().upper()
            c_hex = context.encode("utf-8").hex().upper()
            e_hex = expected.encode("utf-8").hex().upper()
            proc.stdin.write(f"{r_hex}\t{c_hex}\t24\n")
            proc.stdin.flush()
            resp = proc.stdout.readline()
            if not resp:
                raise RuntimeError(f"server exited: {proc.stderr.read()}")
            resp = resp.rstrip("\n")
            if not resp:
                continue
            total += 1
            tokens = resp.split("\t")
            # Keep only the ordinary candidates (<= 24) that ApplyNeuralReranker
            # actually sees at runtime, excluding appended orthographic variants
            # (which copy an earlier candidate's exact features and structure).
            found_idx = -1
            cleaned = []
            seen_feat_struct = set()
            for tok in tokens:
                if len(cleaned) >= 24:
                    break
                parts = tok.split(":")
                if len(parts) < 4:
                    continue
                surf_hex = parts[0].upper()
                feats = parts[2]
                struct_hex = parts[3].upper()
                sig = (feats, struct_hex)
                if sig in seen_feat_struct:
                    # Appended orthographic variant (copied features & structure)
                    continue
                seen_feat_struct.add(sig)
                if surf_hex == e_hex and found_idx < 0:
                    found_idx = len(cleaned)
                cleaned.append(f"{surf_hex}:{feats}:{struct_hex}")
            if len(cleaned) < 2 and split != "regression":
                continue
            if found_idx < 0:
                continue
            reached += 1
            if found_idx == 0:
                linear_top1 += 1
            out_lines.append(
                f"{split}\t{domain}\t{r_hex}\t{c_hex}\t{found_idx}\t" + "\t".join(cleaned)
            )
    finally:
        proc.stdin.close()
        rc = proc.wait(timeout=30)
        if rc != 0:
            raise RuntimeError(f"server failed ({rc}): {proc.stderr.read()}")
    return out_lines, total, reached, linear_top1


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pairs", type=Path, default=ROOT / "build/rerank/multidomain-pairs.jsonl")
    parser.add_argument("--regressions", type=Path, default=ROOT / "tools/neural_reranker_regressions.json")
    parser.add_argument("--output", type=Path, default=ROOT / "build/rerank/v7-candidates.tsv")
    parser.add_argument("--server", type=Path, default=ROOT / "artifacts/x64/Release/CoreTests.exe")
    parser.add_argument("--dictionary", type=Path, default=ROOT / "assets/commonime-unidic.bin")
    parser.add_argument("--language-model", type=Path, required=True)
    parser.add_argument("--linear", type=Path, default=ROOT / "assets/commonime-reranker.bin")
    parser.add_argument("--workers", type=int, default=8)
    args = parser.parse_args()

    items = []
    with args.pairs.open("r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            items.append(json.loads(line))

    if args.regressions.exists():
        regs = json.loads(args.regressions.read_text(encoding="utf-8"))
        for r in regs:
            items.append({
                "reading": r["reading"],
                "context": r.get("context", ""),
                "expected": r["expected"],
                "domain": "regression",
                "split": "regression",
            })
        items.append({
            "reading": "ひだか",
            "context": "",
            "expected": "日高",
            "domain": "regression",
            "split": "regression",
        })

    server_cmd = [
        str(args.server.resolve()),
        str(args.dictionary.resolve()),
        str(args.language_model.resolve()),
        str(args.linear.resolve()),
        "--reranker-server",
    ]
    workers = max(1, min(args.workers, len(items)))
    chunks = [items[i::workers] for i in range(workers)]
    started = time.perf_counter()
    print(f"Generating candidates for {len(items)} pairs across {workers} workers...", flush=True)

    all_lines = []
    total = reached = linear_top1 = 0
    with ThreadPoolExecutor(max_workers=workers) as pool:
        for lines, t, r, l1 in pool.map(worker_run, [(server_cmd, ch) for ch in chunks]):
            all_lines.extend(lines)
            total += t
            reached += r
            linear_top1 += l1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", encoding="utf-8", newline="\n") as out:
        for line in all_lines:
            out.write(line + "\n")

    elapsed = time.perf_counter() - started
    print(
        f"Done in {elapsed:.1f}s: processed={total}, reachable={reached} ({reached/max(1,total)*100:.2f}%), "
        f"linear_top1_of_reachable={linear_top1} ({linear_top1/max(1,reached)*100:.2f}%), wrote={args.output}",
        flush=True,
    )


if __name__ == "__main__":
    main()
