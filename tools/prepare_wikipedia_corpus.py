#!/usr/bin/env python3
"""Extract a language-model training corpus from a pinned Japanese Wikipedia dump.

Input: the split pages-articles dump parts and their dumpstatus.json, e.g.
  <USERPROFILE>\\Downloads\\jawiki-20261001\\
Output (not committed; several GB): build/wikipedia-corpus/
  <part>.jsonl.gz  one article per line: pageid, revid, title, paragraphs
  manifest.json    dump SHA-1s, counts, exclusions, script hash

Evaluation data never reaches training:
  * pages listed in third_party/wikipedia-benchmark/excluded_page_ids.txt
  * any sentence equal to a sentence of those pages (NFKC, spaces removed)
  * sentences near-identical (character 3-gram Jaccard >= 0.8) to an
    AJIMEE-Bench original_text or a Wikipedia benchmark sentence reference

Wikitext is cleaned exactly like the benchmark. A REMOVED marker (template,
file, link or tag hole) stays in the text; tokenization treats it as a
boundary, so no n-gram spans a hole.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from datetime import datetime, timezone
import bz2
import gzip
import hashlib
import json
from pathlib import Path
import re
import sys
import unicodedata
import xml.etree.ElementTree as ElementTree

from conversion_benchmark import sha256_file
from prepare_wikipedia_benchmark import (REMOVED, article_sentences, read_snapshot)

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DUMP = Path.home() / "Downloads" / "jawiki-20261001"
DEFAULT_OUTPUT = ROOT / "build" / "wikipedia-corpus"
BENCHMARK = ROOT / "third_party" / "wikipedia-benchmark"
AJIMEE = ROOT / "third_party" / "ajimee-bench" / "evaluation_items.json"
NEAR_DUPLICATE_JACCARD = 0.8
DISAMBIGUATION = re.compile(r"\{\{\s*(?:aimai|曖昧さ回避|人名の曖昧さ回避|地名の曖昧さ回避|同名の)", re.I)
JAPANESE = re.compile(r"[\u3041-\u3096\u30a1-\u30fa\u4e00-\u9fff]")
URL = re.compile(r"https?://|www\.", re.I)


def normalize(text: str) -> str:
    return re.sub(r"\s+", "", unicodedata.normalize("NFKC", text.replace(REMOVED, "")))


def trigrams(text: str) -> set[str]:
    return {text[index:index + 3] for index in range(len(text) - 2)}


class Exclusions:
    """Exact and near-duplicate filters built from evaluation data only."""

    def __init__(self, page_ids: set[int], exact: set[str], references: list[str]):
        self.page_ids = page_ids
        self.exact = exact
        self.references = [trigrams(reference) for reference in references]
        index = defaultdict(list)
        for number, grams in enumerate(self.references):
            for gram in grams:
                index[gram].append(number)
        # Very common trigrams (である, した。) would make every lookup slow and
        # never decide a near-duplicate on their own.
        self.index = {gram: refs for gram, refs in index.items() if len(refs) <= 50}

    @classmethod
    def load(cls) -> "Exclusions":
        page_ids = {int(line) for line in (BENCHMARK / "excluded_page_ids.txt").read_text().split()}
        exact = set()
        for article in read_snapshot(BENCHMARK / "articles.jsonl.gz"):
            for paragraph in article_sentences(article["wikitext"]):
                exact.update(normalize(sentence) for sentence in paragraph)
        references = [normalize(item["original_text"])
                      for item in json.loads(AJIMEE.read_text(encoding="utf-8"))]
        for line in (BENCHMARK / "cases.jsonl").read_text(encoding="utf-8").splitlines():
            case = json.loads(line)
            if case["kind"] == "sentence":
                references.append(normalize(case["references"][0]))
        exact.update(references)
        exact.discard("")
        return cls(page_ids, exact, [reference for reference in references if len(reference) >= 3])

    def reason(self, sentence: str) -> str | None:
        key = normalize(sentence)
        if key in self.exact:
            return "exact"
        grams = trigrams(key)
        if not grams:
            return None
        shared = Counter(number for gram in grams for number in self.index.get(gram, ()))
        for number, count in shared.items():
            reference = self.references[number]
            # Jaccard >= t needs |shared| >= t * max(|a|, |b|); skip cheap misses first.
            if count < NEAR_DUPLICATE_JACCARD * max(len(grams), len(reference)) * 0.5:
                continue
            union = len(grams | reference)
            if union and len(grams & reference) / union >= NEAR_DUPLICATE_JACCARD:
                return "near_duplicate"
        return None


def usable(sentence: str) -> bool:
    visible = sentence.replace(REMOVED, "")
    return (4 <= len(visible) <= 300 and not URL.search(visible)
            and len(JAPANESE.findall(visible)) >= len(visible) * 0.5)


def pages(path: Path):
    """Yield (pageid, revid, title, wikitext) for namespace-0, non-redirect pages."""
    with bz2.open(path, "rb") as source:
        for _, element in ElementTree.iterparse(source, events=("end",)):
            if element.tag.rsplit("}", 1)[-1] != "page":
                continue
            fields = {child.tag.rsplit("}", 1)[-1]: child for child in element}
            revision = fields.get("revision")
            if (fields.get("ns") is not None and fields["ns"].text == "0"
                    and "redirect" not in fields and revision is not None):
                revision_fields = {child.tag.rsplit("}", 1)[-1]: child for child in revision}
                text = revision_fields.get("text")
                yield (int(fields["id"].text), int(revision_fields["id"].text),
                       fields["title"].text, text.text if text is not None and text.text else "")
            element.clear()


def sha1_file(path: Path) -> str:
    digest = hashlib.sha1()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def extract_part(arguments) -> dict:
    path, expected_sha1, output = arguments
    actual = sha1_file(path)
    if actual != expected_sha1:
        raise ValueError(f"{path.name}: SHA-1 {actual} differs from dumpstatus {expected_sha1}")
    exclusions = Exclusions.load()
    stats = Counter()
    target = output / (path.name.removesuffix(".bz2") + ".jsonl.gz")
    temporary = target.with_suffix(".tmp")
    with gzip.GzipFile(temporary, "wb", mtime=0) as sink:
        for pageid, revid, title, wikitext in pages(path):
            stats["pages"] += 1
            if pageid in exclusions.page_ids:
                stats["excluded_benchmark_pages"] += 1
                continue
            if DISAMBIGUATION.search(wikitext):
                stats["skipped_disambiguation"] += 1
                continue
            paragraphs = []
            for paragraph in article_sentences(wikitext):
                kept = []
                for sentence in paragraph:
                    if not usable(sentence):
                        stats["sentences_unusable"] += 1
                        continue
                    reason = exclusions.reason(sentence)
                    if reason:
                        stats[f"sentences_excluded_{reason}"] += 1
                        continue
                    kept.append(sentence)
                if kept:
                    paragraphs.append(kept)
            if not paragraphs:
                stats["skipped_without_sentences"] += 1
                continue
            stats["articles"] += 1
            stats["sentences"] += sum(map(len, paragraphs))
            stats["characters"] += sum(len(sentence) for paragraph in paragraphs for sentence in paragraph)
            sink.write((json.dumps({"pageid": pageid, "revid": revid, "title": title,
                                    "paragraphs": paragraphs}, ensure_ascii=False) + "\n").encode("utf-8"))
    temporary.replace(target)
    return {"part": path.name, "sha1": actual, "output": target.name,
            "output_sha256": sha256_file(target), **stats}


def extract(args) -> None:
    status = json.loads((args.dump / "dumpstatus.json").read_text(encoding="utf-8"))
    files = status["jobs"]["articlesdump"]["files"]
    args.output.mkdir(parents=True, exist_ok=True)
    jobs = [(args.dump / name, info["sha1"], args.output) for name, info in sorted(files.items())]
    missing = [str(path) for path, _, _ in jobs if not path.is_file()]
    if missing:
        raise SystemExit(f"missing dump parts: {missing}")
    started = datetime.now(timezone.utc)
    with ProcessPoolExecutor(min(args.workers, len(jobs))) as pool:
        parts = []
        for result in pool.map(extract_part, jobs):
            parts.append(result)
            print(json.dumps(result, ensure_ascii=False), flush=True)
    totals = Counter()
    for part in parts:
        totals.update({key: value for key, value in part.items() if isinstance(value, int)})
    exclusions = Exclusions.load()
    manifest = {
        "source": "Japanese Wikipedia pages-articles dump", "dump": status["jobs"]["articlesdump"]["files"],
        "dump_url": "https://dumps.wikimedia.org/jawiki/",
        "license": "CC BY-SA 4.0", "license_url": "https://creativecommons.org/licenses/by-sa/4.0/",
        "started_utc": started.isoformat(), "finished_utc": datetime.now(timezone.utc).isoformat(),
        "script_sha256": sha256_file(Path(__file__)),
        "cleaner_sha256": sha256_file(Path(__file__).with_name("prepare_wikipedia_benchmark.py")),
        "exclusion_inputs": {
            "benchmark_page_ids": len(exclusions.page_ids), "exact_sentences": len(exclusions.exact),
            "near_duplicate_references": len(exclusions.references),
            "near_duplicate_jaccard": NEAR_DUPLICATE_JACCARD,
            "excluded_page_ids_sha256": sha256_file(BENCHMARK / "excluded_page_ids.txt"),
            "benchmark_snapshot_sha256": sha256_file(BENCHMARK / "articles.jsonl.gz"),
            "ajimee_items_sha256": sha256_file(AJIMEE),
        },
        "totals": dict(totals), "parts": parts,
    }
    (args.output / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps({"totals": dict(totals)}, ensure_ascii=False))


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dump", type=Path, default=DEFAULT_DUMP)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--workers", type=int, default=7)
    extract(parser.parse_args())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
