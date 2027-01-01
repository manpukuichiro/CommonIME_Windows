#!/usr/bin/env python3
"""Evaluate CommonIME on benchmark cases (AJIMEE-Bench, Wikipedia, ...).

`run` measures each case through the native CoreTests servers:
  * session/full  - ConversionSession::Begin: the multi-segment whole-input analysis
  * session/space - the TSF first-Space path (preview Suggest + BeginFromPreview)
  * convert       - Convert() N-best rank, only for punctuation-free readings
Cases with a left context are measured with it (as the IME would) and again
without it, so the context benefit is reported on identical cases.
`compare` pairs two result files by case id.

Scores are exact surface matches against any reference, plus AJIMEE MinCER.
No user learning, TSF, romaji typo correction or timers are involved.
"""

from __future__ import annotations

import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys
import time

from conversion_benchmark import is_plain_phrase, min_cer, read_cases, sha256_file
from train_reranker import parse_candidates

ROOT = Path(__file__).resolve().parents[1]
CONVERT_LIMIT = 24


class Servers:
    """One session server and one Convert server, used by a single worker thread."""

    def __init__(self, args):
        runtime = [str(path.resolve()) for path in
                   (args.server, args.dictionary, args.language_model, args.linear, args.neural)]
        self.session = self._start(runtime + ["--session-server"])
        self.convert = self._start(runtime + ["--reranker-server"])

    @staticmethod
    def _start(command):
        return subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True, encoding="ascii")

    @staticmethod
    def _ask(process, request):
        process.stdin.write(request + "\n")
        process.stdin.flush()
        line = process.stdout.readline()
        if not line:
            raise RuntimeError(f"server ended unexpectedly: {process.stderr.read()}")
        return line

    def measure(self, case, context):
        reading_hex = case["reading"].encode("utf-8").hex()
        context_hex = context.encode("utf-8").hex()
        started = time.perf_counter()
        fields = self._ask(self.session, f"{reading_hex}\t{context_hex}").rstrip("\n").split("\t")
        if len(fields) != 4:
            raise RuntimeError("session server returned an incompatible line; rebuild CoreTests")
        references = case["references"]
        result = {"id": case["id"], "with_context": bool(context)}
        for name, text_hex, segments in (("full", fields[0], fields[1]), ("space", fields[2], fields[3])):
            text = bytes.fromhex(text_hex).decode("utf-8")
            result[name] = {"text": text, "segments": int(segments), "correct": text in references,
                            "min_cer": min_cer(references, text)}
        if is_plain_phrase(case["reading"]):
            candidates = [candidate.surface for candidate in parse_candidates(
                self._ask(self.convert, f"{reading_hex}\t{context_hex}\t{CONVERT_LIMIT}"))]
            rank = next((index for index, surface in enumerate(candidates, 1) if surface in references), None)
            result["convert"] = {"rank": rank, "top": candidates[0] if candidates else None,
                                 "returned": len(candidates)}
        result["milliseconds"] = (time.perf_counter() - started) * 1000
        return result

    def close(self):
        for process in (self.session, self.convert):
            process.stdin.close()
            if process.wait(timeout=30):
                raise RuntimeError(f"server failed ({process.returncode}): {process.stderr.read()}")


def measure_all(args, jobs):
    """Split jobs into contiguous chunks; each worker owns its own server pair."""
    workers = max(1, min(args.workers, len(jobs)))
    chunks = [jobs[index::workers] for index in range(workers)]
    progress = {"done": 0}

    def work(chunk):
        servers = Servers(args)
        try:
            output = []
            for case, context in chunk:
                output.append(servers.measure(case, context))
                progress["done"] += 1
                if progress["done"] % 200 == 0:
                    print(f"{progress['done']}/{len(jobs)}", file=sys.stderr, flush=True)
            return output
        finally:
            servers.close()

    with ThreadPoolExecutor(workers) as pool:
        results = [item for chunk_results in pool.map(work, chunks) for item in chunk_results]
    order = {(case["id"], bool(context)): index for index, (case, context) in enumerate(jobs)}
    return sorted(results, key=lambda result: order[(result["id"], result["with_context"])])


