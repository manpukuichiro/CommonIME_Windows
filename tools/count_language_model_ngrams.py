#!/usr/bin/env python3
"""Count UniDic surface 1-3-grams for a corpus at Wikipedia scale.

Usage (PYTHONPATH=build/python-packages;tools):
  python tools/count_language_model_ngrams.py wikipedia build/wikipedia-corpus build/lm-counts/wikipedia
  python tools/count_language_model_ngrams.py tatoeba build/jpn_sentences_detailed.tsv.bz2 build/lm-counts/tatoeba

Tokens follow generate_language_model.py (NFKC sentence, NFKC UniDic surface,
punctuation/symbol boundaries) and additionally break chunks at whitespace,
wikitext holes (U+E000), ASCII letters/digits and surfaces over 24 characters,
none of which the converter can emit or look up.

Map: sentences are assigned to workers by CRC32, so each worker removes exact
duplicates globally; counters spill to disk shards keyed by the n-gram history.
Reduce: shards are merged with every count kept (singletons included, for
Kneser-Ney), plus counts-of-counts and continuation counts:
  1gram-continuation       N1+(. w)      distinct left neighbours of w
  2gram-continuation-NN    N1+(. w2 w3)  distinct left neighbours of w2 w3
  2gram-NN / 3gram-NN      counts sharded by history (all but the last token)
Output files are gzip TSV "key<TAB>count" with tokens joined by U+001F.
"""

from __future__ import annotations

import argparse
import bz2
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from datetime import datetime, timezone
import gzip
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys
import time
import unicodedata
import zlib

from conversion_benchmark import sha256_file

SEPARATOR = "\x1f"
HOLE = "\ue000"
SHARDS = 32
SPILL_ENTRIES = 4_000_000
UNSPLITTABLE = re.compile(r"[\s\ue000]+")
ASCII_ALNUM = re.compile(r"[0-9A-Za-z]")
DEFAULT_UNIDIC = Path.home() / "Downloads" / "unidic-cwj-202512_full"


def stable_hash(text: str) -> int:
    return zlib.crc32(text.encode("utf-8"))


def is_boundary_surface(surface: str) -> bool:
    return (not surface or len(surface) > 24 or ASCII_ALNUM.search(surface) is not None
            or all(unicodedata.category(character).startswith(("P", "S", "Z", "C"))
                   for character in surface))


def chunks(tagger, sentence: str) -> list[list[str]]:
    """Runs of countable surfaces; nothing is ever adjacent across a boundary."""
    result = []
    for piece in UNSPLITTABLE.split(unicodedata.normalize("NFKC", sentence)):
        if not piece:
            continue
        current = []
        for node in tagger(piece):
            surface = unicodedata.normalize("NFKC", node.surface)
            if is_boundary_surface(surface):
                if current:
                    result.append(current)
                current = []
            else:
                current.append(surface)
        if current:
            result.append(current)
    return result


def wikipedia_sentences(directory: Path):
    import json as _json
    for path in sorted(directory.glob("*.jsonl.gz")):
        with gzip.open(path, "rt", encoding="utf-8") as source:
            for line in source:
                for paragraph in _json.loads(line)["paragraphs"]:
                    yield from paragraph


def tatoeba_sentences(path: Path):
    with bz2.open(path, "rt", encoding="utf-8") as source:
        for line in source:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 3 and fields[1] == "jpn":
                sentence = unicodedata.normalize("NFKC", fields[2])
                if sentence and len(sentence) <= 160:
                    yield fields[2]


SUPPLEMENTAL_CORPORA = ("third_party/supplemental-corpus/sentences.jsonl",
                        "third_party/daily-corpus/sentences.jsonl")


def tatoeba_supplemental_sentences(path: Path):
    """Tatoeba plus the attributed government prose, training documents only.

    The shipped generator used the same corpora; their heldout documents stay
    out so the daily and supplemental regression sets remain unseen.
    """
    yield from tatoeba_sentences(path)
    root = Path(__file__).resolve().parents[1]
    for relative in SUPPLEMENTAL_CORPORA:
        with (root / relative).open(encoding="utf-8") as source:
            for line in source:
                record = json.loads(line)
                if record["split"] == "train":
                    yield record["text"]


CLEAN_EXTRA_CORPORA = (
    "build/clean-corpora/snow_t15_t23.jsonl",
    "build/clean-corpora/aozora_modern.jsonl",
    "build/clean-corpora/synthetic_llmjp37b.jsonl",
)


CLEAN_MODERN_CORPORA = (
    "build/clean-corpora/snow_t15_t23.jsonl",
    "build/clean-corpora/synthetic_llmjp37b.jsonl",
)


