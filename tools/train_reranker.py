#!/usr/bin/env python3
"""Train CommonIME's tiny constrained linear reranker from Tatoeba sentences."""

from __future__ import annotations

import argparse
import bz2
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import heapq
import json
from pathlib import Path
import struct
import subprocess
import unicodedata


MAGIC = b"CIRANK01"
VERSION = 1
FEATURE_NAMES = (
    "word_cost",
    "connection_cost",
    "grammar_cost",
    "language_model_cost",
    "semantic_cost",
    "structure_cost",
)
WEIGHT_SCALE = 256
SOURCE_URL = (
    "https://downloads.tatoeba.org/exports/per_language/jpn/"
    "jpn_sentences_detailed.tsv.bz2"
)


@dataclass(frozen=True)
class Candidate:
    surface: str
    base_score: int
    features: tuple[int, ...]
    structure: str = ""


@dataclass(frozen=True)
class Example:
    expected: str
    candidates: tuple[Candidate, ...]
    split_hash: int
    reading: str = ""
    context: str = ""


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus", type=Path, nargs="?")
    parser.add_argument("unidic", type=Path, nargs="?")
    parser.add_argument("dictionary", type=Path, nargs="?")
    parser.add_argument("language_model", type=Path, nargs="?")
    parser.add_argument("server", type=Path, nargs="?")
    parser.add_argument("output", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--max-samples", type=int, default=4_000)
    parser.add_argument("--epochs", type=int, default=10)
    parser.add_argument("--neutral", action="store_true")
    return parser.parse_args()


def open_text(path: Path):
    if path.suffix == ".bz2":
        return bz2.open(path, "rt", encoding="utf-8", errors="strict")
    return path.open("r", encoding="utf-8", errors="strict")


def katakana_to_hiragana(text: str) -> str:
    output = []
    for character in unicodedata.normalize("NFKC", text):
        code = ord(character)
        output.append(chr(code - 0x60) if 0x30A1 <= code <= 0x30F6 else character)
    return "".join(output)


def is_boundary(surface: str) -> bool:
    return bool(surface) and all(
        unicodedata.category(character).startswith(("P", "S", "Z"))
        for character in surface
    )


def is_valid_reading(reading: str) -> bool:
    return 3 <= len(reading) <= 24 and all(
        character == "ー" or 0x3041 <= ord(character) <= 0x3096
        for character in reading
    )


def sample_phrases(
    corpus: Path,
    unidic: Path,
    limit: int,
    salt: str = "",
    include_context: bool = False,
):
    try:
        import fugashi
    except ImportError as error:
        raise SystemExit(
            "fugashi is required for training: "
            "python -m pip install --target build/python-packages fugashi"
        ) from error

    tagger = fugashi.Tagger(f'-r nul -d "{unidic.resolve()}"')
    reservoir: list[tuple] = []
    seen_pairs: set[tuple[str, ...]] = set()
    sentences = 0
    phrases = 0
    with open_text(corpus) as source:
        for line in source:
            fields = line.rstrip("\n").split("\t")
            if len(fields) < 3 or fields[1] != "jpn":
                continue
            sentence = unicodedata.normalize("NFKC", fields[2])
            if not sentence or len(sentence) > 160:
                continue
            sentences += 1
            chunks: list[list[tuple[str, str, str]]] = [[]]
            for node in tagger(sentence):
                surface = unicodedata.normalize("NFKC", node.surface)
                if is_boundary(surface):
                    if chunks[-1]:
                        chunks.append([])
                    continue
                kana = getattr(node.feature, "kana", None)
                if not kana:
                    kana = getattr(node.feature, "pron", None)
                reading = katakana_to_hiragana(kana or surface)
                if not surface or not is_valid_reading(reading) and len(reading) != 1:
                    if chunks[-1]:
                        chunks.append([])
                    continue
                chunks[-1].append((surface, reading, getattr(node.feature, "pos1", "")))

            for chunk_index, chunk in enumerate(chunks):
                if len(chunk) < 2:
                    continue
                # One deterministic 2-6 token phrase per start position. This covers
                # sentence context without flooding the trainer with near duplicates.
                for start in range(len(chunk) - 1):
                    if chunk[start][2] in {"助詞", "助動詞", "接尾辞"}:
                        continue
                    available = min(6, len(chunk) - start)
                    minimum_width = 1 if include_context and start > 0 else 2
                    if available < minimum_width:
                        continue
                    selector = hashlib.sha256(
                        f"{salt}:{sentences}:{chunk_index}:{start}".encode("utf-8")
                    ).digest()[0]
                    width = minimum_width + selector % (available - minimum_width + 1)
                    phrase = chunk[start:start + width]
                    surface = "".join(item[0] for item in phrase)
                    reading = "".join(item[1] for item in phrase)
                    context = "".join(item[0] for item in chunk[:start])[-16:]
                    reading_is_valid = is_valid_reading(reading) or (
                        include_context
                        and context
                        and 1 <= len(reading) <= 24
                        and all(
                            character == "ー" or 0x3041 <= ord(character) <= 0x3096
                            for character in reading
                        )
                    )
                    if not reading_is_valid or surface == reading:
                        continue
                    pair = (reading, surface, context) if include_context else (reading, surface)
                    if pair in seen_pairs:
                        continue
                    seen_pairs.add(pair)
                    phrases += 1
                    digest_key = salt + "\0" + reading + "\0" + surface
                    if include_context:
                        digest_key += "\0" + context
                    digest = hashlib.sha256(digest_key.encode("utf-8")).digest()
                    priority = int.from_bytes(digest[:8], "big")
                    item = (-priority, reading, surface, context) if include_context else (
                        -priority,
                        reading,
                        surface,
                    )
                    if len(reservoir) < limit:
                        heapq.heappush(reservoir, item)
                    elif item > reservoir[0]:
                        heapq.heapreplace(reservoir, item)
    if include_context:
        samples = [
            (-priority, reading, surface, context)
            for priority, reading, surface, context in reservoir
        ]
    else:
        samples = [
            (-priority, reading, surface)
            for priority, reading, surface in reservoir
        ]
    samples.sort()
    return samples, sentences, phrases


def parse_candidates(line: str) -> tuple[Candidate, ...]:
    candidates = []
    for encoded in line.rstrip("\n").split("\t"):
        if not encoded:
            continue
        fields = encoded.split(":")
        if len(fields) not in (3, 4):
            raise ValueError("reranker server returned an incompatible candidate")
        surface_hex, score, feature_text = fields[:3]
        structure = (
            bytes.fromhex(fields[3]).decode("utf-8") if len(fields) == 4 else ""
        )
        features = tuple(int(value) for value in feature_text.split(","))
        if len(features) != len(FEATURE_NAMES):
            raise ValueError("reranker server returned an incompatible feature vector")
        candidates.append(
            Candidate(
                bytes.fromhex(surface_hex).decode("utf-8"),
                int(score),
                features,
                structure,
            )
        )
    return tuple(candidates)


def collect_examples(
    samples,
    dictionary: Path,
    language_model: Path,
    server: Path,
    maximum_candidates: int = 24,
    beam_width: int = 0,
    linear_model: Path | None = None,
    neural_model: Path | None = None,
):
    if neural_model is not None and linear_model is None:
        raise ValueError("neural_model requires linear_model")
    command = [
        str(server.resolve()),
        str(dictionary.resolve()),
        str(language_model.resolve()),
    ]
    if linear_model is not None:
        command.append(str(linear_model.resolve()))
    if neural_model is not None:
        command.append(str(neural_model.resolve()))
    command.append("--reranker-server")
    process = subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="ascii",
    )
    assert process.stdin is not None and process.stdout is not None
    examples = []
    queried = 0
    try:
        for sample in samples:
            _priority, reading, expected = sample[:3]
            has_context_field = len(sample) >= 4
            context = sample[3] if has_context_field else ""
            request = reading.encode("utf-8").hex().upper()
            if context or maximum_candidates != 24 or beam_width:
                request += "\t" + context.encode("utf-8").hex().upper()
            if maximum_candidates != 24 or beam_width:
                request += f"\t{maximum_candidates}"
            if beam_width:
                request += f"\t{beam_width}"
            process.stdin.write(request + "\n")
            process.stdin.flush()
            candidates = parse_candidates(process.stdout.readline())[:maximum_candidates]
            queried += 1
            if len(candidates) < 2 or not any(
                candidate.surface == expected for candidate in candidates
            ):
                continue
            split_key = reading + "\0" + expected
            if has_context_field:
                split_key += "\0" + context
            split_hash = int.from_bytes(
                hashlib.sha256(split_key.encode("utf-8")).digest()[:8],
                "big",
            )
            examples.append(Example(expected, candidates, split_hash, reading, context))
    finally:
        process.stdin.close()
        return_code = process.wait(timeout=30)
        if return_code != 0:
            stderr = process.stderr.read() if process.stderr is not None else ""
            raise RuntimeError(f"reranker server failed ({return_code}): {stderr}")
    return examples, queried


