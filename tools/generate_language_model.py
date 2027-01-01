#!/usr/bin/env python3
"""Build CommonIME's compact surface bigram/trigram model from Tatoeba TSV."""

from __future__ import annotations

import argparse
import bz2
from collections import Counter
from datetime import datetime, timezone
import hashlib
from itertools import product
import json
import math
from pathlib import Path
import struct
import unicodedata

from phrase_language_model import MAXIMUM_PHRASES, phrase_observations, select_phrases


MAGIC = b"CILM0001"
VERSION = 2
SEPARATOR = "\x1f"
SOURCE_URL = (
    "https://downloads.tatoeba.org/exports/per_language/jpn/"
    "jpn_sentences_detailed.tsv.bz2"
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus", type=Path)
    parser.add_argument("unidic", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--unigram-limit", type=int, default=100_000)
    parser.add_argument("--bigram-limit", type=int, default=120_000)
    parser.add_argument("--trigram-limit", type=int, default=120_000)
    parser.add_argument("--minimum-count", type=int, default=2)
    parser.add_argument("--compound-limit", type=int, default=2048,
                        help="Additional corpus-attested common-noun bigrams (0 disables)")
    parser.add_argument("--compound-report", type=Path)
    parser.add_argument("--supplemental-corpus", type=Path, action="append", default=[],
                        help="Attributed JSONL corpus; only split=train is consumed")
    parser.add_argument("--preserve-primary-unigrams", action="store_true",
                        help="Keep existing general-corpus word priors while learning added associations")
    parser.add_argument("--supplemental-association-limit", type=int, default=0,
                        help="Keep primary LM records and supplement only repeatedly attested relations (per order)")
    parser.add_argument("--phrase-limit", type=int, default=0,
                        help="4/5-token compound-context relations; 0 keeps format v2")
    parser.add_argument("--phrase-report", type=Path)
    parser.add_argument("--collocations", type=Path,
                        default=Path(__file__).with_name("language_model_collocations.json"))
    parser.add_argument(
        "--boosts",
        type=Path,
        default=Path(__file__).with_name("language_model_boosts.tsv"),
    )
    return parser.parse_args()


def open_text(path: Path):
    if path.suffix == ".bz2":
        return bz2.open(path, "rt", encoding="utf-8", errors="strict")
    return path.open("r", encoding="utf-8", errors="strict")


def source_sentences(corpus: Path, supplements):
    """Preserve legacy Tatoeba counts; enforce attributed training-only additions."""
    with open_text(corpus) as source:
        for line in source:
            fields = line.rstrip("\n").split("\t")
            if len(fields) >= 4 and fields[1] == "jpn":
                yield fields[2], fields[3], None
    document_splits = {}
    for path in supplements:
        with open_text(path) as source:
            for number, line in enumerate(source, 1):
                record = json.loads(line)
                if record.get("split") not in {"train", "heldout"}:
                    raise ValueError(f"missing/invalid corpus split: {path}:{number}")
                if any(not isinstance(record.get(key), str) or not record[key].strip()
                       for key in ("text", "source_url", "license", "document_id")):
                    raise ValueError(f"missing corpus attribution: {path}:{number}")
                previous = document_splits.setdefault(record["document_id"], record["split"])
                if previous != record["split"]:
                    raise ValueError(f"document crosses train/heldout: {path}:{number}")
                if record["split"] == "train":
                    yield record["text"], "", str(path)


def supplemental_metadata(path: Path, accepted: int):
    records = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]
    return {
        "file": path.name,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest().upper(),
        "licenses": sorted({record["license"] for record in records}),
        "source_urls": sorted({record["source_url"] for record in records}),
        "accepted_training_sentences": accepted,
        "selection": "split=train only; NFKC deduplicated against all earlier sources; <=160 characters",
    }


def is_boundary(surface: str) -> bool:
    return bool(surface) and all(
        unicodedata.category(character).startswith(("P", "S")) for character in surface
    )


def clamp(value: int, minimum: int, maximum: int) -> int:
    return min(maximum, max(minimum, value))


def unigram_probability(
    token: str, unigrams: Counter[str], total_tokens: int
) -> float:
    return (unigrams[token] + 0.1) / (total_tokens + 0.1 * len(unigrams))


def bigram_probability(
    previous: str,
    current: str,
    count: int,
    unigrams: Counter[str],
    total_tokens: int,
) -> float:
    base = unigram_probability(current, unigrams, total_tokens)
    return (count + 20.0 * base) / (unigrams[previous] + 20.0)


def select_unigrams(
    unigrams: Counter[str], total_tokens: int, limit: int, minimum: int
):
    chosen = [(key, count) for key, count in unigrams.items() if count >= minimum]
    chosen.sort(key=lambda item: (-item[1], item[0].encode("utf-8")))
    records = []
    for key, count in chosen[:limit]:
        encoded = key.encode("utf-8")
        if len(encoded) <= 0xFFFF:
            probability = unigram_probability(key, unigrams, total_tokens)
            surprisal = -math.log(probability)
            adjustment = clamp(round(350 * (surprisal - 10.5)), -1800, 2500)
            records.append((encoded, adjustment, count))
    records.sort(key=lambda item: item[0])
    return records


def preserve_primary_unigrams(primary, combined, limit):
    """Domain prose may teach relations without redefining everyday word frequency."""
    values = {key: (adjustment, count) for key, adjustment, count in primary}
    additions = [row for row in combined if row[0] not in values]
    additions.sort(key=lambda row: (-row[2], row[0]))
    for key, adjustment, count in additions[:max(0, limit - len(values))]:
        values[key] = adjustment, count
    return sorted((key, adjustment, count) for key, (adjustment, count) in values.items())


def supplement_associations(primary, scored, sentence_counts, limit, backoff=None):
    """Keep unrelated general-domain evidence and require two added sentences."""
    values = {key: (score, count) for key, score, count in primary}
    lower = {key: score for key, score, _ in (backoff or [])}

    def effective_score(key):
        if key in values:
            return values[key][0]
        # An inserted trigram suppresses the runtime bigram fallback. Require
        # improvement over that effective score, not merely over zero.
        suffix = key.partition(SEPARATOR.encode())[2]
        return lower.get(suffix, 0)

    eligible = [row for row in scored if sentence_counts[row[0].decode("utf-8")] >= 2
                and row[1] < effective_score(row[0])]
    eligible.sort(key=lambda row: (
        (row[1] - effective_score(row[0])) *
        min(sentence_counts[row[0].decode("utf-8")], 10), row[0]))
    chosen = eligible[:limit]
    for key, score, count in chosen:
        values[key] = score, count
    return sorted((key, score, count) for key, (score, count) in values.items()), len(chosen)


def select_ngrams(
    counter: Counter[str],
    unigrams: Counter[str],
    bigrams: Counter[str],
    total_tokens: int,
    limit: int,
    minimum: int,
    trigram: bool,
):
    chosen = [(key, count) for key, count in counter.items() if count >= minimum]
    chosen.sort(key=lambda item: (-item[1], item[0].encode("utf-8")))
    chosen = chosen[:limit]
    records = []
    for key, count in chosen:
        encoded = key.encode("utf-8")
        if len(encoded) <= 0xFFFF:
            tokens = key.split(SEPARATOR)
            base = unigram_probability(tokens[-1], unigrams, total_tokens)
            if trigram:
                lower_count = bigrams[SEPARATOR.join(tokens[1:])]
                lower = bigram_probability(
                    tokens[1], tokens[2], lower_count, unigrams, total_tokens
                )
                context_count = bigrams[SEPARATOR.join(tokens[:2])]
                conditional = (count + 10.0 * lower) / (context_count + 10.0)
            else:
                conditional = bigram_probability(
                    tokens[0], tokens[1], count, unigrams, total_tokens
                )
            shrinkage = count / (count + 3.0)
            log_ratio = math.log(max(conditional, 1e-12) / max(base, 1e-12))
            adjustment = clamp(round(-700 * log_ratio * shrinkage), -4500, 2000)
            records.append((encoded, adjustment, count))
    records.sort(key=lambda item: item[0])
    return records


def apply_boosts(records, path: Path, field_count: int):
    values = {key: (adjustment, count) for key, adjustment, count in records}
    if path.is_file():
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line or line.startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) not in (2, 3, 4):
                raise ValueError(f"invalid language-model boost: {line}")
            if len(fields) != field_count + 1:
                continue
            key = SEPARATOR.join(fields[:field_count]).encode("utf-8")
            values[key] = (int(fields[-1]), 0)
    return sorted(
        ((key, adjustment, count) for key, (adjustment, count) in values.items()),
        key=lambda item: item[0],
    )


