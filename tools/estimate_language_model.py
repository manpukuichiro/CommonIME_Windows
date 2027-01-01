#!/usr/bin/env python3
"""Estimate a CommonIME language model (format v2) from n-gram count directories.

Usage (PYTHONPATH=tools):
  python tools/estimate_language_model.py build/lm-counts/wikipedia build/lm-counts/tatoeba \\
      build/lm/kn-l050-1m.bin --mix 0.5 --budget 1000000

Inputs are directories written by count_language_model_ngrams.py.

Runtime contract (KanaKanjiConverter::LanguageModelAdjustment), lower is better:
  score(w | u v) = U(w) + A, A = trigram record, else bigram record, else 0
  U(w) = clamp(350 * (-ln P(w) - 10.5), -1800, 2500); unknown words cost 2500
  A    = clamp(-700 * ln(P(w | history) / P(w)), -4500, 2000)
These scales match generate_language_model.py so hand-tuned costs keep their
balance.

--scoring kn (default): interpolated modified Kneser-Ney per corpus,
  P(w | u v) mixed as mix * P_first + (1 - mix) * P_second at every order.
--scoring legacy: generate_language_model.py's formulas on summed counts,
  to separate the data effect from the smoothing effect.

Records are chosen within --budget (bigrams plus trigrams) by expected count
times the gap between the record and what the runtime would fall back to
without it. Manual boosts and collocation frames are applied afterwards, as
in generate_language_model.py.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timezone
import gzip
import hashlib
import heapq
import json
import math
from pathlib import Path
import struct
import sys
import time

from count_language_model_ngrams import SEPARATOR, SHARDS
from conversion_benchmark import sha256_file
from generate_language_model import MAGIC, VERSION, apply_boosts, apply_collocations, clamp

TOOLS = Path(__file__).resolve().parent
UNKNOWN_UNIGRAM = 2500
BACKOFF_VERSION = 4
SOURCE_LICENSES = {
    "wikipedia": "CC BY-SA 4.0 (Japanese Wikipedia contributors); the derived model is offered under the same terms",
    "tatoeba": "CC BY 2.0 FR; individual sentences may specify another license",
    "tatoeba-supplemental": "Tatoeba: CC BY 2.0 FR (individual sentences may differ); "
                            "government prose training documents: PDL-1.0",
}


def source_record(directory: Path, role: str) -> dict:
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    source = manifest.get("source", directory.name)
    totals = manifest.get("map_totals", {})
    return {"role": role, "source": source, "counts": str(directory),
            "sentences": totals.get("sentences"), "tokens": totals.get("tokens"),
            "license": SOURCE_LICENSES.get(source, "see the count manifest"),
            "manifest_sha256": sha256_file(directory / "manifest.json")}


def read_counts(path: Path) -> dict[str, int]:
    counts = {}
    with gzip.open(path, "rt", encoding="utf-8") as source:
        for line in source:
            key, _, value = line.rstrip("\n").rpartition("\t")
            counts[key] = int(value)
    return counts


def iterate_counts(path: Path):
    with gzip.open(path, "rt", encoding="utf-8") as source:
        for line in source:
            key, _, value = line.rstrip("\n").rpartition("\t")
            yield key, int(value)


def discounts(counts_of_counts) -> tuple[float, float, float]:
    """Modified Kneser-Ney D1, D2, D3+ (Chen and Goodman)."""
    n1, n2, n3, n4 = (max(counts_of_counts.get(f"n{k}", 0), 1) for k in range(1, 5))
    y = n1 / (n1 + 2 * n2)
    return (max(1 - 2 * y * n2 / n1, 0.05), max(2 - 3 * y * n3 / n2, 0.05), max(3 - 4 * y * n4 / n3, 0.05))


def discount(d, count: int) -> float:
    return d[0] if count == 1 else d[1] if count == 2 else d[2]


def histogram(values) -> dict:
    counter = Counter(min(value, 4) for value in values)
    return {f"n{k}": counter.get(k, 0) for k in range(1, 5)}


class HistoryStats:
    """c(h .) and the number of continuations seen once, twice, three+ times."""
    __slots__ = ("total", "n1", "n2", "n3")

    def __init__(self):
        self.total = self.n1 = self.n2 = self.n3 = 0

    def add(self, count: int) -> None:
        self.total += count
        if count == 1:
            self.n1 += 1
        elif count == 2:
            self.n2 += 1
        else:
            self.n3 += 1

    def gamma(self, d) -> float:
        return (d[0] * self.n1 + d[1] * self.n2 + d[2] * self.n3) / self.total


class CorpusModel:
    """Interpolated modified Kneser-Ney for one corpus.

    Highest orders (bigram, trigram) discount raw counts; the bigram used for
    trigram backoff and the unigram distribution use continuation counts.
    """

    def __init__(self, directory: Path, log=print):
        self.directory = directory
        manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
        self.manifest = manifest
        log(f"loading {directory.name} unigrams")
        self.unigrams = read_counts(directory / "1gram.tsv.gz")
        self.tokens = sum(self.unigrams.values())
        continuation = read_counts(directory / "1gram-continuation.tsv.gz")
        self.continuation_total = sum(continuation.values())
        # Lowest order: continuation unigram, interpolated with a uniform floor so
        # a word seen only at chunk starts keeps a finite probability.
        vocabulary = len(self.unigrams) + 1
        d = discounts(histogram(continuation.values()))
        kept = sum(discount(d, value) for value in continuation.values())
        self.unigram_floor = kept / self.continuation_total / vocabulary
        self.p1 = {word: max(value - discount(d, value), 0) / self.continuation_total + self.unigram_floor
                   for word, value in continuation.items()}
        self.p1_unknown = self.unigram_floor
        log(f"loading {directory.name} bigram continuations")
        self.bigram_continuation = {}
        for path in sorted(directory.glob("2gram-continuation-*.tsv.gz")):
            self.bigram_continuation.update(read_counts(path))
        stats = defaultdict(HistoryStats)
        for key, value in self.bigram_continuation.items():
            stats[key.partition(SEPARATOR)[0]].add(value)
        self.continuation_history = dict(stats)
        self.continuation_discount = discounts(histogram(self.bigram_continuation.values()))
        self.bigram_discount = discounts(manifest["orders"]["2"]["counts_of_counts"])
        self.trigram_discount = discounts(manifest["orders"]["3"]["counts_of_counts"])
        self.bigram_history: dict[str, HistoryStats] = {}
        self.bigrams: dict[str, int] = {}

    def raw_unigram(self, word: str) -> float:
        """Smoothed relative frequency, the runtime U(w) prior."""
        return (self.unigrams.get(word, 0) + 0.1) / (self.tokens + 0.1 * len(self.unigrams))

    def p1_of(self, word: str) -> float:
        return self.p1.get(word, self.p1_unknown)

    def p2_continuation(self, previous: str, word: str) -> float:
        stats = self.continuation_history.get(previous)
        if stats is None:
            return self.p1_of(word)
        value = self.bigram_continuation.get(previous + SEPARATOR + word, 0)
        d = self.continuation_discount
        return ((max(value - discount(d, value), 0) if value else 0) / stats.total
                + stats.gamma(d) * self.p1_of(word))

    def load_bigrams(self) -> None:
        """All bigram counts with per-history statistics (top-order bigram model)."""
        stats = defaultdict(HistoryStats)
        for shard in range(SHARDS):
            for key, value in iterate_counts(self.directory / f"2gram-{shard:02d}.tsv.gz"):
                self.bigrams[key] = value
                stats[key.partition(SEPARATOR)[0]].add(value)
        self.bigram_history = dict(stats)

    def p2(self, previous: str, word: str) -> float:
        stats = self.bigram_history.get(previous)
        if stats is None:
            return self.p1_of(word)
        value = self.bigrams.get(previous + SEPARATOR + word, 0)
        d = self.bigram_discount
        return ((max(value - discount(d, value), 0) if value else 0) / stats.total
                + stats.gamma(d) * self.p1_of(word))

    def p3(self, history_stats: HistoryStats | None, value: int, previous: str, word: str) -> float:
        lower = self.p2_continuation(previous, word)
        if history_stats is None:
            return lower
        d = self.trigram_discount
        return ((max(value - discount(d, value), 0) if value else 0) / history_stats.total
                + history_stats.gamma(d) * lower)


def load_trigram_shard(directory: Path, shard: int):
    """History -> (stats, {word: count}) for one history shard."""
    grouped: dict[str, tuple[HistoryStats, dict[str, int]]] = {}
    for key, value in iterate_counts(directory / f"3gram-{shard:02d}.tsv.gz"):
        history, _, word = key.rpartition(SEPARATOR)
        entry = grouped.get(history)
        if entry is None:
            entry = grouped[history] = (HistoryStats(), {})
        entry[0].add(value)
        entry[1][word] = value
    return grouped


def unigram_adjustment(probability: float) -> int:
    return clamp(round(350 * (-math.log(probability) - 10.5)), -1800, 2500)


def association(conditional: float, prior: float) -> int:
    return clamp(round(-700 * math.log(max(conditional, 1e-12) / max(prior, 1e-12))), -4500, 2000)


class Mixture:
    def __init__(self, first: CorpusModel, second: CorpusModel, mix: float):
        self.first, self.second, self.mix = first, second, mix

    def combine(self, a: float, b: float) -> float:
        return self.mix * a + (1 - self.mix) * b

    def prior(self, word: str) -> float:
        return self.combine(self.first.raw_unigram(word), self.second.raw_unigram(word))

    def weight(self, first_count: int, second_count: int, order_totals) -> float:
        """Expected relative frequency of an n-gram under the mixture."""
        return self.combine(first_count / order_totals[0], second_count / order_totals[1])


def select(candidates, budget: int):
    """Keep the budget's highest (weight * |record - fallback|) rows."""
    return heapq.nlargest(budget, candidates, key=lambda row: row[0])