def score(candidate: Candidate, weights: list[float]) -> float:
    return sum(weight * value for weight, value in zip(weights, candidate.features))


def accuracy(examples: list[Example], weights: list[float]) -> float:
    if not examples:
        return 0.0
    correct = 0
    for example in examples:
        predicted = min(
            example.candidates,
            key=lambda candidate: (score(candidate, weights), candidate.surface),
        )
        correct += predicted.surface == example.expected
    return correct / len(examples)


def train(examples: list[Example], epochs: int) -> list[float]:
    weights = [1.0] * len(FEATURE_NAMES)
    for epoch in range(epochs):
        learning_rate = 0.035 / (1.0 + epoch * 0.35)
        ordered = sorted(examples, key=lambda item: item.split_hash ^ (epoch * 0x9E3779B9))
        for example in ordered:
            gold = next(
                candidate for candidate in example.candidates
                if candidate.surface == example.expected
            )
            negative = min(
                (candidate for candidate in example.candidates
                 if candidate.surface != example.expected),
                key=lambda candidate: score(candidate, weights),
            )
            # Costs are roughly in the tens of thousands. Normalize the update,
            # and keep every family near its hand-tuned value to prevent drift.
            violation = 0.05 + (score(gold, weights) - score(negative, weights)) / 10_000
            if violation <= 0:
                continue
            for index in range(len(weights)):
                delta = (negative.features[index] - gold.features[index]) / 10_000
                weights[index] += learning_rate * delta
                weights[index] = min(1.15, max(0.85, weights[index]))
    return weights