def retain_compounds(records, sentence_counts, bigrams, unigrams, total_tokens, limit):
    """Retain useful noun pairs omitted by the global frequency cap.

    Require two distinct normalized sentences; reuse the smoothed LM score,
    rather than adding an uncalibrated reward on top of existing evidence.
    """
    if not 0 <= limit <= 4096:
        raise ValueError("compound limit must be between 0 and 4096")
    existing = {key for key, _, _ in records}
    eligible = Counter({key: bigrams[key] for key, count in sentence_counts.items()
                        if count >= 2 and key.encode("utf-8") not in existing})
    scored = select_ngrams(eligible, unigrams, bigrams, total_tokens,
                          len(eligible), 2, False)
    scored = [row for row in scored if row[1] < 0]
    scored.sort(key=lambda row: (
        row[1] * min(sentence_counts[row[0].decode("utf-8")], 10), row[0]))
    chosen = scored[:limit]
    return sorted(records + chosen), [
        {"tokens": key.decode("utf-8").split(SEPARATOR), "adjustment": score,
         "occurrences": count, "distinct_sentences": sentence_counts[key.decode("utf-8")]}
        for key, score, count in chosen]


def common_noun_pairs(nodes):
    """Adjacent common nouns only; never skip punctuation, particles or names."""
    previous = None
    pairs = set()
    for node in nodes:
        surface = unicodedata.normalize("NFKC", node.surface)
        common = (getattr(node.feature, "pos1", "") == "名詞" and
                  getattr(node.feature, "pos2", "") == "普通名詞" and
                  0 < len(surface) <= 24 and not is_boundary(surface))
        if common and previous is not None:
            pairs.add(SEPARATOR.join((previous, surface)))
        previous = surface if common else None
    return pairs