def _iter_clean_expanded(path: Path, extra_corpora: tuple[str, ...]):
    root = Path(__file__).resolve().parents[1]
    banned: set[str] = set()
    for rel in (
        "third_party/ajimee-bench/cases.jsonl",
        "build/benchmark/regression/tatoeba-general.jsonl",
    ):
        p = root / rel
        if p.is_file():
            with p.open(encoding="utf-8") as f:
                for line in f:
                    if not line.strip():
                        continue
                    for ref in json.loads(line).get("references", ()):
                        banned.add(unicodedata.normalize("NFKC", ref).strip())

    for sent in tatoeba_supplemental_sentences(path):
        if unicodedata.normalize("NFKC", sent).strip() not in banned:
            yield sent

    for relative in extra_corpora:
        p = root / relative
        if not p.is_file():
            continue
        with p.open(encoding="utf-8") as source:
            for line in source:
                if not line.strip():
                    continue
                text = json.loads(line).get("text", "")
                if text and unicodedata.normalize("NFKC", text).strip() not in banned:
                    yield text


def tatoeba_clean_expanded_sentences(path: Path):
    yield from _iter_clean_expanded(path, CLEAN_EXTRA_CORPORA)


def tatoeba_modern_expanded_sentences(path: Path):
    yield from _iter_clean_expanded(path, CLEAN_MODERN_CORPORA)


SOURCES = {"wikipedia": wikipedia_sentences, "tatoeba": tatoeba_sentences,
           "tatoeba-supplemental": tatoeba_supplemental_sentences,
           "tatoeba-clean-expanded": tatoeba_clean_expanded_sentences,
           "tatoeba-modern-expanded": tatoeba_modern_expanded_sentences}


def spill(counter: Counter, directory: Path, order: int, worker: int, number: int) -> None:
    buckets = [[] for _ in range(SHARDS)]
    for key, count in counter.items():
        history = key.rsplit(SEPARATOR, 1)[0]
        buckets[stable_hash(history) % SHARDS].append(f"{key}\t{count}\n")
    for shard, lines in enumerate(buckets):
        if lines:
            path = directory / f"spill-{order}-{shard:02d}" / f"{worker:02d}-{number:04d}.tsv.gz"
            path.parent.mkdir(parents=True, exist_ok=True)
            with gzip.open(path, "wt", encoding="utf-8", compresslevel=1) as output:
                output.writelines(lines)
    counter.clear()


def map_worker(arguments) -> dict:
    source, input_path, work, worker, workers, unidic = arguments
    import fugashi
    tagger = fugashi.Tagger(f'-r nul -d "{unidic}"')
    unigrams: Counter = Counter()
    higher = {2: Counter(), 3: Counter()}
    spills = {2: 0, 3: 0}
    seen: set[bytes] = set()
    stats = Counter()
    started = time.perf_counter()
    for sentence in SOURCES[source](input_path):
        normalized = unicodedata.normalize("NFKC", sentence).replace(HOLE, " ")
        if stable_hash(normalized) % workers != worker:
            continue
        digest = hashlib.blake2b(normalized.encode("utf-8"), digest_size=8).digest()
        if digest in seen:
            stats["duplicate_sentences"] += 1
            continue
        seen.add(digest)
        stats["sentences"] += 1
        for chunk in chunks(tagger, sentence):
            stats["chunks"] += 1
            unigrams.update(chunk)
            higher[2].update(SEPARATOR.join(chunk[i:i + 2]) for i in range(len(chunk) - 1))
            higher[3].update(SEPARATOR.join(chunk[i:i + 3]) for i in range(len(chunk) - 2))
        for order, counter in higher.items():
            if len(counter) >= SPILL_ENTRIES:
                spill(counter, work, order, worker, spills[order])
                spills[order] += 1
        if stats["sentences"] % 200_000 == 0:
            print(json.dumps({"worker": worker, "sentences": stats["sentences"],
                              "seconds": round(time.perf_counter() - started)}), flush=True)
    for order, counter in higher.items():
        spill(counter, work, order, worker, spills[order])
    path = work / "unigram-partial" / f"{worker:02d}.tsv.gz"
    path.parent.mkdir(parents=True, exist_ok=True)
    with gzip.open(path, "wt", encoding="utf-8", compresslevel=1) as output:
        output.writelines(f"{key}\t{count}\n" for key, count in unigrams.items())
    stats["tokens"] = sum(unigrams.values())
    stats["seconds"] = round(time.perf_counter() - started)
    return dict(stats)


def read_counts(paths):
    counter: Counter = Counter()
    for path in paths:
        with gzip.open(path, "rt", encoding="utf-8") as source:
            for line in source:
                key, _, count = line.rstrip("\n").rpartition("\t")
                counter[key] += int(count)
    return counter


def write_counts(path: Path, counter: Counter) -> None:
    with gzip.open(path, "wt", encoding="utf-8", compresslevel=6) as output:
        output.writelines(f"{key}\t{counter[key]}\n" for key in sorted(counter))


def counts_of_counts(counter: Counter) -> dict:
    histogram = Counter(min(count, 5) for count in counter.values())
    return {f"n{k}": histogram.get(k, 0) for k in range(1, 5)} | {"n5_or_more": histogram.get(5, 0)}


