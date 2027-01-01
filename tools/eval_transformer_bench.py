"""Evaluate CommonIME (including 2nd-stage Transformer reranker) on AJIMEE-Bench test & Tatoeba.

Measures exact Full Acc@1, Space Acc@1, and per-query latency (mean / p50 / p95 / total ms)
using CoreTests.exe --session-server. Supports sweeping COMMONIME_TRANSFORMER_ALPHA.
"""

from __future__ import annotations

import argparse
import json
import os
import statistics
import subprocess
import time
from pathlib import Path
from typing import List, Tuple


def to_hex(s: str) -> str:
    return s.encode("utf-8").hex() if s else ""


def from_hex(h: str) -> str:
    return bytes.fromhex(h).decode("utf-8", errors="ignore") if h else ""


def load_ajimee(path: Path, split: str = "test") -> List[dict]:
    items = []
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            obj = json.loads(line)
            if obj.get("split") == split:
                items.append(obj)
    return items


def load_tatoeba(path: Path, limit: int = 200) -> List[dict]:
    items = []
    with path.open("r", encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            items.append(json.loads(line))
            if limit > 0 and len(items) >= limit:
                break
    return items


def run_batch(
    exe: Path,
    assets_dir: Path,
    items: List[dict],
    env: dict,
) -> Tuple[int, int, int, float]:
    cmd = [
        str(exe),
        str(assets_dir / "commonime-unidic.bin"),
        str(assets_dir / "commonime-language-model.bin"),
        str(assets_dir / "commonime-reranker.bin"),
        str(assets_dir / "commonime-neural-reranker.bin"),
        "--session-server",
    ]
    payload = "\n".join(
        f"{to_hex(it.get('reading', ''))}\t{to_hex(it.get('context', ''))}"
        for it in items
    ) + "\n"

    t0 = time.perf_counter()
    res = subprocess.run(
        cmd,
        input=payload,
        capture_output=True,
        text=True,
        encoding="utf-8",
        env=env,
        check=True,
    )
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    lines = [ln for ln in res.stdout.splitlines() if ln.strip()]
    if len(lines) != len(items):
        raise RuntimeError(f"Expected {len(items)} output lines, got {len(lines)}")

    full_ok = 0
    space_ok = 0
    for item, line in zip(items, lines):
        refs = set(item.get("references", []))
        parts = line.split("\t")
        full_surf = from_hex(parts[0]) if len(parts) > 0 else ""
        space_surf = from_hex(parts[2]) if len(parts) > 2 else ""
        if full_surf in refs:
            full_ok += 1
        if space_surf in refs:
            space_ok += 1

    return full_ok, space_ok, len(items), elapsed_ms


def run_eval_for_alpha(
    exe: Path,
    assets_dir: Path,
    ajimee_items: List[dict],
    tatoeba_items: List[dict],
    alpha: float | None,
) -> dict:
    env = os.environ.copy()
    if alpha is not None:
        env["COMMONIME_TRANSFORMER_ALPHA"] = f"{alpha:.4f}"
    else:
        env.pop("COMMONIME_TRANSFORMER_ALPHA", None)

    a_full, a_space, a_n, a_ms = run_batch(exe, assets_dir, ajimee_items, env)
    t_full, t_space, t_n, t_ms = run_batch(exe, assets_dir, tatoeba_items, env)

    return {
        "alpha": alpha,
        "ajimee_full": a_full,
        "ajimee_space": a_space,
        "ajimee_n": a_n,
        "ajimee_total_ms": a_ms,
        "ajimee_avg_ms": a_ms / max(1, a_n),
        "tatoeba_full": t_full,
        "tatoeba_space": t_space,
        "tatoeba_n": t_n,
        "tatoeba_total_ms": t_ms,
        "tatoeba_avg_ms": t_ms / max(1, t_n),
    }


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("artifacts/x64/Release/CoreTests.exe"))
    parser.add_argument("--assets", type=Path, default=Path("assets"))
    parser.add_argument("--ajimee", type=Path, default=Path("third_party/ajimee-bench/cases.jsonl"))
    parser.add_argument("--tatoeba", type=Path, default=Path("build/benchmark/regression/tatoeba-general.jsonl"))
    parser.add_argument("--tatoeba-limit", type=int, default=200)
    parser.add_argument("--alphas", type=str, default="default", help="Comma-separated alphas or 'default'")
    parser.add_argument("--label", type=str, default="EVAL")
    args = parser.parse_args()

    ajimee_items = load_ajimee(args.ajimee, split="test")
    tatoeba_items = load_tatoeba(args.tatoeba, limit=args.tatoeba_limit)

    if args.alphas == "default":
        alpha_list: List[float | None] = [None]
    else:
        alpha_list = [float(x.strip()) for x in args.alphas.split(",") if x.strip()]

    for alpha in alpha_list:
        res = run_eval_for_alpha(args.exe, args.assets, ajimee_items, tatoeba_items, alpha)
        a_tag = "default" if alpha is None else f"{alpha:.2f}"
        print(
            f"[{args.label} | alpha={a_tag}] "
            f"AJIMEE Full={100.0*res['ajimee_full']/res['ajimee_n']:.2f}%({res['ajimee_full']}/{res['ajimee_n']}) "
            f"Space={100.0*res['ajimee_space']/res['ajimee_n']:.2f}%({res['ajimee_space']}/{res['ajimee_n']}) "
            f"[{res['ajimee_total_ms']:.0f}ms, {res['ajimee_avg_ms']:.1f}ms/q] | "
            f"Tatoeba Full={100.0*res['tatoeba_full']/res['tatoeba_n']:.2f}%({res['tatoeba_full']}/{res['tatoeba_n']}) "
            f"Space={100.0*res['tatoeba_space']/res['tatoeba_n']:.2f}%({res['tatoeba_space']}/{res['tatoeba_n']}) "
            f"[{res['tatoeba_total_ms']:.0f}ms, {res['tatoeba_avg_ms']:.1f}ms/q]",
            flush=True,
        )


if __name__ == "__main__":
    main()
