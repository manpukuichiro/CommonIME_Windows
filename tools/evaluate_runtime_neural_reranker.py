#!/usr/bin/env python3
"""Evaluate the native C++ neural reranker on the fixed test split."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys
import time


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("data", type=Path)
    parser.add_argument("dictionary", type=Path)
    parser.add_argument("language_model", type=Path)
    parser.add_argument("linear_model", type=Path)
    parser.add_argument("neural_model", type=Path)
    parser.add_argument("server", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--workers", type=int, default=4)
    return parser.parse_args()


def evaluate_chunk(examples, command):
    process = subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="ascii",
    )
    assert process.stdin is not None and process.stdout is not None
    correct = 0
    mismatches = []
    try:
        for reading, expected, context in examples:
            request = reading.encode("utf-8").hex().upper()
            if context:
                request += "\t" + context.encode("utf-8").hex().upper()
            process.stdin.write(request + "\n")
            process.stdin.flush()
            line = process.stdout.readline().rstrip("\n")
            first = line.split("\t", 1)[0] if line else ""
            surface_hex = first.split(":", 1)[0] if first else ""
            actual = bytes.fromhex(surface_hex).decode("utf-8") if surface_hex else ""
            if actual == expected:
                correct += 1
            elif len(mismatches) < 12:
                mismatches.append(
                    {
                        "reading": reading,
                        "context": context,
                        "expected": expected,
                        "actual": actual,
                    }
                )
    finally:
        process.stdin.close()
        return_code = process.wait(timeout=30)
        if return_code != 0:
            stderr = process.stderr.read() if process.stderr is not None else ""
            raise RuntimeError(f"native reranker server failed ({return_code}): {stderr}")
    return correct, mismatches


def main() -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = parse_args()
    if args.workers <= 0 or args.workers > 8:
        raise SystemExit("workers must be in the range 1-8")
    examples = []
    with args.data.open("r", encoding="utf-8") as source:
        for line in source:
            record = json.loads(line)
            if record["split"] == "test":
                examples.append(
                    (record["reading"], record["expected"], record.get("context", ""))
                )
    if not examples:
        raise SystemExit("no test examples")

    command = [
        str(args.server.resolve()),
        str(args.dictionary.resolve()),
        str(args.language_model.resolve()),
        str(args.linear_model.resolve()),
        str(args.neural_model.resolve()),
        "--reranker-server",
    ]
    started = time.perf_counter()
    chunks = [examples[index::args.workers] for index in range(args.workers)]
    with ThreadPoolExecutor(max_workers=args.workers) as executor:
        chunk_results = list(executor.map(lambda chunk: evaluate_chunk(chunk, command), chunks))
    correct = sum(result[0] for result in chunk_results)
    mismatches = [
        mismatch
        for _correct, chunk_mismatches in chunk_results
        for mismatch in chunk_mismatches
    ][:12]

    accuracy = correct / len(examples)
    elapsed = time.perf_counter() - started
    result = {
        "cpp_evaluated_utc": datetime.now(timezone.utc).isoformat(),
        "cpp_test_examples": len(examples),
        "cpp_test_correct": correct,
        "cpp_test_accuracy": accuracy,
        "cpp_total_evaluation_seconds": elapsed,
        "cpp_evaluation_workers": args.workers,
        "cpp_sample_mismatches": mismatches,
    }
    if args.metadata:
        metadata = json.loads(args.metadata.read_text(encoding="utf-8"))
        expected = float(metadata["quantized_test_accuracy"])
        if abs(accuracy - expected) > 1e-12:
            result["python_cpp_accuracy_mismatch"] = accuracy - expected
        metadata.update(result)
        args.metadata.write_text(
            json.dumps(metadata, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
    print(json.dumps(result, ensure_ascii=False))
    return 1 if "python_cpp_accuracy_mismatch" in result else 0


if __name__ == "__main__":
    raise SystemExit(main())