def ratio(numerator, denominator):
    return round(numerator / denominator, 4) if denominator else None


def summarize(results):
    count = len(results)
    summary = {"cases": count}
    for path in ("full", "space"):
        summary[f"{path}_acc1"] = ratio(sum(result[path]["correct"] for result in results), count)
        summary[f"{path}_min_cer"] = ratio(sum(result[path]["min_cer"] for result in results), count)
    ranked = [result["convert"]["rank"] for result in results if "convert" in result]
    if ranked:
        summary["convert_cases"] = len(ranked)
        for limit in (1, 3, 10, CONVERT_LIMIT):
            summary[f"convert_top{limit}"] = ratio(sum(rank is not None and rank <= limit for rank in ranked),
                                                   len(ranked))
        summary["convert_mrr"] = ratio(sum(1 / rank for rank in ranked if rank), len(ranked))
    return summary


def group_results(cases, results):
    """Primary rows use the context as given; ablation rows pair context vs none."""
    by_id = {case["id"]: case for case in cases}
    groups = defaultdict(list)
    ablation = defaultdict(lambda: {"with": [], "without": []})
    for result in results:
        case = by_id[result["id"]]
        key = f"{case['benchmark']}/{case['kind']}/{case['split']}"
        if result["with_context"] or not case["context"]:
            groups[key].append(result)
            for tag in case.get("tags", []):
                groups[f"{key}#{tag}"].append(result)
        if case["context"]:
            ablation[key]["with" if result["with_context"] else "without"].append(result)
    report = {key: summarize(values) for key, values in sorted(groups.items())}
    for key, pair in sorted(ablation.items()):
        report[f"{key}#context_ablation"] = {
            "with_context": summarize(pair["with"]), "without_context": summarize(pair["without"])}
    return report