def estimate_kn(args, log):
    first = CorpusModel(args.first, log)
    second = CorpusModel(args.second, log)
    mixture = Mixture(first, second, args.mix)
    totals2 = (first.manifest["orders"]["2"]["total"], second.manifest["orders"]["2"]["total"])
    totals3 = (first.manifest["orders"]["3"]["total"], second.manifest["orders"]["3"]["total"])
    totals1 = (first.tokens, second.tokens)

    vocabulary = Counter()
    for model, total in ((first, first.tokens), (second, second.tokens)):
        share = args.mix if model is first else 1 - args.mix
        for word, value in model.unigrams.items():
            vocabulary[word] += share * value / total
    unigram_rows = []
    minimum_weight = args.minimum_count / max(totals1)
    for word, weight in vocabulary.items():
        if weight >= minimum_weight and len(word.encode("utf-8")) <= 0xFFFF:
            unigram_rows.append((weight, word))
    unigram_rows = heapq.nlargest(args.unigram_limit, unigram_rows)
    unigram_mix = args.mix if args.unigram_mix is None else args.unigram_mix
    # Like generate_language_model.py --preserve-primary-unigrams: added domain
    # prose may teach word relations without redefining everyday word frequency.
    prior_second = CorpusModel(args.unigram_second, log) if args.unigram_second else second
    unigram_prior = Mixture(first, prior_second, unigram_mix).prior
    unigram_records = sorted((word.encode("utf-8"), unigram_adjustment(unigram_prior(word)), 0)
                             for _, word in unigram_rows)
    del vocabulary

    log("loading bigram tables")
    first.load_bigrams()
    second.load_bigrams()
    unigram_bow: dict[bytes, int] = {}
    if getattr(args, "backoff", False):
        for key_bytes, _, _ in unigram_records:
            word = key_bytes.decode("utf-8")
            s1 = first.bigram_history.get(word)
            s2 = second.bigram_history.get(word)
            g1 = s1.gamma(first.bigram_discount) if s1 is not None else 1.0
            g2 = s2.gamma(second.bigram_discount) if s2 is not None else 1.0
            gamma_bar = mixture.combine(g1, g2)
            unigram_bow[key_bytes] = clamp(round(-700.0 * math.log(max(gamma_bar, 1e-4))), 0, 2500)
    bigram_candidates = []
    keys = {key for key, value in first.bigrams.items() if value >= args.minimum_count}
    keys.update(key for key, value in second.bigrams.items() if value >= args.minimum_count)
    log(f"scoring {len(keys)} bigram candidates")
    bow_scale_ratio = (getattr(args, "bow_scale_percent", 50) / 100.0) if getattr(args, "backoff", False) else 0.0
    for key in keys:
        previous, _, word = key.partition(SEPARATOR)
        conditional = mixture.combine(first.p2(previous, word), second.p2(previous, word))
        record = association(conditional, mixture.prior(word))
        fallback_bi = round(unigram_bow.get(previous.encode("utf-8"), 0) * bow_scale_ratio) if bow_scale_ratio else 0
        weight = mixture.weight(first.bigrams.get(key, 0), second.bigrams.get(key, 0), totals2)
        bigram_candidates.append((weight * abs(record - fallback_bi), key, record))
    del keys
    budget2 = round(args.budget * args.bigram_share)
    chosen2 = select(bigram_candidates, budget2)
    del bigram_candidates
    kept_bigrams = {key: record for _, key, record in chosen2}
    bigram_records = sorted((key.encode("utf-8"), record, 0) for _, key, record in chosen2)
    first.bigrams.clear()
    second.bigrams.clear()

    bigram_bow: dict[bytes, int] = {}
    trigram_candidates = []
    budget3 = args.budget - len(bigram_records)
    for shard in range(SHARDS):
        started = time.perf_counter()
        first_shard = load_trigram_shard(first.directory, shard)
        second_shard = load_trigram_shard(second.directory, shard)
        histories = set(first_shard) | set(second_shard)
        for history in histories:
            first_entry = first_shard.get(history)
            second_entry = second_shard.get(history)
            history_bow = 0
            if getattr(args, "backoff", False) and history in kept_bigrams:
                g1 = first_entry[0].gamma(first.trigram_discount) if first_entry else 1.0
                g2 = second_entry[0].gamma(second.trigram_discount) if second_entry else 1.0
                gamma_bar = mixture.combine(g1, g2)
                history_bow = clamp(round(-700.0 * math.log(max(gamma_bar, 1e-4))), 0, 2500)
                bigram_bow[history.encode("utf-8")] = history_bow
            words = set()
            if first_entry:
                words.update(word for word, value in first_entry[1].items() if value >= args.minimum_count)
            if second_entry:
                words.update(word for word, value in second_entry[1].items() if value >= args.minimum_count)
            if not words:
                continue
            previous = history.partition(SEPARATOR)[2]
            for word in words:
                first_value = first_entry[1].get(word, 0) if first_entry else 0
                second_value = second_entry[1].get(word, 0) if second_entry else 0
                conditional = mixture.combine(
                    first.p3(first_entry[0] if first_entry else None, first_value, previous, word),
                    second.p3(second_entry[0] if second_entry else None, second_value, previous, word))
                record = association(conditional, mixture.prior(word))
                bi_key = previous + SEPARATOR + word
                if bi_key in kept_bigrams:
                    fallback = kept_bigrams[bi_key] + round(history_bow * bow_scale_ratio)
                elif bow_scale_ratio:
                    fallback = round(unigram_bow.get(previous.encode("utf-8"), 0) * bow_scale_ratio)
                else:
                    fallback = 0
                weight = mixture.weight(first_value, second_value, totals3)
                gap = abs(record - fallback)
                if gap:
                    item = (weight * gap, history + SEPARATOR + word, record)
                    if len(trigram_candidates) < budget3:
                        heapq.heappush(trigram_candidates, item)
                    elif item > trigram_candidates[0]:
                        heapq.heapreplace(trigram_candidates, item)
        log(f"trigram shard {shard:02d}: {len(histories)} histories, "
            f"{time.perf_counter() - started:.0f}s, kept {len(trigram_candidates)}")
    trigram_records = sorted((key.encode("utf-8"), record, 0) for _, key, record in trigram_candidates)
    if getattr(args, "backoff", False):
        return unigram_records, bigram_records, trigram_records, unigram_bow, bigram_bow
    return unigram_records, bigram_records, trigram_records


