#!/bin/bash
# Usage: tools/evaluate_language_model_candidates.sh NAME LANGUAGE_MODEL.bin [LINEAR.bin NEURAL.bin]
# Needs build/benchmark/continuation-dev.jsonl (tools/make_continuation_cases.py) and
# build/benchmark/regression/*.jsonl (converted earlier evaluation sets); writes build/lm/eval-NAME.
# Evaluates Wikipedia dev, continuation dev and regression sets with one LM.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/lm
name=$1; model=$2
linear=${3:-assets/commonime-reranker.bin}; neural=${4:-assets/commonime-neural-reranker.bin}
dev=build/lm/dev-cases.jsonl
python - <<'PY'
import json
with open("third_party/wikipedia-benchmark/cases.jsonl", encoding="utf-8") as source, \
     open("build/lm/dev-cases.jsonl", "w", encoding="utf-8", newline="\n") as output:
    for line in source:
        if json.loads(line)["split"] == "dev":
            output.write(line)
PY
args=(--cases "$dev" --cases build/benchmark/continuation-dev.jsonl)
for f in build/benchmark/regression/*.jsonl; do args+=(--cases "$f"); done
python tools/evaluate_conversion_benchmark.py run "${args[@]}" --server artifacts/x64/Release/CoreTests.exe \
  --language-model "$model" --linear "$linear" --neural "$neural" --output "build/lm/eval-$name" --label "$name" --workers 6 > "build/lm/eval-$name.log" 2>&1
grep -v "^[0-9]*/[0-9]*$" "build/lm/eval-$name/summary.md" | grep -v "#\|（" | head -20
