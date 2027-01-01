#!/usr/bin/env python3
"""Pin AJIMEE-Bench (JWTD_v2/v1) and convert it to CommonIME benchmark cases.

`fetch` downloads evaluation_items.json at a fixed commit and refuses content
whose SHA-256 differs from the pinned value. `build` is offline.
AJIMEE-Bench data is CC BY-SA 3.0 (derived from the Japanese Wikipedia Typo
Dataset v2); it is evaluation-only and never used for training or tuning.
"""

from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import sys
import urllib.request

from conversion_benchmark import katakana_to_hiragana, sha256_file, write_cases

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DIRECTORY = ROOT / "third_party" / "ajimee-bench"
COMMIT = "401666cd56d1a570c2021798b64b6da4396bfd45"
SOURCE_URL = (f"https://raw.githubusercontent.com/azooKey/AJIMEE-Bench/{COMMIT}/"
              "JWTD_v2/v1/evaluation_items.json")
SOURCE_SHA256 = "e9eb668fd6aa14b1e26436f429b5550108af0a1dfd443b8cea0bcb3ab3028fca"
ITEMS_NAME = "evaluation_items.json"


def fetch(args) -> None:
    target = args.directory / ITEMS_NAME
    with urllib.request.urlopen(SOURCE_URL, timeout=60) as response:
        data = response.read()
    digest = hashlib.sha256(data).hexdigest()
    expected = args.sha256 or SOURCE_SHA256
    if expected and digest != expected:
        raise SystemExit(f"downloaded items differ from the pin: {digest}")
    json.loads(data)  # Fail before writing anything that is not JSON.
    args.directory.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)
    print(json.dumps({"path": str(target), "sha256": digest}))


def to_cases(items: list[dict]) -> list[dict]:
    cases = []
    for item in items:
        references = list(dict.fromkeys(item["expected_output"]))
        if not item["input"] or not references:
            raise ValueError(f"AJIMEE item {item.get('index')} lacks input or expected_output")
        context = item.get("context_text", "")
        cases.append({
            "id": f"ajimee:{item['index']}", "benchmark": "ajimee", "split": "test", "kind": "sentence",
            "reading": katakana_to_hiragana(item["input"]), "context": context,
            "references": references, "tags": ["context"] if context else ["no_context"],
            "source": {"index": item["index"], "original_text": item["original_text"]},
        })
    return cases


def build(args) -> None:
    source = args.directory / ITEMS_NAME
    items = json.loads(source.read_text(encoding="utf-8"))
    cases = to_cases(items)
    output = args.directory / "cases.jsonl"
    write_cases(output, cases)
    metadata = {
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "source_url": SOURCE_URL, "commit": COMMIT,
        "items_sha256": sha256_file(source), "cases_sha256": sha256_file(output),
        "license": "CC BY-SA 3.0 (data); evaluation code in the upstream repository is CC0 1.0",
        "license_url": "https://creativecommons.org/licenses/by-sa/3.0/",
        "attribution": "AJIMEE-Bench by azooKey, built from the Japanese Wikipedia Typo Dataset v2 "
                       "(Kyoto University). Modified: katakana input converted to hiragana.",
        "counts": dict(Counter(tag for case in cases for tag in case["tags"])),
        "use": "Evaluation only. Do not train, tune thresholds, or mine errors from these cases.",
    }
    (args.directory / "cases.json").write_text(
        json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps({"cases": len(cases), "counts": metadata["counts"]}, ensure_ascii=False))


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    fetch_parser = commands.add_parser("fetch")
    fetch_parser.add_argument("--directory", type=Path, default=DEFAULT_DIRECTORY)
    fetch_parser.add_argument("--sha256", help="override the pinned digest")
    build_parser = commands.add_parser("build")
    build_parser.add_argument("--directory", type=Path, default=DEFAULT_DIRECTORY)
    args = parser.parse_args()
    fetch(args) if args.command == "fetch" else build(args)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
