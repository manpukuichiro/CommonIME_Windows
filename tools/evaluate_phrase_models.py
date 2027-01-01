#!/usr/bin/env python3
"""Freeze shared cases and compare native LM conditions without user learning.

The general audit reuses sample_phrases and its previous fixed salt. Supplemental
evaluation holds out source documents, not necessarily every phrase within them.
The initial server audits the core preview-to-conversion pipeline, not Windows TSF.
"""
from __future__ import annotations

import argparse
import csv
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import shutil
import subprocess
import time
import unicodedata

from train_reranker import (is_boundary, katakana_to_hiragana, parse_candidates,
                            sample_phrases)

GENERAL_SALT = "compound-heldout-evaluation-v1"
SUPPLEMENTAL_SALT = "phrase-supplemental-heldout-v1"
FIELDS = ("reading", "expected", "context", "document_id", "source_url")


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def write_cases(path, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="") as out:
        writer = csv.DictWriter(out, delimiter="\t", fieldnames=FIELDS)
        writer.writeheader()
        writer.writerows({key: row.get(key, "") for key in FIELDS} for row in rows)


def read_cases(path):
    with path.open(encoding="utf-8", newline="") as source:
        rows = []
        for row in csv.DictReader(source, delimiter="\t"):
            expected = row.get("expected", row.get("target", ""))
            if not row.get("reading") or not expected:
                raise ValueError(f"case needs reading and expected (or target): {path}")
            rows.append({**{key: row.get(key, "") for key in FIELDS}, "expected": expected})
    if not rows:
        raise ValueError(f"no cases: {path}")
    return rows


def supplemental_records(path):
    """Validate document split and remove duplicates crossing the split."""
    records = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]
    document_splits = {}
    training_texts = set()
    for row in records:
        if row["split"] not in {"train", "heldout"} or not row["document_id"]:
            raise ValueError("supplemental records need document_id and split=train/heldout")
        previous = document_splits.setdefault(row["document_id"], row["split"])
        if previous != row["split"]:
            raise ValueError("one source document occurs in both train and heldout")
        if row["split"] == "train":
            training_texts.add(unicodedata.normalize("NFKC", row["text"]))
    seen = set(training_texts)
    heldout = []
    for row in records:
        normalized = unicodedata.normalize("NFKC", row["text"])
        if row["split"] != "heldout" or not normalized or normalized in seen:
            continue
        seen.add(normalized)
        heldout.append({**row, "text": normalized})
    return heldout


def sentence_cases(records, unidic, maximum_length=80):
    """Use complete punctuation-delimited spans, without silently dropping words."""
    import fugashi
    tagger = fugashi.Tagger(f'-r nul -d "{unidic.resolve()}"')
    cases = []
    seen = set()
    for row in records:
        spans = [[]]
        for node in tagger(row["text"]):
            surface = unicodedata.normalize("NFKC", node.surface)
            if is_boundary(surface):
                if spans[-1]:
                    spans.append([])
                continue
            kana = getattr(node.feature, "kana", None) or getattr(node.feature, "pron", None)
            reading = katakana_to_hiragana(kana or surface)
            spans[-1].append((surface, reading))
        for span in spans:
            surface = "".join(token[0] for token in span)
            reading = "".join(token[1] for token in span)
            if not 3 <= len(reading) <= maximum_length or surface == reading:
                continue
            if not all(char == "ー" or 0x3041 <= ord(char) <= 0x3096 for char in reading):
                continue
            if (reading, surface) in seen:
                continue
            seen.add((reading, surface))
            cases.append({"reading": reading, "expected": surface,
                          "document_id": row["document_id"], "source_url": row.get("source_url", "")})
    return cases