def apply_collocations(records, path: Path, field_count: int):
    """Bounded, manually authored semantic frames; never invent corpus counts."""
    frames = json.loads(path.read_text(encoding="utf-8"))["frames"]
    values = {key: (adjustment, count) for key, adjustment, count in records}
    expanded = 0
    for frame in frames:
        slots, adjustment = frame["slots"], frame["adjustment"]
        if len(slots) not in (2, 3) or not isinstance(adjustment, int) or not -4500 <= adjustment <= 0:
            raise ValueError(f"invalid collocation frame: {frame['name']}")
        if any(not isinstance(slot, list) or not slot or any(
                not isinstance(token, str) or not token or SEPARATOR in token
                for token in slot) for slot in slots):
            raise ValueError(f"invalid collocation tokens: {frame['name']}")
        expanded += math.prod(len(slot) for slot in slots)
        if expanded > 4096:
            raise ValueError("collocation expansion exceeds 4096 entries")
        if len(slots) != field_count:
            continue
        for tokens in product(*slots):
            key = SEPARATOR.join(tokens).encode("utf-8")
            if len(key) > 0xFFFF:
                raise ValueError("collocation key too long")
            old_adjustment, count = values.get(key, (0, 0))
            values[key] = (min(old_adjustment, adjustment), count)
    return sorted((key, adjustment, count) for key, (adjustment, count) in values.items())