def estimate_legacy(args, log):
    """generate_language_model.py's scoring on summed counts with the same caps."""
    from generate_language_model import select_ngrams, select_unigrams
    unigrams = Counter()
    for directory in (args.first, args.second):
        unigrams.update(read_counts(directory / "1gram.tsv.gz"))
    total = sum(unigrams.values())
    bigrams = Counter()
    for directory in (args.first, args.second):
        for shard in range(SHARDS):
            for key, value in iterate_counts(directory / f"2gram-{shard:02d}.tsv.gz"):
                if value >= 1:
                    bigrams[key] += value
    log("selecting legacy unigrams/bigrams")
    unigram_records = select_unigrams(unigrams, total, args.unigram_limit, args.minimum_count)
    frequent2 = Counter(dict(heapq.nlargest(args.legacy_limit, bigrams.items(), key=lambda item: item[1])))
    bigram_records = select_ngrams(frequent2, unigrams, bigrams, total, args.legacy_limit,
                                   args.minimum_count, False)
    trigrams = []
    for shard in range(SHARDS):
        shard_counts = Counter()
        for directory in (args.first, args.second):
            for key, value in iterate_counts(directory / f"3gram-{shard:02d}.tsv.gz"):
                shard_counts[key] += value
        trigrams.extend(heapq.nlargest(args.legacy_limit, shard_counts.items(), key=lambda item: item[1]))
    frequent3 = Counter(dict(heapq.nlargest(args.legacy_limit, trigrams, key=lambda item: item[1])))
    trigram_records = select_ngrams(frequent3, unigrams, bigrams, total, args.legacy_limit,
                                    args.minimum_count, True)
    return unigram_records, bigram_records, trigram_records


