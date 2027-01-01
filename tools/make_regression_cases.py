#!/usr/bin/env python3
"""Convert earlier frozen evaluation TSVs to benchmark JSONL for LM comparisons.

Usage: python tools/make_regression_cases.py  (writes build/benchmark/regression/*.jsonl)

Sources: the Tatoeba general audit and supplemental heldout sets from
build/phrase-evaluation, and the three daily-corpus heldout domains from
build/daily-corpus-evaluation-final. Tatoeba phrases were seen by every LM;
they guard against regressions rather than measure unseen accuracy.
"""

import csv
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from conversion_benchmark import write_cases  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SOURCES = {
    "tatoeba-general": [("phrase", "build/phrase-evaluation/general.tsv")],
    "supplemental-heldout": [("phrase", "build/phrase-evaluation/heldout-phrases.tsv"),
                             ("sentence", "build/phrase-evaluation/heldout-sentences.tsv")],
}
for domain in ("maff-food", "mhlw-work", "jma-weather"):
    base = f"build/daily-corpus-evaluation-final/cases/{domain}"
    SOURCES[f"daily-{domain}"] = [("phrase", f"{base}/heldout-phrases.tsv"),
                                  ("sentence", f"{base}/heldout-sentences.tsv")]

for name, files in SOURCES.items():
    cases = []
    for kind, path in files:
        with (ROOT / path).open(encoding="utf-8", newline="") as source:
            for number, row in enumerate(csv.DictReader(source, delimiter="\t")):
                cases.append({"id": f"{name}:{kind}:{number}", "benchmark": name, "split": "dev", "kind": kind,
                              "reading": row["reading"], "context": row.get("context") or "",
                              "references": [row.get("expected") or row["target"]], "tags": []})
    write_cases(ROOT / "build/benchmark/regression" / f"{name}.jsonl", cases)
    print(name, len(cases))
