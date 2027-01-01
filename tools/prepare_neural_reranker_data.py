#!/usr/bin/env python3
"""Prepare CommonIME candidate lists for the neural reranker prototype."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import sys

from train_reranker import SOURCE_URL, collect_examples, sample_phrases


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus", type=Path)
    parser.add_argument("unidic", type=Path)
    parser.add_argument("dictionary", type=Path)
    parser.add_argument("language_model", type=Path)
    parser.add_argument("server", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--max-samples", type=int, default=20_000)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--beam-width", type=int, default=40)
    parser.add_argument("--hard-samples", type=int, default=0)
    parser.add_argument("--hard-sample-salt", default="neural-hard-negative-v1")
    parser.add_argument("--runtime-beam-width", type=int, default=32)
    parser.add_argument("--audit-exclusion-samples", type=int, default=2_000)
    parser.add_argument("--audit-sample-salt", default="reachability-audit-v1")
    parser.add_argument("--linear-model", type=Path)
    parser.add_argument("--neural-model", type=Path)
    return parser.parse_args()


def collect_examples_parallel(
    samples,
    dictionary,
    language_model,
    server,
    workers,
    beam_width=40,
    linear_model=None,
    neural_model=None,
):
    model_arguments = {}
    if linear_model is not None:
        model_arguments["linear_model"] = linear_model
    if neural_model is not None:
        model_arguments["neural_model"] = neural_model
    if workers <= 1 or len(samples) < workers * 20:
        return collect_examples(
            samples,
            dictionary,
            language_model,
            server,
            beam_width=beam_width,
            **model_arguments,
        )
    chunks = [samples[index::workers] for index in range(workers)]
    with ThreadPoolExecutor(max_workers=workers) as executor:
        results = list(
            executor.map(
                lambda chunk: collect_examples(
                    chunk,
                    dictionary,
                    language_model,
                    server,
                    beam_width=beam_width,
                    **model_arguments,
                ),
                chunks,
            )
        )
    by_pair = {
        (example.reading, example.expected, example.context): example
        for examples, _queried in results
        for example in examples
    }
    ordered = [
        by_pair[(reading, expected, context)]
        for _priority, reading, expected, context in samples
        if (reading, expected, context) in by_pair
    ]
    return ordered, sum(queried for _examples, queried in results)


def example_key(example):
    return example.reading, example.expected, example.context


def select_hard_training_examples(base_examples, hard_candidates, audit_pairs):
    """Keep independent runtime ranking mistakes as training-only examples."""
    excluded_keys = {example_key(example) for example in base_examples}
    selected = []
    for example in hard_candidates:
        key = example_key(example)
        if key in excluded_keys or (example.reading, example.expected) in audit_pairs:
            continue
        if not example.candidates or example.candidates[0].surface == example.expected:
            continue
        excluded_keys.add(key)
        selected.append(example)
    return selected


def choose_split(example, is_hard_negative):
    if is_hard_negative:
        return "training"
    residue = example.split_hash % 10
    return "development" if residue == 0 else "test" if residue == 5 else "training"


def main() -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = parse_args()
    if args.workers <= 0 or args.workers > 8:
        raise SystemExit("workers must be in the range 1-8")
    if args.beam_width < 1 or args.beam_width > 48:
        raise SystemExit("beam width must be in the range 1-48")
    if args.runtime_beam_width < 1 or args.runtime_beam_width > 48:
        raise SystemExit("runtime beam width must be in the range 1-48")
    if args.hard_samples < 0 or args.hard_samples > 20_000:
        raise SystemExit("hard samples must be in the range 0-20000")
    if args.audit_exclusion_samples < 0 or args.audit_exclusion_samples > 20_000:
        raise SystemExit("audit exclusion samples must be in the range 0-20000")
    if args.hard_samples and (args.linear_model is None or args.neural_model is None):
        raise SystemExit("hard sample mining requires --linear-model and --neural-model")
    required = (
        args.corpus,
        args.unidic / "sys.dic",
        args.dictionary,
        args.language_model,
        args.server,
    )
    model_inputs = (args.linear_model, args.neural_model) if args.hard_samples else ()
    missing = [
        str(path) for path in (*required, *model_inputs)
        if path is None or not path.exists()
    ]
    if missing:
        raise SystemExit("missing neural reranker input: " + ", ".join(missing))

    samples, sentence_count, phrase_count = sample_phrases(
        args.corpus, args.unidic, args.max_samples, include_context=True
    )
    base_examples, base_queried = collect_examples_parallel(
        samples,
        args.dictionary,
        args.language_model,
        args.server,
        args.workers,
        args.beam_width,
    )
    hard_examples = []
    hard_candidates = []
    hard_queried = 0
    hard_training_queried = 0
    hard_runtime_mistakes = []
    audit_pairs = set()
    if args.hard_samples:
        hard_samples, _hard_sentences, _hard_phrases = sample_phrases(
            args.corpus,
            args.unidic,
            args.hard_samples,
            args.hard_sample_salt,
            include_context=True,
        )
        hard_candidates, hard_queried = collect_examples_parallel(
            hard_samples,
            args.dictionary,
            args.language_model,
            args.server,
            args.workers,
            args.runtime_beam_width,
            args.linear_model,
            args.neural_model,
        )
        if args.audit_exclusion_samples:
            audit_samples, _audit_sentences, _audit_phrases = sample_phrases(
                args.corpus,
                args.unidic,
                args.audit_exclusion_samples,
                args.audit_sample_salt,
            )
            audit_pairs = {
                (reading, expected)
                for _priority, reading, expected in audit_samples
            }
        hard_runtime_mistakes = select_hard_training_examples(
            base_examples, hard_candidates, audit_pairs
        )
        hard_training_samples = [
            (index, example.reading, example.expected, example.context)
            for index, example in enumerate(hard_runtime_mistakes)
        ]
        hard_examples, hard_training_queried = collect_examples_parallel(
            hard_training_samples,
            args.dictionary,
            args.language_model,
            args.server,
            args.workers,
            args.beam_width,
        )
    examples = [*base_examples, *hard_examples]
    hard_keys = {example_key(example) for example in hard_examples}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    digest = hashlib.sha256()
    split_counts = {"training": 0, "development": 0, "test": 0}
    with args.output.open("wb") as output:
        for example in examples:
            is_hard_negative = example_key(example) in hard_keys
            split = choose_split(example, is_hard_negative)
            split_counts[split] += 1
            record = {
                "reading": example.reading,
                "expected": example.expected,
                "context": example.context,
                "split_hash": example.split_hash,
                "split": split,
                "hard_negative": is_hard_negative,
                "candidates": [
                    {
                        "surface": candidate.surface,
                        "base_score": candidate.base_score,
                        "features": candidate.features,
                        "structure": candidate.structure,
                    }
                    for candidate in example.candidates
                ],
            }
            encoded = (
                json.dumps(record, ensure_ascii=False, separators=(",", ":")) + "\n"
            ).encode("utf-8")
            output.write(encoded)
            digest.update(encoded)

    metadata = {
        "format": 2,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "source": "Tatoeba Japanese sentences detailed export",
        "source_url": SOURCE_URL,
        "source_license": "CC BY 2.0 FR; individual sentences may specify another license",
        "sentences_scanned": sentence_count,
        "phrases_seen": phrase_count,
        "samples_queried": base_queried + hard_queried + hard_training_queried,
        "base_samples_queried": base_queried,
        "hard_sample_salt": args.hard_sample_salt if args.hard_samples else None,
        "hard_samples_queried": hard_queried,
        "hard_oracle_examples": len(hard_candidates),
        "hard_runtime_mistakes": len(hard_runtime_mistakes),
        "hard_training_samples_queried": hard_training_queried,
        "hard_negative_examples": len(hard_examples),
        "audit_sample_salt": (
            args.audit_sample_salt
            if args.hard_samples and args.audit_exclusion_samples
            else None
        ),
        "audit_exclusion_pairs": len(audit_pairs),
        "candidate_server_workers": args.workers,
        "training_candidate_beam_width": args.beam_width,
        "hard_mining_runtime_beam_width": args.runtime_beam_width,
        "base_oracle_examples": len(base_examples),
        "oracle_examples": len(examples),
        "contextual_oracle_examples": sum(bool(example.context) for example in examples),
        "split_counts": split_counts,
        "bytes": args.output.stat().st_size,
        "sha256": digest.hexdigest().upper(),
    }
    if args.metadata:
        args.metadata.parent.mkdir(parents=True, exist_ok=True)
        args.metadata.write_text(
            json.dumps(metadata, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
    print(json.dumps(metadata, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