def markdown(report):
    lines = ["| 集合 | 件数 | 全文Acc@1 | 全文MinCER | Space Acc@1 | Space MinCER | Convert件数 | Top1 | Top3 | Top10 | Top24 | MRR |",
             "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]

    def cell(value):
        return "" if value is None else (f"{value * 100:.2f}%" if isinstance(value, float) else str(value))

    def row(name, values):
        lines.append("| " + " | ".join([name] + [cell(values.get(key)) for key in (
            "cases", "full_acc1", "full_min_cer", "space_acc1", "space_min_cer", "convert_cases",
            "convert_top1", "convert_top3", "convert_top10", f"convert_top{CONVERT_LIMIT}", "convert_mrr")]) + " |")

    for name, values in report.items():
        if name.endswith("#context_ablation"):
            base = name.removesuffix("#context_ablation")
            row(f"{base}（文脈あり）", values["with_context"])
            row(f"{base}（同じ例・文脈なし）", values["without_context"])
        else:
            row(name, values)
    lines.append("")
    lines.append("MinCERは低いほど良い。Convertは句読点を含まない読みだけを対象とする。")
    return "\n".join(lines) + "\n"


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def run(args):
    cases = []
    for path in args.cases:
        cases.extend(case for case in read_cases(path) if args.split == "all" or case["split"] == args.split)
    if args.limit:
        cases = cases[:args.limit]
    jobs = [(case, case["context"]) for case in cases]
    jobs += [(case, "") for case in cases if case["context"]]
    started = time.perf_counter()
    results = measure_all(args, jobs)
    elapsed = time.perf_counter() - started
    args.output.mkdir(parents=True, exist_ok=True)
    with (args.output / "results.jsonl").open("w", encoding="utf-8", newline="\n") as output:
        for result in results:
            output.write(json.dumps(result, ensure_ascii=False) + "\n")
    groups = group_results(cases, results)
    runtime = {"server": args.server, "dictionary": args.dictionary, "language_model": args.language_model,
               "linear": args.linear, "neural": args.neural}
    report = {
        "generated_utc": datetime.now(timezone.utc).isoformat(), "label": args.label,
        "definitions": {
            "full": "ConversionSession::Begin DisplayText (multi-segment whole-input analysis)",
            "space": "TSF first Space: Suggest preview (8) then BeginFromPreview, falling back to Begin",
            "convert": f"Convert() first {CONVERT_LIMIT} candidates; punctuation-free readings only",
            "acc1": "exact match with any reference", "min_cer": "AJIMEE-Bench MinCER of the top output",
        },
        "sha256": {name: sha256_file(path) for name, path in runtime.items()}
                  | {str(path): sha256_file(path) for path in args.cases},
        "split": args.split, "measurements": len(results), "elapsed_seconds": round(elapsed, 1),
        "groups": groups,
    }
    write_json(args.output / "report.json", report)
    (args.output / "summary.md").write_text(markdown(groups), encoding="utf-8", newline="\n")
    by_id = {case["id"]: case for case in cases}
    with (args.output / "space-errors.tsv").open("w", encoding="utf-8", newline="\n") as output:
        output.write("id\tcontext\treading\treference\tspace\tfull\n")
        for result in results:
            case = by_id[result["id"]]
            if result["with_context"] == bool(case["context"]) and not result["space"]["correct"]:
                output.write("\t".join([case["id"], case["context"], case["reading"], case["references"][0],
                                        result["space"]["text"], result["full"]["text"]]) + "\n")
    print(markdown(groups))


def compare(args):
    def load(path):
        return {(item["id"], item["with_context"]): item
                for item in map(json.loads, path.read_text(encoding="utf-8").splitlines()) if item}

    before, after = load(args.before), load(args.after)
    if before.keys() != after.keys():
        raise SystemExit("result files cover different cases; compare runs over the same case files")
    report = defaultdict(lambda: defaultdict(int))
    changes = []
    for key in sorted(before):
        group = key[0].split(":")[0] + ("/context" if key[1] else "")
        for path in ("full", "space"):
            old, new = before[key][path]["correct"], after[key][path]["correct"]
            report[group][f"{path}_gained"] += new and not old
            report[group][f"{path}_lost"] += old and not new
            if old != new:
                changes.append({"id": key[0], "with_context": key[1], "path": path,
                                "before": before[key][path]["text"], "after": after[key][path]["text"],
                                "now_correct": new})
        if "convert" in before[key]:
            old, new = before[key]["convert"]["rank"] or 99, after[key]["convert"]["rank"] or 99
            report[group]["convert_rank_improved"] += new < old
            report[group]["convert_rank_worsened"] += new > old
            report[group]["convert_top1_gained"] += new == 1 and old != 1
            report[group]["convert_top1_lost"] += old == 1 and new != 1
    output = {"before": str(args.before), "after": str(args.after),
              "groups": {name: dict(values) for name, values in sorted(report.items())}, "changes": changes}
    if args.output:
        write_json(args.output, output)
    print(json.dumps(output["groups"], ensure_ascii=False, indent=2))


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    run_parser = commands.add_parser("run")
    run_parser.add_argument("--cases", type=Path, action="append", default=None)
    run_parser.add_argument("--output", type=Path, required=True)
    run_parser.add_argument("--label", default="")
    run_parser.add_argument("--split", choices=("dev", "test", "all"), default="all")
    run_parser.add_argument("--limit", type=int, default=0, help="first N cases only, for smoke tests")
    run_parser.add_argument("--workers", type=int, default=4)
    run_parser.add_argument("--server", type=Path, default=ROOT / "artifacts/x64/Release/CoreTests.exe")
    run_parser.add_argument("--dictionary", type=Path, default=ROOT / "assets/commonime-unidic.bin")
    run_parser.add_argument("--language-model", type=Path, default=ROOT / "assets/commonime-language-model.bin")
    run_parser.add_argument("--linear", type=Path, default=ROOT / "assets/commonime-reranker.bin")
    run_parser.add_argument("--neural", type=Path, default=ROOT / "assets/commonime-neural-reranker.bin")
    compare_parser = commands.add_parser("compare")
    compare_parser.add_argument("before", type=Path)
    compare_parser.add_argument("after", type=Path)
    compare_parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.command == "run":
        args.cases = args.cases or [ROOT / "third_party/ajimee-bench/cases.jsonl",
                                    ROOT / "third_party/wikipedia-benchmark/cases.jsonl"]
        run(args)
    else:
        compare(args)


if __name__ == "__main__":
    main()