def write_model(
    path: Path,
    unigram_records,
    bigram_records,
    trigram_records,
    unigram_bow=None,
    bigram_bow=None,
    bow_scale_percent: int = 50,
) -> bytes:
    use_backoff = unigram_bow is not None and bigram_bow is not None
    version = BACKOFF_VERSION if use_backoff else VERSION
    extra = bow_scale_percent if use_backoff else 0
    records = unigram_records + bigram_records + trigram_records
    header_size = 28
    output = bytearray(MAGIC)
    output += struct.pack("<IIIII", version, len(unigram_records), len(bigram_records), len(trigram_records), extra)
    output += b"\0" * (len(records) * 4)
    unigram_end = len(unigram_records)
    bigram_end = unigram_end + len(bigram_records)
    for index, (key, adjustment, _count) in enumerate(records):
        struct.pack_into("<I", output, header_size + index * 4, len(output))
        if use_backoff and index < unigram_end:
            output += struct.pack("<Hhh", len(key), adjustment, unigram_bow.get(key, 0))
        elif use_backoff and index < bigram_end:
            output += struct.pack("<Hhh", len(key), adjustment, bigram_bow.get(key, 0))
        else:
            output += struct.pack("<Hh", len(key), adjustment)
        output += key
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(output)
    return bytes(output)


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("first", type=Path, help="count directory weighted by --mix (Wikipedia)")
    parser.add_argument("second", type=Path, help="count directory weighted by 1 - --mix (Tatoeba)")
    parser.add_argument("output", type=Path)
    parser.add_argument("--scoring", choices=("kn", "legacy"), default="kn")
    parser.add_argument("--mix", type=float, default=0.5)
    parser.add_argument("--unigram-mix", type=float, default=None,
                        help="weight of the first corpus in the word prior U(w) only; defaults to --mix. "
                             "Associations keep --mix. Lower values keep everyday word priors when "
                             "no bigram/trigram record applies.")
    parser.add_argument("--unigram-second", type=Path, default=None,
                        help="count directory replacing the second corpus in the word prior only")
    parser.add_argument("--budget", type=int, default=1_000_000, help="bigram plus trigram records")
    parser.add_argument("--bigram-share", type=float, default=0.4)
    parser.add_argument("--unigram-limit", type=int, default=300_000)
    parser.add_argument("--minimum-count", type=int, default=2)
    parser.add_argument("--legacy-limit", type=int, default=120_000)
    parser.add_argument("--boosts", type=Path, default=TOOLS / "language_model_boosts.tsv")
    parser.add_argument("--collocations", type=Path, default=TOOLS / "language_model_collocations.json")
    parser.add_argument("--backoff", action="store_true",
                        help="write format v4 with Kneser-Ney backoff weights on unigrams and bigrams")
    parser.add_argument("--bow-scale-percent", type=int, default=50,
                        help="runtime scaling percent for stored backoff weights in format v4")
    args = parser.parse_args()
    if not 0 <= args.mix <= 1:
        raise SystemExit("--mix must be between 0 and 1")
    started = time.perf_counter()

    def log(message):
        print(f"[{time.perf_counter() - started:6.0f}s] {message}", flush=True)

    unigram_bow = bigram_bow = None
    if args.scoring == "kn":
        result = estimate_kn(args, log)
        if args.backoff:
            unigram_records, bigram_records, trigram_records, unigram_bow, bigram_bow = result
        else:
            unigram_records, bigram_records, trigram_records = result
    else:
        unigram_records, bigram_records, trigram_records = estimate_legacy(args, log)
    unigram_records = apply_boosts(unigram_records, args.boosts, 1)
    bigram_records = apply_collocations(apply_boosts(bigram_records, args.boosts, 2), args.collocations, 2)
    trigram_records = apply_collocations(apply_boosts(trigram_records, args.boosts, 3), args.collocations, 3)
    data = write_model(
        args.output, unigram_records, bigram_records, trigram_records,
        unigram_bow, bigram_bow, args.bow_scale_percent)
    metadata = {
        "format": BACKOFF_VERSION if args.backoff else VERSION,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "scoring": args.scoring, "mix_first": args.mix, "budget": args.budget,
        "backoff": bool(args.backoff), "bow_scale_percent": args.bow_scale_percent if args.backoff else 0,
        "unigram_mix_first": args.mix if args.unigram_mix is None else args.unigram_mix,
        "unigram_second": str(args.unigram_second) if args.unigram_second else None,
        "bigram_share": args.bigram_share, "unigram_limit": args.unigram_limit,
        "minimum_count": args.minimum_count, "legacy_limit": args.legacy_limit,
        "first": str(args.first), "second": str(args.second),
        "first_manifest_sha256": sha256_file(args.first / "manifest.json"),
        "second_manifest_sha256": sha256_file(args.second / "manifest.json"),
        "unigrams": len(unigram_records), "bigrams": len(bigram_records), "trigrams": len(trigram_records),
        "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest().upper(),
        "script_sha256": sha256_file(Path(__file__)),
        "boosts_sha256": sha256_file(args.boosts) if args.boosts.is_file() else None,
        "collocations_sha256": sha256_file(args.collocations),
        "seconds": round(time.perf_counter() - started),
        "sources": [source_record(args.first, "first: word pairs and prior"),
                    source_record(args.second, "second: word pairs" + ("" if args.unigram_second else " and prior"))]
                   + ([source_record(args.unigram_second, "second corpus of the word prior")] if args.unigram_second else []),
        "record_note": "docs/WIKIPEDIA_LANGUAGE_MODEL.md",
    }
    args.output.with_suffix(".json").write_text(
        json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps(metadata, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
