#!/usr/bin/env python3
"""Measure how often a reference surface is reachable in CommonIME's final N-best."""

from __future__ import annotations

import argparse
from collections import defaultdict
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import time

from train_reranker import (
    FEATURE_NAMES,
    MAGIC,
    VERSION,
    WEIGHT_SCALE,
    parse_candidates,
    sample_phrases,
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus", type=Path)
    parser.add_argument("unidic", type=Path)
    parser.add_argument("dictionary", type=Path)
    parser.add_argument("language_model", type=Path)
    parser.add_argument("reranker", type=Path)
    parser.add_argument("server", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--misses", type=Path)
    parser.add_argument("--max-samples", type=int, default=2_000)
    parser.add_argument("--sample-salt", default="reachability-audit-v1")
    parser.add_argument("--candidate-limits", default="24,32,48")
    parser.add_argument("--beam-width", type=int, default=0)
    parser.add_argument("--neural-reranker", type=Path)
    return parser.parse_args()


def load_weights(path: Path) -> list[float]:
    data = path.read_bytes()
    header_size = struct.calcsize("<8sII")
    if len(data) != header_size + 2 * len(FEATURE_NAMES):
        raise ValueError("invalid reranker size")
    magic, version, feature_count = struct.unpack_from("<8sII", data)
    if magic != MAGIC or version != VERSION or feature_count != len(FEATURE_NAMES):
        raise ValueError("invalid reranker header")
    values = struct.unpack_from("<" + "h" * feature_count, data, header_size)
    return [value / WEIGHT_SCALE for value in values]


def length_bucket(length: int) -> str:
    if length <= 5:
        return "03-05"
    if length <= 8:
        return "06-08"
    if length <= 12:
        return "09-12"
    if length <= 18:
        return "13-18"
    return "19-24"


def ratio(numerator: int, denominator: int) -> float:
    return numerator / denominator if denominator else 0.0


def parse_candidate_limits(value: str) -> tuple[int, ...]:
    try:
        limits = tuple(sorted({int(item) for item in value.split(",")}))
    except ValueError as error:
        raise SystemExit("candidate limits must be comma-separated integers") from error
    if not limits or limits[0] <= 0 or limits[-1] > 48:
        raise SystemExit("candidate limits must be in the range 1-48")
    return limits


def start_server(args):
    command = [
        str(args.server.resolve()),
        str(args.dictionary.resolve()),
        str(args.language_model.resolve()),
        str(args.reranker.resolve()),
    ]
    if args.neural_reranker:
        command.append(str(args.neural_reranker.resolve()))
    command.append("--reranker-server")
    return subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="ascii",
    )


def main() -> int:
    args = parse_args()
    load_weights(args.reranker)
    candidate_limits = parse_candidate_limits(args.candidate_limits)
    if args.beam_width < 0 or args.beam_width > 48:
        raise SystemExit("beam width must be 0 or in the range 1-48")
    if args.neural_reranker and not args.neural_reranker.exists():
        raise SystemExit(f"neural reranker not found: {args.neural_reranker}")
    samples, sentence_count, phrase_count = sample_phrases(
        args.corpus, args.unidic, args.max_samples, args.sample_salt
    )
    processes = {limit: start_server(args) for limit in candidate_limits}
    for process in processes.values():
        assert process.stdin is not None and process.stdout is not None

    metrics = {
        limit: {
            "reached": 0,
            "top1": 0,
            "rank_total": 0,
            "within_two": 0,
            "within_three": 0,
            "candidate_total": 0,
            "buckets": defaultdict(lambda: {"samples": 0, "reached": 0, "top1": 0}),
        }
        for limit in candidate_limits
    }
    misses = []
    started = time.perf_counter()
    try:
        for _priority, reading, expected in samples:
            reading_hex = reading.encode("utf-8").hex().upper()
            for limit, process in processes.items():
                request = f"{reading_hex}\t\t{limit}"
                if args.beam_width:
                    request += f"\t{args.beam_width}"
                process.stdin.write(request + "\n")
                process.stdin.flush()
            results = {
                limit: parse_candidates(process.stdout.readline())
                for limit, process in processes.items()
            }
            for limit, candidates in results.items():
                values = metrics[limit]
                values["candidate_total"] += len(candidates)
                bucket = values["buckets"][length_bucket(len(reading))]
                bucket["samples"] += 1
                rank = next(
                    (
                        index
                        for index, candidate in enumerate(candidates, 1)
                        if candidate.surface == expected
                    ),
                    None,
                )
                if rank is not None:
                    values["reached"] += 1
                    values["top1"] += rank == 1
                    values["rank_total"] += rank
                    values["within_two"] += rank <= 2
                    values["within_three"] += rank <= 3
                    bucket["reached"] += 1
                    bucket["top1"] += rank == 1
            largest_candidates = results[candidate_limits[-1]]
            if not any(candidate.surface == expected for candidate in largest_candidates):
                misses.append(
                    {
                        "reading": reading,
                        "expected": expected,
                        "candidate_count": len(largest_candidates),
                        "top_candidates": [item.surface for item in largest_candidates[:5]],
                    }
                )
    finally:
        failures = []
        for limit, process in processes.items():
            process.stdin.close()
            return_code = process.wait(timeout=30)
            if return_code != 0:
                stderr = process.stderr.read() if process.stderr is not None else ""
                failures.append(f"limit {limit}: server failed ({return_code}): {stderr}")
        if failures:
            raise RuntimeError("; ".join(failures))

    queried = len(samples)
    elapsed = time.perf_counter() - started
    limit_reports = {}
    previous_reached = None
    for limit in candidate_limits:
        values = metrics[limit]
        bucket_report = {}
        for name in sorted(values["buckets"]):
            bucket = values["buckets"][name]
            bucket_report[name] = {
                **bucket,
                "reachability": ratio(bucket["reached"], bucket["samples"]),
                "top1_all": ratio(bucket["top1"], bucket["samples"]),
            }
        limit_reports[str(limit)] = {
            "ordinary_candidate_limit": limit,
            "reached": values["reached"],
            "missed": queried - values["reached"],
            "reachability": ratio(values["reached"], queried),
            "incremental_reached": (
                0 if previous_reached is None else values["reached"] - previous_reached
            ),
            "top1_all": ratio(values["top1"], queried),
            "average_space_presses_when_reached": ratio(
                values["rank_total"], values["reached"]
            ),
            "within_two_spaces_all": ratio(values["within_two"], queried),
            "within_three_spaces_all": ratio(values["within_three"], queried),
            "expected_space_presses_with_miss_penalty": ratio(
                values["rank_total"]
                + (queried - values["reached"]) * (limit + 1),
                queried,
            ),
            "average_returned_candidate_count": ratio(
                values["candidate_total"], queried
            ),
            "by_reading_length": bucket_report,
        }
        previous_reached = values["reached"]
    default_report = limit_reports[str(candidate_limits[0])]
    report = {
        "format": 2,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "definition": (
            "reference surface appears in runtime-ordered Convert candidates for each "
            "ordinary candidate limit; appended single-kanji candidates are unchanged"
        ),
        "candidate_selection": (
            "installed neural reranker when supplied, otherwise installed linear reranker; "
            "runtime diversity and fallback handling are applied independently per limit"
        ),
        "sample_salt": args.sample_salt,
        "sentences_scanned": sentence_count,
        "phrases_seen": phrase_count,
        "samples": queried,
        "short_reading_beam_width": args.beam_width or 32,
        "candidate_limits": limit_reports,
        "default_limit_reachability": default_report["reachability"],
        "elapsed_seconds": elapsed,
        "average_parallel_query_ms": ratio(elapsed * 1000.0, queried),
        "dictionary_sha256": hashlib.sha256(args.dictionary.read_bytes()).hexdigest().upper(),
        "language_model_sha256": hashlib.sha256(args.language_model.read_bytes()).hexdigest().upper(),
        "reranker_sha256": hashlib.sha256(args.reranker.read_bytes()).hexdigest().upper(),
        "neural_reranker_sha256": (
            hashlib.sha256(args.neural_reranker.read_bytes()).hexdigest().upper()
            if args.neural_reranker
            else None
        ),
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(
        json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    if args.misses:
        args.misses.parent.mkdir(parents=True, exist_ok=True)
        args.misses.write_text(
            "".join(json.dumps(item, ensure_ascii=False) + "\n" for item in misses),
            encoding="utf-8",
        )
    print(json.dumps(report, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
