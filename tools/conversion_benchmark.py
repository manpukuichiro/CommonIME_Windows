#!/usr/bin/env python3
"""Shared case format and scoring for whole-input conversion benchmarks.

A case is one JSON object per line:
  id, benchmark, split, kind, reading, context, references[, tags, source]
`references` lists every acceptable surface. `reading` is hiragana as typed,
including full-width punctuation such as 、 and 「」.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path

CASE_FIELDS = ("id", "benchmark", "split", "kind", "reading", "context", "references")
# Same delimiter set as KanaKanjiConverter::SuggestionReading.
READING_DELIMITERS = frozenset("、。，．,.！？!?「」『』（）()[]【】：:；;\r\n")
# What the converter itself accepts for one punctuation-free phrase.
KANA = frozenset(chr(code) for code in range(0x3041, 0x3097)) | {"ー"}


def katakana_to_hiragana(text: str) -> str:
    """Map katakana (including ヴ) to hiragana; leave punctuation untouched."""
    return "".join(
        chr(ord(character) - 0x60) if 0x30A1 <= ord(character) <= 0x30F6 else character
        for character in text
    )


def is_plain_phrase(reading: str) -> bool:
    """True when Convert() can rank the reading as one punctuation-free phrase."""
    return bool(reading) and all(character in KANA for character in reading)


def split_bucket(key: str, salt: str, test_ratio: float = 0.5) -> str:
    """Stable dev/test assignment so tuning never touches the test half."""
    digest = hashlib.sha256((salt + key).encode("utf-8")).digest()
    return "test" if int.from_bytes(digest[:8], "big") / 2**64 < test_ratio else "dev"


def validate_case(case: dict) -> dict:
    missing = [field for field in CASE_FIELDS if field not in case]
    if missing:
        raise ValueError(f"case {case.get('id')!r} lacks {missing}")
    if not case["reading"] or not isinstance(case["references"], list) or not case["references"]:
        raise ValueError(f"case {case['id']!r} needs a reading and at least one reference")
    if case["split"] not in {"dev", "test"}:
        raise ValueError(f"case {case['id']!r} has split {case['split']!r}")
    return case


def read_cases(path: Path) -> list[dict]:
    cases = [validate_case(json.loads(line))
             for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]
    identifiers = [case["id"] for case in cases]
    if len(set(identifiers)) != len(identifiers):
        raise ValueError(f"duplicate case ids in {path}")
    if not cases:
        raise ValueError(f"no cases: {path}")
    return cases


def write_cases(path: Path, cases: list[dict]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as output:
        for case in cases:
            output.write(json.dumps(validate_case(case), ensure_ascii=False) + "\n")


def edit_distance(left: str, right: str) -> int:
    previous = list(range(len(right) + 1))
    for row, left_character in enumerate(left, 1):
        current = [row]
        for column, right_character in enumerate(right, 1):
            current.append(min(previous[column] + 1, current[column - 1] + 1,
                               previous[column - 1] + (left_character != right_character)))
        previous = current
    return previous[-1]


def min_cer(references: list[str], hypothesis: str) -> float:
    """AJIMEE-Bench MinCER: the best character error rate over references."""
    return min(edit_distance(reference, hypothesis) / len(reference) for reference in references)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()