def prepare(args):
    args.output.mkdir(parents=True, exist_ok=True)
    metadata = {"generated_utc": datetime.now(timezone.utc).isoformat(), "sets": {}}
    if args.baseline:
        for source, suffix in [(args.baseline, ".bin"), (args.baseline.with_suffix(".json"), ".json")]:
            target = args.output / ("baseline" + suffix)
            if not source.exists():
                continue
            if target.exists() and sha256(target) != sha256(source):
                raise ValueError(f"refusing to replace frozen baseline: {target}")
            if not target.exists():
                shutil.copy2(source, target)
        metadata["baseline_sha256"] = sha256(args.output / "baseline.bin")
    if args.corpus:
        samples, sentences, phrases = sample_phrases(args.corpus, args.unidic, args.samples, GENERAL_SALT)
        write_cases(args.output / "general.tsv", [{"reading": r, "expected": s} for _, r, s in samples])
        metadata["sets"]["general"] = {"cases": len(samples), "salt": GENERAL_SALT,
            "corpus_sha256": sha256(args.corpus), "sentences_scanned": sentences,
            "phrases_seen": phrases, "note": "General regression audit; source corpus was used to train the baseline LM, not an unseen-corpus accuracy estimate."}
    if args.targets:
        rows = read_cases(args.targets)
        write_cases(args.output / "targeted.tsv", rows)
        metadata["sets"]["targeted"] = {"cases": len(rows), "source_sha256": sha256(args.targets),
            "note": "Previously inspected diagnostic cases, not a blind accuracy benchmark."}
    if args.supplemental:
        records = supplemental_records(args.supplemental)
        exported = args.output / "supplemental-heldout.tsv"
        with exported.open("w", encoding="utf-8", newline="") as out:
            writer = csv.writer(out, delimiter="\t", lineterminator="\n")
            for index, row in enumerate(records):
                writer.writerow([index, "jpn", row["text"].replace("\t", " ").replace("\n", " "), row["document_id"]])
        samples, sentences, phrases = sample_phrases(exported, args.unidic, args.samples, SUPPLEMENTAL_SALT)
        phrase_rows = []
        for _, reading, surface in samples:
            origin = next((row for row in records if surface in row["text"]), {})
            phrase_rows.append({"reading": reading, "expected": surface,
                                "document_id": origin.get("document_id", ""),
                                "source_url": origin.get("source_url", "")})
        write_cases(args.output / "heldout-phrases.tsv", phrase_rows)
        available_spans = sentence_cases(records, args.unidic)
        full = sorted(available_spans, key=lambda row: hashlib.sha256(
            (SUPPLEMENTAL_SALT + "\0sentence\0" + row["reading"] + "\0" + row["expected"]).encode()).digest())[:args.samples]
        write_cases(args.output / "heldout-sentences.tsv", full)
        write_json(args.output / "heldout-provenance.json", records)
        metadata["sets"]["supplemental"] = {"phrases": len(samples), "sentence_spans": len(full), "sentence_spans_available": len(available_spans),
            "source_sha256": sha256(args.supplemental), "documents": len({r["document_id"] for r in records}),
            "sentences_scanned": sentences, "phrases_seen": phrases, "salt": SUPPLEMENTAL_SALT,
            "note": "LM-unseen source documents; exact normalized train sentences removed. Individual phrases may occur in LM training. The neural reranker is unchanged; this is not a fully unseen end-to-end benchmark. Whole spans are punctuation-delimited, 3-80 kana, with no dropped unknown words. Phrase provenance is the first matching heldout source when multiple documents contain the same phrase."}
    write_json(args.output / args.metadata, metadata)
    print(json.dumps(metadata, ensure_ascii=False))


def length_bucket(reading):
    length = len(reading)
    lower = 1
    for upper in (8, 16, 24, 40):
        if length <= upper:
            return f"{lower}-{upper}"
        lower = upper + 1
    return "41+"


def metrics(results):
    ranks = [r["rank"] for r in results]
    elapsed = sorted(r["milliseconds"] for r in results)
    count = len(ranks)
    return {"samples": count, "top1": sum(r == 1 for r in ranks),
            "top3": sum(r is not None and r <= 3 for r in ranks),
            "reached_first24": sum(r is not None and r <= 24 for r in ranks),
            "reached_all_returned": sum(r is not None for r in ranks),
            "returned_count_max": max((r["returned_count"] for r in results), default=0),
            "milliseconds_mean": sum(elapsed) / count if count else None,
            "milliseconds_p50": elapsed[(count - 1) // 2] if count else None,
            "milliseconds_p95": elapsed[math.ceil(count * .95) - 1] if count else None}


def comparisons(before, after):
    if len(before) != len(after):
        raise ValueError("paired conditions need identical case counts")
    infinity = float("inf")
    pairs = [(a["rank"], b["rank"]) for a, b in zip(before, after)]
    return {"rank_improved": sum((b or infinity) < (a or infinity) for a, b in pairs),
            "rank_worsened": sum((b or infinity) > (a or infinity) for a, b in pairs),
            "top1_gained": sum(a != 1 and b == 1 for a, b in pairs),
            "top1_lost": sum(a == 1 and b != 1 for a, b in pairs),
            "first24_gained": sum(not (a is not None and a <= 24) and b is not None and b <= 24 for a, b in pairs),
            "first24_lost": sum(a is not None and a <= 24 and not (b is not None and b <= 24) for a, b in pairs)}


def named_path(value):
    name, separator, path = value.partition("=")
    if not separator or not name or not path:
        raise argparse.ArgumentTypeError("expected NAME=PATH")
    return name, Path(path)


def run_condition(args, model, mode, cases):
    command = [str(p.resolve()) for p in [args.server, args.dictionary, model, args.linear, args.neural]]
    command.append("--reranker-server" if mode == "convert" else "--initial-server")
    results = []
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="ascii") as server:
        try:
            for index, row in enumerate(cases):
                started = time.perf_counter()
                request = row["reading"].encode().hex() + "\t" + row.get("context", "").encode().hex() + "\t24\n"
                server.stdin.write(request)
                server.stdin.flush()
                line = server.stdout.readline()
                if not line:
                    raise RuntimeError(f"{mode} server ended unexpectedly; verify server mode support")
                candidates = parse_candidates(line)
                elapsed = (time.perf_counter() - started) * 1000
                results.append({"rank": next((i for i, candidate in enumerate(candidates, 1) if candidate.surface == row["expected"]), None),
                    "top": candidates[0].surface if candidates else None, "returned_count": len(candidates), "milliseconds": elapsed})
                if (index + 1) % 100 == 0:
                    print(json.dumps({"progress": index + 1, "total": len(cases),
                                      "mode": mode, "model": str(model), "case_set": row.get("set", ""),
                                      "last_reading_length": len(row["reading"]),
                                      "last_milliseconds": elapsed}), flush=True)
        finally:
            server.stdin.close()
            try:
                exit_code = server.wait(timeout=15)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()
                raise RuntimeError("conversion server did not exit")
        if exit_code:
            raise RuntimeError(f"conversion server failed: {exit_code}")
    return results


