import json
from pathlib import Path
import tempfile
import unittest
from collections import Counter
from types import SimpleNamespace

from generate_language_model import apply_collocations, common_noun_pairs, retain_compounds, SEPARATOR
from evaluate_compound_retention import split


class CollocationTests(unittest.TestCase):
    def apply(self, frames, records=(), order=2):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "frames.json"
            path.write_text(json.dumps({"frames": frames}), encoding="utf-8")
            return apply_collocations(records, path, order)

    def test_expansion_preserves_counts_and_stronger_evidence(self):
        key = SEPARATOR.join(["認識", "精度"]).encode()
        other = b"unrelated"
        frames = [{"name": "precision", "slots": [["変換", "認識"], ["精度"]],
                   "adjustment": -3500}]
        result = dict((k, (a, n)) for k, a, n in self.apply(
            frames, [(key, -4100, 12), (other, 100, 7)]))
        self.assertEqual(result[key], (-4100, 12))
        self.assertEqual(result[other], (100, 7))
        self.assertEqual(result["変換\x1f精度".encode()], (-3500, 0))
        self.assertEqual(len(result), 3)

    def test_trigram_does_not_add_unigram_or_bigram_bias(self):
        frames = [{"name": "write", "slots": [["記事"], ["を"], ["書く"]],
                   "adjustment": -3500}]
        self.assertEqual(self.apply(frames), [])
        self.assertEqual(self.apply(frames, order=3),
                         [("記事\x1fを\x1f書く".encode(), -3500, 0)])

    def test_rejects_invalid_score_and_embedded_separator(self):
        for slots, adjustment in [([["a"], ["b"]], -5000),
                                   ([["a\x1fb"], ["c"]], -1000),
                                   ([[], ["c"]], -1000)]:
            with self.assertRaises(ValueError):
                self.apply([{"name": "invalid", "slots": slots, "adjustment": adjustment}])

    def test_expansion_is_bounded(self):
        with self.assertRaises(ValueError):
            self.apply([{"name": "large", "slots": [[str(i) for i in range(65)]] * 2,
                         "adjustment": -1000}])

    def test_compound_evidence_does_not_cross_boundaries(self):
        def node(text, pos="名詞", detail="普通名詞"):
            return SimpleNamespace(surface=text, feature=SimpleNamespace(pos1=pos, pos2=detail))
        nodes = [node("通信"), node("障害"), node("。", "補助記号"),
                 node("東京", detail="固有名詞"), node("通信"),
                 node("の", "助詞"), node("障害")]
        self.assertEqual(common_noun_pairs(nodes), {"通信\x1f障害"})
        self.assertEqual(common_noun_pairs(nodes * 2), {"通信\x1f障害", "障害\x1f通信"})

    def test_compound_reserve_requires_distinct_evidence_and_keeps_existing(self):
        pairs = Counter({"通信\x1f障害": 5, "変換\x1f精度": 3, "孤立\x1f語": 20})
        documents = Counter({"通信\x1f障害": 3, "変換\x1f精度": 2, "孤立\x1f語": 1})
        words = Counter({"通信": 10, "障害": 10, "変換": 10, "精度": 10, "孤立": 20, "語": 20})
        original = [("通信\x1f障害".encode(), -100, 5)]
        result, report = retain_compounds(original, documents, pairs, words, 10000, 1)
        self.assertIn(original[0], result)
        self.assertEqual(len(result), 2)
        self.assertEqual(report[0]["tokens"], ["変換", "精度"])
        self.assertEqual(report[0]["distinct_sentences"], 2)
        self.assertEqual(retain_compounds(original, documents, pairs, words, 10000, 0), (original, []))

    def test_evaluation_split_keeps_normalized_duplicates_together(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            corpus = root / "source.tsv"
            lines = [f"{i}\tjpn\t文{i}\tauthor\n" for i in range(100)]
            # Full-width digits normalize to the same sentence as 文1.
            lines.append("100\tjpn\t文１\tauthor\n")
            corpus.write_text("".join(lines), encoding="utf-8")
            split(corpus, root / "a")
            split(corpus, root / "b")
            train = (root / "a/train.tsv").read_text(encoding="utf-8").splitlines()
            heldout = (root / "a/heldout.tsv").read_text(encoding="utf-8").splitlines()
            self.assertTrue(train and heldout)
            self.assertEqual(len(train) + len(heldout), 100)
            self.assertFalse(set(train) & set(heldout))
            self.assertEqual((root / "a/train.tsv").read_bytes(),
                             (root / "b/train.tsv").read_bytes())


if __name__ == "__main__":
    unittest.main()