def write_model(path: Path, weights: list[float]) -> tuple[list[int], bytes]:
    quantized = [round(value * WEIGHT_SCALE) for value in weights]
    data = struct.pack(
        "<8sII" + "h" * len(quantized),
        MAGIC,
        VERSION,
        len(quantized),
        *quantized,
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return quantized, data


def main() -> int:
    args = parse_args()
    if args.neutral:
        weights = [1.0] * len(FEATURE_NAMES)
        examples = []
        validation = []
        samples = queried = sentence_count = phrase_count = 0
        baseline = reranked = 0.0
    else:
        required = {
            "corpus": args.corpus,
            "unidic": args.unidic,
            "dictionary": args.dictionary,
            "language model": args.language_model,
            "server": args.server,
        }
        missing = [name for name, path in required.items() if path is None or not path.exists()]
        if missing:
            raise SystemExit("missing training inputs: " + ", ".join(missing))
        samples, sentence_count, phrase_count = sample_phrases(
            args.corpus, args.unidic, args.max_samples
        )
        examples, queried = collect_examples(
            samples, args.dictionary, args.language_model, args.server
        )
        training = [example for example in examples if example.split_hash % 5 != 0]
        validation = [example for example in examples if example.split_hash % 5 == 0]
        if len(training) < 20 or len(validation) < 5:
            raise SystemExit(
                f"too few oracle examples: training={len(training)}, validation={len(validation)}"
            )
        learned = train(training, args.epochs)
        baseline = accuracy(validation, [1.0] * len(FEATURE_NAMES))
        # Shrink toward the proven hand-tuned scorer until held-out accuracy is
        # no worse. This makes corpus noise unable to regress the installed IME.
        weights = learned
        reranked = accuracy(validation, weights)
        while reranked + 1e-12 < baseline and any(
            abs(value - 1.0) > 1e-6 for value in weights
        ):
            weights = [1.0 + (value - 1.0) * 0.5 for value in weights]
            reranked = accuracy(validation, weights)

    quantized, data = write_model(args.output, weights)
    metadata = {
        "format": VERSION,
        "feature_names": FEATURE_NAMES,
        "weight_scale": WEIGHT_SCALE,
        "weights": quantized,
        "weights_normalized": [value / WEIGHT_SCALE for value in quantized],
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "source": "neutral bootstrap" if args.neutral else "Tatoeba Japanese sentences detailed export",
        "source_url": None if args.neutral else SOURCE_URL,
        "source_license": None if args.neutral else "CC BY 2.0 FR; individual sentences may specify another license",
        "sentences_scanned": sentence_count,
        "phrases_seen": phrase_count,
        "samples_queried": queried,
        "oracle_examples": len(examples),
        "validation_examples": len(validation),
        "baseline_validation_accuracy": baseline,
        "reranked_validation_accuracy": reranked,
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest().upper(),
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