def reduce_shard(arguments) -> dict:
    """Merge one history shard; also spill continuation keys for a second pass."""
    work, output, order, shard = arguments
    counter = read_counts(sorted((work / f"spill-{order}-{shard:02d}").glob("*.tsv.gz")))
    write_counts(output / f"{order}gram-{shard:02d}.tsv.gz", counter)
    result = {"order": order, "shard": shard, "distinct": len(counter),
              "total": sum(counter.values()), "counts_of_counts": counts_of_counts(counter)}
    if order == 2:
        # N1+(. w): each distinct bigram is one left neighbour of its last token.
        continuation = Counter(key.rpartition(SEPARATOR)[2] for key in counter)
        path = work / "continuation-1" / f"{shard:02d}.tsv.gz"
        path.parent.mkdir(parents=True, exist_ok=True)
        with gzip.open(path, "wt", encoding="utf-8", compresslevel=1) as sink:
            sink.writelines(f"{key}\t{count}\n" for key, count in continuation.items())
    else:
        # N1+(. w2 w3) can have as many keys as all bigrams: spill by suffix
        # so a second parallel pass merges each suffix shard independently.
        continuation = Counter(key.partition(SEPARATOR)[2] for key in counter)
        buckets = [[] for _ in range(SHARDS)]
        for key, count in continuation.items():
            buckets[stable_hash(key) % SHARDS].append(f"{key}\t{count}\n")
        for bucket, lines in enumerate(buckets):
            path = work / f"continuation-2-{bucket:02d}" / f"{shard:02d}.tsv.gz"
            path.parent.mkdir(parents=True, exist_ok=True)
            with gzip.open(path, "wt", encoding="utf-8", compresslevel=1) as sink:
                sink.writelines(lines)
    return result


def reduce_continuation(arguments) -> int:
    work, output, bucket = arguments
    counter = read_counts(sorted((work / f"continuation-2-{bucket:02d}").glob("*.tsv.gz")))
    write_counts(output / f"2gram-continuation-{bucket:02d}.tsv.gz", counter)
    return len(counter)


def count(args) -> None:
    if args.output.exists() and any(args.output.iterdir()):
        raise SystemExit(f"{args.output} is not empty; counts are never overwritten")
    work = args.output / "work"
    work.mkdir(parents=True)
    started = datetime.now(timezone.utc)
    jobs = [(args.source, args.input, work, worker, args.workers, str(args.unidic))
            for worker in range(args.workers)]
    with ProcessPoolExecutor(args.workers) as pool:
        map_stats = list(pool.map(map_worker, jobs))
    totals = Counter()
    for stats in map_stats:
        totals.update(stats)
    unigrams = read_counts(sorted((work / "unigram-partial").glob("*.tsv.gz")))
    write_counts(args.output / "1gram.tsv.gz", unigrams)
    shards = [(work, args.output, order, shard) for order in (2, 3) for shard in range(SHARDS)]
    with ProcessPoolExecutor(args.reduce_workers) as pool:
        reduced = list(pool.map(reduce_shard, shards))
        continuation_bigrams = sum(pool.map(
            reduce_continuation, [(work, args.output, bucket) for bucket in range(SHARDS)]))
    continuation_unigrams = read_counts(sorted((work / "continuation-1").glob("*.tsv.gz")))
    write_counts(args.output / "1gram-continuation.tsv.gz", continuation_unigrams)
    orders = {}
    for order in (2, 3):
        rows = [row for row in reduced if row["order"] == order]
        histogram = Counter()
        for row in rows:
            histogram.update(row["counts_of_counts"])
        orders[str(order)] = {"distinct": sum(row["distinct"] for row in rows),
                              "total": sum(row["total"] for row in rows),
                              "counts_of_counts": dict(histogram)}
    orders["1"] = {"distinct": len(unigrams), "total": sum(unigrams.values()),
                   "counts_of_counts": counts_of_counts(unigrams)}
    if not args.keep_work:
        shutil.rmtree(work)
    manifest = {
        "source": args.source, "input": str(args.input),
        "input_sha256": (sha256_file(args.input) if args.input.is_file() else
                         {path.name: sha256_file(path) for path in sorted(args.input.glob("*.jsonl.gz"))}),
        "unidic": str(args.unidic), "workers": args.workers, "shards": SHARDS,
        "started_utc": started.isoformat(), "finished_utc": datetime.now(timezone.utc).isoformat(),
        "script_sha256": sha256_file(Path(__file__)),
        "token_rules": "NFKC sentence split at whitespace/U+E000; NFKC UniDic surface; boundary at "
                       "punctuation/symbol/separator/other categories, ASCII letters or digits, >24 chars",
        "map_totals": dict(totals), "orders": orders,
        "continuation": {"unigram_distinct": len(continuation_unigrams),
                         "bigram_distinct": continuation_bigrams},
    }
    (args.output / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps({"map_totals": dict(totals), "orders": orders}, ensure_ascii=False))


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", choices=sorted(SOURCES))
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--unidic", type=Path, default=DEFAULT_UNIDIC)
    parser.add_argument("--workers", type=int, default=12)
    parser.add_argument("--reduce-workers", type=int, default=8)
    parser.add_argument("--keep-work", action="store_true")
    count(parser.parse_args())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
