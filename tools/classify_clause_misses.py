"""Classify Wikipedia clause results by why the reference is not first.

Usage (PYTHONPATH=build/python-packages;tools):
  python tools/classify_clause_misses.py <run>/results.jsonl <output.jsonl> [CoreTests.exe]

A miss whose every UniDic word converts on its own (within 48 candidates)
is a search/ranking failure; otherwise a vocabulary gap.
"""
import collections
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, "tools")
sys.stdout.reconfigure(encoding="utf-8")
from prepare_wikipedia_benchmark import analyze  # noqa: E402
from train_reranker import parse_candidates  # noqa: E402
import fugashi  # noqa: E402

results_path, output_path = Path(sys.argv[1]), Path(sys.argv[2])
cases = {json.loads(l)["id"]: json.loads(l) for l in open("third_party/wikipedia-benchmark/cases.jsonl", encoding="utf-8")}
results = [json.loads(l) for l in open(results_path, encoding="utf-8")]
results = [r for r in results if r["id"] in cases and cases[r["id"]]["kind"] == "clause"
           and r["with_context"] == bool(cases[r["id"]]["context"])]
tagger = fugashi.Tagger(f'-r nul -d "{Path.home() / "Downloads" / "unidic-cwj-202512_full"}"')
assets = [str(Path("assets", n).resolve()) for n in ("commonime-unidic.bin", "commonime-language-model.bin",
                                                      "commonime-reranker.bin", "commonime-neural-reranker.bin")]
server_path = Path(sys.argv[3]) if len(sys.argv) > 3 else Path("artifacts/x64/Release/CoreTests.exe")
server = subprocess.Popen([str(server_path.resolve()), *assets, "--reranker-server"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="ascii")
cache = {}


def reachable(reading, surface):
    """Can this single word be produced by converting its reading alone (48 candidates)?"""
    if surface == reading:
        return True
    if reading not in cache:
        server.stdin.write(reading.encode().hex() + "\t\t48\n")
        server.stdin.flush()
        cache[reading] = {c.surface for c in parse_candidates(server.stdout.readline())}
    return surface in cache[reading]


counts = collections.Counter()
rows = []
for r in results:
    case = cases[r["id"]]
    rank = r["convert"]["rank"]
    proper = "proper_noun" in case.get("tags", [])
    if rank == 1:
        counts["1位"] += 1
        continue
    if rank is not None:
        category = "候補内だが2位以下（順位）"
    else:
        tokens = analyze(tagger, case["references"][0]) or []
        missing = [(s, y) for s, y, _ in tokens if not reachable(y, s)]
        if missing:
            category = "単語単体でも出ない（語彙不足）"
        else:
            category = "単語は出るが組み合わせが候補外（探索・順位）"
        rows.append({"id": case["id"], "category": category, "proper_noun": proper, "reading": case["reading"],
                     "reference": case["references"][0], "top": r["convert"]["top"],
                     "missing_words": [f"{s}({y})" for s, y in missing] if rank is None else []})
    counts[category] += 1
    counts[category + ("・固有名詞あり" if proper else "・固有名詞なし")] += 1
server.stdin.close()
server.wait()
output_path.write_text("\n".join(json.dumps(row, ensure_ascii=False) for row in rows) + "\n", encoding="utf-8")
total = len(results)
for key, value in sorted(counts.items()):
    print(f"{key}\t{value}\t{value / total:.1%}")
print("total", total)
missing_words = collections.Counter(w for row in rows for w in row["missing_words"])
print("examples of missing words:", missing_words.most_common(25))