def evaluate(args):
    if len({name for name, _ in args.model}) != len(args.model):
        raise ValueError("model names must be unique")
    case_sets = [(name, path, read_cases(path)) for name, path in args.cases]
    if len({name for name, _, _ in case_sets}) != len(case_sets):
        raise ValueError("case set names must be unique")
    all_cases = [{"set": name, **row} for name, _, rows in case_sets for row in rows]
    paths = [args.server, args.dictionary, args.linear, args.neural] + [path for _, path in args.model] + [path for _, path, _ in case_sets]
    result = {"generated_utc": datetime.now(timezone.utc).isoformat(), "sha256": {str(p): sha256(p) for p in paths},
        "notes": ["Exact surface match; acceptable spelling variants still count as misses.",
            "First24 means first 24 returned positions, not an internal path-family count; all_returned includes appended spelling variants.",
            "Initial mode is a core Suggest/preview/BeginFromPreview audit, not a Windows TSF keystroke test; its returned list has a different construction from Convert.",
            "Initial mode excludes user learning, romaji typo correction, and the configured literal-katakana promotion. Top3 is not a claim about the default Windows UI order.",
            "Timing is wall time around each server request, including IPC and process warmup. It is a diagnostic, not an isolated performance benchmark."],
        "case_sets": {name: {"cases": len(rows), "path": str(path)} for name, path, rows in case_sets}, "modes": {}}
    for mode in args.mode:
        mode_results = {}
        baseline = None
        for name, model in args.model:
            values = run_condition(args, model, mode, all_cases)
            condition = {"metrics": metrics(values), "sets": {}, "length_buckets": {}, "cases": []}
            offset = 0
            for set_name, _, rows in case_sets:
                subset = values[offset:offset + len(rows)]
                condition["sets"][set_name] = metrics(subset)
                if baseline is not None:
                    condition["sets"][set_name]["versus_baseline"] = comparisons(baseline[offset:offset + len(rows)], subset)
                offset += len(rows)
            for bucket in ("1-8", "9-16", "17-24", "25-40", "41+"):
                indexes = [i for i, row in enumerate(all_cases) if length_bucket(row["reading"]) == bucket]
                condition["length_buckets"][bucket] = metrics([values[i] for i in indexes])
                if baseline is not None:
                    condition["length_buckets"][bucket]["versus_baseline"] = comparisons([baseline[i] for i in indexes], [values[i] for i in indexes])
            condition["cases"] = [{**row, **value} for row, value in zip(all_cases, values)]
            if baseline is None:
                baseline = values
            else:
                condition["versus_baseline"] = comparisons(baseline, values)
            mode_results[name] = condition
            result["modes"][mode] = mode_results
            write_json(args.output, result)
            print(json.dumps({"mode": mode, "model": name, "sets": condition["sets"]}, ensure_ascii=False), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    prep = sub.add_parser("prepare")
    prep.add_argument("output", type=Path)
    prep.add_argument("--unidic", type=Path, required=True)
    for name in ("corpus", "targets", "supplemental", "baseline"):
        prep.add_argument("--" + name, type=Path)
    prep.add_argument("--samples", type=int, default=2000)
    prep.add_argument("--metadata", default="cases-metadata.json")
    evaluation = sub.add_parser("evaluate")
    for name in ("server", "dictionary", "linear", "neural", "output"):
        evaluation.add_argument("--" + name, type=Path, required=True)
    evaluation.add_argument("--model", type=named_path, action="append", required=True, help="NAME=PATH, first condition is baseline")
    evaluation.add_argument("--cases", type=named_path, action="append", required=True, help="NAME=TSV")
    evaluation.add_argument("--mode", choices=("convert", "initial"), action="append", required=True)
    args = parser.parse_args()
    if args.command == "prepare":
        prepare(args)
    else:
        evaluate(args)


if __name__ == "__main__":
    main()
