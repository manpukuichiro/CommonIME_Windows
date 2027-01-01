#!/usr/bin/env python3
"""Compare three small public corpora with a baseline LM, without changing assets.

Run with a Python installation that can load build/python-packages/fugashi.
The existing generator and initial-conversion evaluator are used unchanged.
"""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import importlib.metadata
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

from evaluate_phrase_models import read_cases, sha256, supplemental_records

ROOT = Path(__file__).resolve().parents[1]
DOMAINS = ("maff-food", "mhlw-work", "jma-weather")
OLD_CASES = {
    "general": (2000, "497792b97b938dad5cc0a145c041f8fa952cba6584368b1cf9e29acb2249a30d"),
    "targeted": (154, "2a9633c9fc9563c0038b84e8aebc85484a20383574a75fc6bba95eda5121d930"),
    "heldout-phrases": (1706, "1950d1c2535b281f7f27cf05c534d7ae23fdf7831f3366578c1bd989ed921461"),
    "heldout-sentences": (663, "527d3712369156410beb2e6ca68e7d51415b3d610374f4b72197c60beb0e55f1"),
}


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8", newline="\n")


def streaming_sha256(path):
    """Hash large UniDic runtime files without reading them into memory at once."""
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def tokenizer_identity(unidic):
    files = ("sys.dic", "unk.dic", "char.bin", "matrix.bin", "dicrc")
    package_path = ROOT / "build/python-packages"
    versions = [distribution.version for distribution in importlib.metadata.distributions(path=[str(package_path)])
                if distribution.metadata.get("Name", "").lower() == "fugashi"]
    if len(versions) != 1:
        raise ValueError(f"expected one fugashi package in {package_path}, found {versions}")
    print("Hashing UniDic tokenizer files for the experiment lock", flush=True)
    return {"unidic_path": str(unidic),
            "unidic_sha256": {name: streaming_sha256(unidic / name) for name in files},
            "python_executable": sys.executable, "python_version": sys.version,
            "fugashi_package_path": str(package_path), "fugashi_version": versions[0]}


