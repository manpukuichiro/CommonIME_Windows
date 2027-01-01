import argparse
from collections import Counter, defaultdict
import gzip
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import estimate_language_model as estimate
from count_language_model_ngrams import SEPARATOR, SHARDS, stable_hash
from estimate_language_model import CorpusModel, load_trigram_shard


def write(path, counter):
    with gzip.open(path, "wt", encoding="utf-8") as output:
        output.writelines(f"{key}\t{counter[key]}\n" for key in sorted(counter))


def histogram(counter):
    values = Counter(min(value, 5) for value in counter.values())
    return {f"n{k}": values.get(k, 0) for k in range(1, 5)} | {"n5_or_more": values.get(5, 0)}


def build_counts(directory: Path, chunks):
    """Write the same files count_language_model_ngrams.py would."""
    directory.mkdir(parents=True)
    orders = {1: Counter(), 2: Counter(), 3: Counter()}
    for chunk in chunks:
        for order in orders:
            orders[order].update(SEPARATOR.join(chunk[i:i + order]) for i in range(len(chunk) - order + 1))
    write(directory / "1gram.tsv.gz", orders[1])
    write(directory / "1gram-continuation.tsv.gz", Counter(k.rpartition(SEPARATOR)[2] for k in orders[2]))
    for order in (2, 3):
        shards = defaultdict(Counter)
        for key, value in orders[order].items():
            shards[stable_hash(key.rsplit(SEPARATOR, 1)[0]) % SHARDS][key] = value
        for shard in range(SHARDS):
            write(directory / f"{order}gram-{shard:02d}.tsv.gz", shards[shard])
    continuation = Counter(k.partition(SEPARATOR)[2] for k in orders[3])
    buckets = defaultdict(Counter)
    for key, value in continuation.items():
        buckets[stable_hash(key) % SHARDS][key] = value
    for bucket in range(SHARDS):
        write(directory / f"2gram-continuation-{bucket:02d}.tsv.gz", buckets[bucket])
    manifest = {"orders": {str(order): {"total": sum(c.values()), "distinct": len(c),
                                        "counts_of_counts": histogram(c)} for order, c in orders.items()}}
    (directory / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    return orders


CHUNKS = [["私", "は", "東京", "へ", "行く"], ["私", "は", "大阪", "へ", "行く"],
          ["彼", "は", "東京", "へ", "来る"], ["私", "は", "東京", "で", "働く"],
          ["彼", "は", "大阪", "で", "働く"], ["東京", "へ", "行く"], ["私", "は", "行く"]]


class KneserNeyTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.orders = build_counts(self.root / "a", CHUNKS)
        self.model = CorpusModel(self.root / "a", log=lambda _: None)
        self.model.load_bigrams()
        self.vocabulary = sorted(self.orders[1])

    def tearDown(self):
        self.directory.cleanup()

    def total(self, probability):
        # One unknown-word slot carries the remaining uniform floor mass.
        return sum(probability(word) for word in self.vocabulary) + probability("未知語")

    def test_unigram_and_bigram_distributions_sum_to_one(self):
        self.assertAlmostEqual(self.total(self.model.p1_of), 1.0, places=9)
        for previous in ("は", "東京", "へ"):
            self.assertAlmostEqual(self.total(lambda w: self.model.p2(previous, w)), 1.0, places=9)
            self.assertAlmostEqual(self.total(lambda w: self.model.p2_continuation(previous, w)), 1.0, places=9)

    def test_trigram_distribution_sums_to_one_and_prefers_seen_words(self):
        shard = load_trigram_shard(self.root / "a", stable_hash("は" + SEPARATOR + "東京") % SHARDS)
        stats, words = shard["は" + SEPARATOR + "東京"]
        p = lambda w: self.model.p3(stats, words.get(w, 0), "東京", w)
        self.assertAlmostEqual(self.total(p), 1.0, places=9)
        self.assertGreater(p("へ"), p("で"))
        self.assertGreater(p("で"), p("来る"))

    def test_end_to_end_model_has_runtime_layout(self):
        build_counts(self.root / "b", [["彼", "は", "東京", "へ", "行く"]])
        output = self.root / "model.bin"
        (self.root / "frames.json").write_text(json.dumps({"frames": []}), encoding="utf-8")
        arguments = ["estimate", str(self.root / "a"), str(self.root / "b"), str(output),
                     "--mix", "0.7", "--budget", "20", "--minimum-count", "1",
                     "--boosts", str(self.root / "none.tsv"), "--collocations", str(self.root / "frames.json")]
        with mock.patch("sys.argv", arguments), mock.patch("builtins.print"):
            estimate.main()
        data = output.read_bytes()
        self.assertEqual(data[:8], b"CILM0001")
        version, unigrams, bigrams, trigrams, phrases = struct.unpack_from("<IIIII", data, 8)
        self.assertEqual((version, phrases), (2, 0))
        self.assertLessEqual(bigrams + trigrams, 20)
        keys = []
        for index in range(unigrams + bigrams + trigrams):
            offset = struct.unpack_from("<I", data, 28 + 4 * index)[0]
            size, adjustment = struct.unpack_from("<Hh", data, offset)
            keys.append(data[offset + 4:offset + 4 + size].decode("utf-8"))
            self.assertTrue(-4500 <= adjustment <= 2500)
        # Each table is sorted for the runtime binary search.
        for start, end in ((0, unigrams), (unigrams, unigrams + bigrams), (unigrams + bigrams, len(keys))):
            table = [key.encode("utf-8") for key in keys[start:end]]
            self.assertEqual(table, sorted(table))
        self.assertIn("東京", keys[:unigrams])
        metadata = json.loads(output.with_suffix(".json").read_text(encoding="utf-8"))
        self.assertEqual(metadata["mix_first"], 0.7)


if __name__ == "__main__":
    unittest.main()
