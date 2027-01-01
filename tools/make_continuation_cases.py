"""Continuation cases from Wikipedia dev sentences: context = committed text, reading = rest of a clause.

Usage (PYTHONPATH=build/python-packages;tools):
  python tools/make_continuation_cases.py build/benchmark/continuation-dev.jsonl

One split per sentence starting with a particle and one with a content word
(deterministic by hash). Dev only; evaluate with evaluate_conversion_benchmark.py.
"""
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, "tools")
from prepare_wikipedia_benchmark import PUNCTUATION, analyze, clauses  # noqa: E402
from conversion_benchmark import write_cases  # noqa: E402
import fugashi  # noqa: E402

PARTICLE_START = set("はがをにのとでもへやか")
tagger = fugashi.Tagger(f'-r nul -d "{Path.home() / "Downloads" / "unidic-cwj-202512_full"}"')
cases = []
for line in open("third_party/wikipedia-benchmark/cases.jsonl", encoding="utf-8"):
    case = json.loads(line)
    if case["benchmark"] != "wikipedia" or case["kind"] != "sentence" or case["split"] != "dev":
        continue
    sentence = case["references"][0]
    tokens = analyze(tagger, sentence)
    picked = {}
    for start, run in clauses(tokens):
        for k in range(1, len(run)):
            rest = run[k:]
            reading = "".join(t[1] for t in rest)
            surface = "".join(t[0] for t in rest)
            if not 3 <= len(reading) <= 24 or surface == reading:
                continue
            kind = "particle" if reading[0] in PARTICLE_START and rest[0][0] == rest[0][1] else "content"
            prefix = sentence[:start] + "".join(t[0] for t in run[:k])
            key = hashlib.sha256(f"{case['id']}:{start}:{k}".encode()).digest()
            if kind not in picked or key < picked[kind][0]:
                picked[kind] = (key, prefix, reading, surface)
    for kind, (_, prefix, reading, surface) in picked.items():
        cases.append({"id": f"{case['id']}:cont:{kind}", "benchmark": "continuation", "split": "dev",
                      "kind": kind, "reading": reading, "context": (case["context"] + prefix)[-128:],
                      "references": [surface], "tags": []})
write_cases(Path(sys.argv[1]), cases)
print(len(cases), sum(c["kind"] == "particle" for c in cases))