def main() -> int:
    args = parse_args()
    if not 0 <= args.phrase_limit <= MAXIMUM_PHRASES:
        raise SystemExit(f"phrase limit must be between 0 and {MAXIMUM_PHRASES}")
    if args.minimum_count < 1:
        raise SystemExit("minimum count must be positive")
    if not 0 <= args.supplemental_association_limit <= 8192:
        raise SystemExit("supplemental association limit must be between 0 and 8192")
    try:
        import fugashi
    except ImportError as error:
        raise SystemExit(
            "fugashi is required only for generation: "
            "python -m pip install --target build/python-packages fugashi"
        ) from error

    tagger = fugashi.Tagger(f'-r nul -d "{args.unidic.resolve()}"')
    unigrams: Counter[str] = Counter()
    bigrams: Counter[str] = Counter()
    trigrams: Counter[str] = Counter()
    compound_sentences: Counter[str] = Counter()
    seen_sentences: set[bytes] = set()
    sentence_count = 0
    contributor_names: set[str] = set()
    phrase_counts: Counter[str] = Counter()
    phrase_histories: Counter[str] = Counter()
    phrase_sentences: Counter[str] = Counter()
    supplemental_counts: Counter[str] = Counter()
    primary_unigrams = None
    primary_statistics = None
    supplemental_bigrams: Counter[str] = Counter()
    supplemental_trigrams: Counter[str] = Counter()

    for text, contributor, supplemental_path in source_sentences(
            args.corpus, args.supplemental_corpus):
        if supplemental_path is not None and primary_unigrams is None:
            primary_unigrams = unigrams.copy()
            if args.supplemental_association_limit:
                primary_statistics = (bigrams.copy(), trigrams.copy(), compound_sentences.copy())
        sentence = unicodedata.normalize("NFKC", text)
        if not sentence or len(sentence) > 160:
            continue
        sentence_digest = hashlib.sha256(sentence.encode("utf-8")).digest()
        distinct = sentence_digest not in seen_sentences
        if supplemental_path is not None:
            if not distinct:
                continue
            supplemental_counts[supplemental_path] += 1
        else:
            contributor_names.add(contributor)
        chunk: list[str] = []
        phrase_chunk = []
        sentence_phrases: set[str] = set()
        added_pairs: set[str] = set()
        added_triples: set[str] = set()
        def flush_phrases() -> None:
            if args.phrase_limit and phrase_chunk:
                observations, histories = phrase_observations(phrase_chunk)
                phrase_counts.update(observations)
                phrase_histories.update(histories)
                sentence_phrases.update(observations)
            phrase_chunk.clear()

        def flush_chunk() -> None:
            flush_phrases()
            if not chunk:
                return
            unigrams.update(chunk)
            bigrams.update(SEPARATOR.join(chunk[index:index + 2])
                           for index in range(len(chunk) - 1))
            trigrams.update(SEPARATOR.join(chunk[index:index + 3])
                            for index in range(len(chunk) - 2))
            if supplemental_path is not None:
                added_pairs.update(SEPARATOR.join(chunk[index:index + 2])
                                   for index in range(len(chunk) - 1))
                added_triples.update(SEPARATOR.join(chunk[index:index + 3])
                                     for index in range(len(chunk) - 2))

        nodes = list(tagger(sentence))
        if distinct:
            compound_sentences.update(common_noun_pairs(nodes))
            seen_sentences.add(sentence_digest)
        for node in nodes:
            surface = unicodedata.normalize("NFKC", node.surface)
            if is_boundary(surface):
                flush_chunk()
                chunk.clear()
            elif surface and len(surface) <= 24:
                chunk.append(surface)
                if args.phrase_limit:
                    phrase_chunk.append(node)
            else:
                flush_phrases()
        flush_chunk()
        if distinct:
            phrase_sentences.update(sentence_phrases)
        supplemental_bigrams.update(added_pairs)
        supplemental_trigrams.update(added_triples)
        sentence_count += 1

    total_tokens = sum(unigrams.values())
    unigram_records = select_unigrams(
        unigrams, total_tokens, args.unigram_limit, args.minimum_count
    )
    if args.preserve_primary_unigrams and primary_unigrams:
        unigram_records = preserve_primary_unigrams(
            select_unigrams(primary_unigrams, sum(primary_unigrams.values()),
                            args.unigram_limit, args.minimum_count),
            unigram_records, args.unigram_limit)
    bigram_records = select_ngrams(
        bigrams, unigrams, bigrams, total_tokens,
        args.bigram_limit, args.minimum_count, False
    )
    trigram_records = select_ngrams(
        trigrams, unigrams, bigrams, total_tokens,
        args.trigram_limit, args.minimum_count, True
    )
    unigram_records = apply_boosts(unigram_records, args.boosts, 1)
    bigram_records = apply_boosts(bigram_records, args.boosts, 2)
    trigram_records = apply_boosts(trigram_records, args.boosts, 3)
    bigram_records = apply_collocations(bigram_records, args.collocations, 2)
    trigram_records = apply_collocations(trigram_records, args.collocations, 3)
    bigram_records, compound_report = retain_compounds(
        bigram_records, compound_sentences, bigrams, unigrams, total_tokens,
        args.compound_limit)
    supplemental_updates = {"bigrams": 0, "trigrams": 0}
    if args.supplemental_association_limit and primary_statistics is not None:
        primary_bigrams, primary_trigrams, primary_compounds = primary_statistics
        primary_total = sum(primary_unigrams.values())
        primary_pairs = apply_collocations(apply_boosts(select_ngrams(
            primary_bigrams, primary_unigrams, primary_bigrams, primary_total,
            args.bigram_limit, args.minimum_count, False), args.boosts, 2), args.collocations, 2)
        primary_pairs, compound_report = retain_compounds(
            primary_pairs, primary_compounds, primary_bigrams, primary_unigrams,
            primary_total, args.compound_limit)
        primary_triples = apply_collocations(apply_boosts(select_ngrams(
            primary_trigrams, primary_unigrams, primary_bigrams, primary_total,
            args.trigram_limit, args.minimum_count, True), args.boosts, 3), args.collocations, 3)
        # Score only relations observed in added prose, independently of the
        # general model's global frequency cap. Never evict a general relation.
        added_pairs = select_ngrams(Counter({key: bigrams[key] for key in supplemental_bigrams}),
            unigrams, bigrams, total_tokens, len(supplemental_bigrams), args.minimum_count, False)
        added_triples = select_ngrams(Counter({key: trigrams[key] for key in supplemental_trigrams}),
            unigrams, bigrams, total_tokens, len(supplemental_trigrams), args.minimum_count, True)
        bigram_records, supplemental_updates["bigrams"] = supplement_associations(
            primary_pairs, added_pairs, supplemental_bigrams, args.supplemental_association_limit)
        trigram_records, supplemental_updates["trigrams"] = supplement_associations(
            primary_triples, added_triples, supplemental_trigrams,
            args.supplemental_association_limit, backoff=bigram_records)
    if args.compound_report:
        args.compound_report.parent.mkdir(parents=True, exist_ok=True)
        args.compound_report.write_text(json.dumps(compound_report, ensure_ascii=False,
                                                   indent=2) + "\n", encoding="utf-8")
    phrase_records, phrase_report = select_phrases(
        phrase_counts, phrase_histories, phrase_sentences, unigrams, bigrams,
        trigrams, total_tokens, args.phrase_limit, args.minimum_count)
    if args.phrase_report:
        args.phrase_report.parent.mkdir(parents=True, exist_ok=True)
        args.phrase_report.write_text(json.dumps(phrase_report, ensure_ascii=False,
                                                 indent=2) + "\n", encoding="utf-8")
    records = unigram_records + bigram_records + trigram_records + phrase_records
    header_size = 28
    offsets_size = len(records) * 4
    output = bytearray(MAGIC)
    output += struct.pack(
        "<IIIII",
        3 if args.phrase_limit else VERSION,
        len(unigram_records),
        len(bigram_records),
        len(trigram_records),
        len(phrase_records),
    )
    output += b"\0" * offsets_size
    for index, (key, adjustment, _count) in enumerate(records):
        struct.pack_into("<I", output, header_size + index * 4, len(output))
        output += struct.pack("<Hh", len(key), adjustment)
        output += key

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(output)
    digest = hashlib.sha256(output).hexdigest().upper()
    metadata = {
        "format": 3 if args.phrase_limit else VERSION,
        "source": "Tatoeba Japanese sentences detailed export",
        "source_url": SOURCE_URL,
        "source_license": "CC BY 2.0 FR; individual sentences may specify another license",
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "sentences": sentence_count,
        "contributors": len(contributor_names),
        "tokens": total_tokens,
        "unigrams": len(unigram_records),
        "bigrams": len(bigram_records),
        "trigrams": len(trigram_records),
        "minimum_count": args.minimum_count,
        "compound_limit": args.compound_limit,
        "compounds_retained": len(compound_report),
        "compound_minimum_distinct_sentences": 2,
        "scoring": "smoothed unigram prior plus normalized conditional association",
        "collocations_sha256": hashlib.sha256(args.collocations.read_bytes()).hexdigest().upper(),
        "collocations_source": "manually authored semantic frames; not corpus observations",
        "bytes": len(output),
        "sha256": digest,
    }
    if args.supplemental_corpus or args.phrase_limit:
        metadata.update({
            "preserve_primary_unigrams": args.preserve_primary_unigrams,
            "supplemental_association_limit": args.supplemental_association_limit,
            "supplemental_relation_updates": supplemental_updates,
            "primary_corpus_sha256": hashlib.sha256(args.corpus.read_bytes()).hexdigest().upper(),
            "supplemental_corpora": [
                supplemental_metadata(path, supplemental_counts[str(path)])
                for path in args.supplemental_corpus],
            "phrase_limit": args.phrase_limit,
            "phrases": len(phrase_records),
            "phrase_minimum_distinct_sentences": 2,
            "phrase_scoring": "4/5-token context with adjacent common nouns or noun suffix; smoothed association replaces terminal tri/bi association",
        })
    if args.metadata:
        args.metadata.parent.mkdir(parents=True, exist_ok=True)
        args.metadata.write_text(
            json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
    print(json.dumps(metadata, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
