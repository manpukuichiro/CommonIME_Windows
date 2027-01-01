import argparse
from collections import Counter
import gzip
import json
import tempfile
import unittest
from pathlib import Path

import count_language_model_ngrams as counting
from count_language_model_ngrams import DEFAULT_UNIDIC, SEPARATOR, chunks, is_boundary_surface


class Node:
    def __init__(self, surface):
        self.surface = surface


def fake_tagger(text):
    # One node per character, enough to check boundaries and splitting.
    return [Node(character) for character in text]


def read_tsv(paths):
    result = Counter()
    for path in paths:
        with gzip.open(path, "rt", encoding="utf-8") as source:
            for line in source:
                key, _, value = line.rstrip("\n").rpartition("\t")
                result[key] += int(value)
    return result


class ChunkTests(unittest.TestCase):
    def test_boundaries(self):
        self.assertTrue(is_boundary_surface("、"))
        self.assertTrue(is_boundary_surface("2026"))
        self.assertTrue(is_boundary_surface("AB"))  # surfaces are NFKC, so ＡＢ arrives as AB
        self.assertTrue(is_boundary_surface("x" * 25))
        self.assertFalse(is_boundary_surface("東京"))
        self.assertFalse(is_boundary_surface("ー"))

    def test_no_ngram_spans_holes_spaces_or_digits(self):
        self.assertEqual(chunks(fake_tagger, "あいうえ お、か1き"),
                         [["あ", "い"], ["う", "え"], ["お"], ["か"], ["き"]])


@unittest.skipUnless(DEFAULT_UNIDIC.is_dir(), "UniDic is not installed")
class EndToEndTests(unittest.TestCase):
    def test_counts_match_a_direct_count(self):
        import fugashi
        sentences = ["私は東京へ行った。", "私は東京へ行った。", "彼は大阪へ行った。",
                     "東京と大阪へ行った。", "私は1999年に東京へ行った。"]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            corpus = root / "corpus"
            corpus.mkdir()
            with gzip.open(corpus / "part.jsonl.gz", "wt", encoding="utf-8") as output:
                output.write(json.dumps({"pageid": 1, "revid": 1, "title": "t",
                                         "paragraphs": [sentences]}, ensure_ascii=False) + "\n")
            counting.count(argparse.Namespace(
                source="wikipedia", input=corpus, output=root / "out", unidic=DEFAULT_UNIDIC,
                workers=2, reduce_workers=2, keep_work=False))
            tagger = fugashi.Tagger(f'-r nul -d "{DEFAULT_UNIDIC}"')
            expected = {1: Counter(), 2: Counter(), 3: Counter()}
            for sentence in dict.fromkeys(sentences):  # exact duplicates are counted once
                for chunk in chunks(tagger, sentence):
                    for order in (1, 2, 3):
                        expected[order].update(SEPARATOR.join(chunk[i:i + order])
                                               for i in range(len(chunk) - order + 1))
            out = root / "out"
            self.assertEqual(read_tsv([out / "1gram.tsv.gz"]), expected[1])
            self.assertEqual(read_tsv(sorted(out.glob("2gram-[0-9][0-9].tsv.gz"))), expected[2])
            self.assertEqual(read_tsv(sorted(out.glob("3gram-[0-9][0-9].tsv.gz"))), expected[3])
            left_of_word = Counter(key.rpartition(SEPARATOR)[2] for key in expected[2])
            left_of_pair = Counter(key.partition(SEPARATOR)[2] for key in expected[3])
            self.assertEqual(read_tsv([out / "1gram-continuation.tsv.gz"]), left_of_word)
            self.assertEqual(read_tsv(sorted(out.glob("2gram-continuation-*.tsv.gz"))), left_of_pair)
            manifest = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["map_totals"]["duplicate_sentences"], 1)
            self.assertFalse((out / "work").exists())
            self.assertNotIn("1999", read_tsv([out / "1gram.tsv.gz"]))


if __name__ == "__main__":
    unittest.main()