def freeze(source, destination):
    """A rerun may reuse the same baseline but may never silently replace it."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists():
        if sha256(source) != sha256(destination):
            raise ValueError(f"frozen input differs; choose a new output directory: {destination}")
    else:
        shutil.copy2(source, destination)
    return destination


def run_python(arguments, log, environment):
    print(f"Running {arguments[0]} (log: {log})", flush=True)
    with log.open("w", encoding="utf-8", newline="\n") as output:
        result = subprocess.run([sys.executable, *map(str, arguments)], cwd=ROOT,
                                env=environment, stdout=output, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f"command failed ({result.returncode}); inspect {log}")


def read_model(path):
    data = path.read_bytes()
    if len(data) < 28 or data[:8] != b"CILM0001":
        raise ValueError(f"invalid LM header: {path}")
    version, *counts = struct.unpack_from("<IIIII", data, 8)
    if version != 2 or counts[3] != 0:
        raise ValueError(f"expected format 2 without phrase records: {path}")
    total = sum(counts)
    if 28 + 4 * total > len(data):
        raise ValueError(f"truncated LM offset table: {path}")
    tables = {}
    index = 0
    for name, count in zip(("unigrams", "bigrams", "trigrams"), counts[:3]):
        table = {}
        for _ in range(count):
            offset = struct.unpack_from("<I", data, 28 + 4 * index)[0]
            if offset < 28 + 4 * total or offset + 4 > len(data):
                raise ValueError(f"invalid LM record offset: {path}")
            length, score = struct.unpack_from("<Hh", data, offset)
            if offset + 4 + length > len(data):
                raise ValueError(f"truncated LM record: {path}")
            key = data[offset + 4:offset + 4 + length].decode("utf-8")
            if key in table:
                raise ValueError(f"duplicate LM key: {path}")
            table[key] = score
            index += 1
        tables[name] = table
    return tables


def audit_models(baseline, candidate):
    before, after = read_model(baseline), read_model(candidate)
    report = {
        "baseline_sha256": sha256(baseline), "candidate_sha256": sha256(candidate),
        "score_direction": "Smaller scores are stronger.",
        "scope": "Record comparison against the selected baseline model; not a ranking guarantee.",
        "preservation_note": "The unchanged generator protects primary Tatoeba statistics only. "
            "Previous supplemental records may be removed or weakened when the shared 2048 budget is recomputed.",
        "tables": {},
    }
    for name in before:
        original, updated = before[name], after[name]
        deltas = {
            "removed": sorted(original.keys() - updated.keys()),
            "added": sorted(updated.keys() - original.keys()),
            "weakened": sorted(key for key in original.keys() & updated.keys() if updated[key] > original[key]),
            "strengthened": sorted(key for key in original.keys() & updated.keys() if updated[key] < original[key]),
        }
        report["tables"][name] = {
            "before": len(original), "after": len(updated),
            **{kind: len(keys) for kind, keys in deltas.items()},
            "unchanged": sum(original[key] == updated[key] for key in original.keys() & updated.keys()),
            "examples": {kind: [{"tokens": key.split("\x1f"), "before": original.get(key),
                                   "after": updated.get(key)} for key in keys[:10]]
                         for kind, keys in deltas.items()},
        }
    new_trigrams = after["trigrams"].keys() - before["trigrams"].keys()
    backoff_issues = [key for key in sorted(new_trigrams)
        if after["trigrams"][key] >= after["bigrams"].get(key.partition("\x1f")[2], 0)]
    report["new_trigrams_not_stronger_than_candidate_bigram_backoff"] = len(backoff_issues)
    report["backoff_examples"] = [key.split("\x1f") for key in backoff_issues[:10]]
    report["all_shipped_records_retained_without_weakening"] = all(
        not row["removed"] and not row["weakened"] for row in report["tables"].values())
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "build/daily-corpus-evaluation")
    parser.add_argument("--baseline", type=Path, default=ROOT / "assets/commonime-language-model.bin",
                        help="Baseline LM binary; defaults to the currently shipped model")
    parser.add_argument("--baseline-metadata", type=Path, default=ROOT / "assets/commonime-language-model.json",
                        help="Metadata for the baseline LM; supply with --baseline for historical comparisons")
    parser.add_argument("--daily-corpus", type=Path, default=ROOT / "third_party/daily-corpus/sentences.jsonl")
    parser.add_argument("--unidic", type=Path, default=Path.home() / "Downloads" / "unidic-cwj-202512_full")
    parser.add_argument("--skip-generation", action="store_true", help="Reuse this experiment's existing candidate.bin")
    args = parser.parse_args()
    os.chdir(ROOT)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    daily = args.daily_corpus.resolve()
    rows = [json.loads(line) for line in daily.read_text(encoding="utf-8").splitlines() if line.strip()]
    supplemental_records(daily)  # Validate document-level train/heldout ownership.
    if {row["domain"] for row in rows} != set(DOMAINS):
        raise ValueError(f"expected exactly these domain values: {DOMAINS}")
    group_ownership = {}
    for row in rows:
        group = row.get("document_group")
        if not isinstance(group, str) or not group.strip():
            raise ValueError("each record needs a document_group for leakage checks")
        owner = (row["domain"], row["split"])
        if group_ownership.setdefault(group, owner) != owner:
            raise ValueError(f"document_group crosses domains or train/heldout: {group}")
    domain_counts = {domain: dict(Counter(row["split"] for row in rows if row["domain"] == domain))
                     for domain in DOMAINS}
    if any(not counts.get("train") or not counts.get("heldout") for counts in domain_counts.values()):
        raise ValueError("each domain needs training and heldout documents")

    baseline_source = args.baseline.resolve()
    baseline_metadata_source = args.baseline_metadata.resolve()
    baseline_metadata = json.loads(baseline_metadata_source.read_text(encoding="utf-8"))
    if baseline_metadata.get("sha256", "").lower() != sha256(baseline_source):
        raise ValueError("baseline binary differs from its metadata; supply matching --baseline and --baseline-metadata")
    baseline = freeze(baseline_source, output / "baseline.bin")
    freeze(baseline_metadata_source, output / "baseline.json")
    primary = freeze(ROOT / "build/jpn_sentences_detailed.tsv.bz2", output / "inputs/primary.tsv.bz2")
    old_corpus = freeze(ROOT / "third_party/supplemental-corpus/sentences.jsonl", output / "inputs/previous.jsonl")
    daily = freeze(daily, output / "inputs/daily.jsonl")
    runtime = {name: freeze(ROOT / source, output / "runtime" / Path(source).name)
               for name, source in {
                   "server": "build/phrase-evaluation/CoreTests-eval.exe",
                   "dictionary": "assets/commonime-unidic.bin",
                   "linear": "assets/commonime-reranker.bin",
                   "neural": "assets/commonime-neural-reranker.bin",
               }.items()}
    cases = []
    for name, (count, digest) in OLD_CASES.items():
        source = ROOT / "build/phrase-evaluation" / (name + ".tsv")
        if sha256(source) != digest or len(read_cases(source)) != count:
            raise ValueError(f"previous frozen case set has changed: {source}")
        cases.append(("previous-" + name, freeze(source, output / "cases/previous" / source.name)))
    script_hashes = {str(path.relative_to(ROOT)): sha256(path) for path in [
        ROOT / "tools/generate_language_model.py", ROOT / "tools/evaluate_phrase_models.py",
        ROOT / "tools/train_reranker.py", ROOT / "tools/phrase_language_model.py",
        ROOT / "tools/language_model_boosts.tsv", ROOT / "tools/language_model_collocations.json",
        Path(__file__).resolve()]}
    locked = {"baseline_sha256": sha256(baseline), "primary_sha256": sha256(primary),
              "previous_corpus_sha256": sha256(old_corpus), "daily_corpus_sha256": sha256(daily),
              "runtime_sha256": {name: sha256(path) for name, path in runtime.items()},
              "script_sha256": script_hashes, "domain_counts": domain_counts,
              "tokenizer": tokenizer_identity(args.unidic.resolve()),
              "generation": {"preserve_primary_unigrams": True, "supplemental_association_limit": 2048,
                             "phrase_limit": 0}, "evaluation_mode": "initial", "samples_per_domain": 2000}
    manifest = output / "experiment-inputs.json"
    if manifest.exists() and json.loads(manifest.read_text(encoding="utf-8")) != locked:
        raise ValueError("experiment inputs changed; choose a new output directory")
    write_json(manifest, locked)
    environment = dict(os.environ, PYTHONPATH=str(ROOT / "build/python-packages"), PYTHONIOENCODING="utf-8")
    candidate = output / "candidate.bin"
    if not args.skip_generation:
        run_python([ROOT / "tools/generate_language_model.py", primary, args.unidic.resolve(), candidate,
                    "--metadata", output / "candidate.json", "--supplemental-corpus", old_corpus,
                    "--supplemental-corpus", daily, "--preserve-primary-unigrams",
                    "--supplemental-association-limit", "2048", "--phrase-limit", "0"],
                   output / "generation.log", environment)
    elif not candidate.is_file() or not (output / "candidate.json").is_file():
        raise ValueError("--skip-generation needs candidate.bin and candidate.json from this experiment")
    metadata = json.loads((output / "candidate.json").read_text(encoding="utf-8"))
    if metadata["sha256"].lower() != sha256(candidate):
        raise ValueError("candidate binary differs from its generation metadata")
    if (metadata.get("primary_corpus_sha256", "").lower() != sha256(primary)
            or [source["sha256"].lower() for source in metadata.get("supplemental_corpora", [])]
            != [sha256(old_corpus), sha256(daily)]
            or any(metadata.get(key) != value for key, value in locked["generation"].items())):
        raise ValueError("candidate generation metadata does not match the frozen experiment inputs")
    audit = audit_models(baseline, candidate)
    write_json(output / "model-record-audit.json", audit)
    print(json.dumps({"record_changes": {name: {key: value for key, value in values.items() if key != "examples"}
                                       for name, values in audit["tables"].items()}}, ensure_ascii=False), flush=True)

    for domain in DOMAINS:
        directory = output / "cases" / domain
        directory.mkdir(parents=True, exist_ok=True)
        selected = [row for row in rows if row["domain"] == domain]
        source = directory / "corpus.jsonl"
        source.write_text("".join(json.dumps(row, ensure_ascii=False) + "\n" for row in selected),
                          encoding="utf-8", newline="\n")
        run_python([ROOT / "tools/evaluate_phrase_models.py", "prepare", directory,
                    "--unidic", args.unidic.resolve(), "--supplemental", source, "--samples", "2000"],
                   output / (domain + "-prepare.log"), environment)
        for kind in ("phrases", "sentences"):
            path = directory / ("heldout-" + kind + ".tsv")
            read_cases(path)  # Fail on an empty evaluation set, not during native evaluation.
            cases.append((domain + "-" + kind, path))
    command = [ROOT / "tools/evaluate_phrase_models.py", "evaluate"]
    for name, path in runtime.items():
        command.extend(["--" + name, path])
    command.extend(["--model", f"current={baseline}", "--model", f"candidate={candidate}"])
    for name, path in cases:
        command.extend(["--cases", f"{name}={path}"])
    command.extend(["--mode", "initial", "--output", output / "comparison.json"])
    run_python(command, output / "evaluation.log", environment)
    print(json.dumps({"completed_utc": datetime.now(timezone.utc).isoformat(),
                      "comparison": str(output / "comparison.json"),
                      "model_record_audit": str(output / "model-record-audit.json")}), flush=True)


if __name__ == "__main__":
    main()
