import json
from collections import Counter
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest

from generate_language_model import source_sentences, preserve_primary_unigrams, supplement_associations
from phrase_language_model import phrase_observations, select_phrases, SEPARATOR


def node(text, pos="名詞", detail="普通名詞"):
    return SimpleNamespace(surface=text, feature=SimpleNamespace(pos1=pos, pos2=detail))


class PhraseLanguageModelTests(unittest.TestCase):
    def test_new_trigrams_cannot_hide_a_stronger_bigram_backoff(self):
        separator = b"\x1f"
        weak = separator.join([b"input", b"should", b"be"])
        strong = separator.join([b"it", b"should", b"be"])
        existing = separator.join([b"old", b"should", b"be"])
        primary = [(existing, -2000, 5)]
        scored = [(weak, -1500, 10), (strong, -4000, 10), (existing, -2500, 10)]
        counts = Counter({key.decode(): 2 for key, _, _ in scored})
        records, updates = supplement_associations(primary, scored, counts, 10,
            backoff=[(separator.join([b"should", b"be"]), -3000, 20)])
        self.assertEqual(updates, 2)
        self.assertEqual({key: score for key, score, _ in records},
                         {existing: -2500, strong: -4000})

    def test_supplemental_relations_leave_unrelated_or_stronger_evidence_unchanged(self):
        primary = [(b"a", -100, 50), (b"b", -3000, 40), (b"unrelated", -200, 30)]
        scored = [(b"a", -1000, 100), (b"b", -2000, 50), (b"c", -1500, 3), (b"d", -4000, 20)]
        records, updates = supplement_associations(primary, scored, Counter(a=2, b=3, c=2, d=1), 2)
        self.assertEqual(updates, 2)
        self.assertEqual(dict((key, score) for key, score, _ in records),
                         {b"a": -1000, b"b": -3000, b"c": -1500, b"unrelated": -200})
        self.assertEqual(supplement_associations(primary, scored, Counter(a=2), 0), (primary, 0))

    def test_domain_evidence_preserves_general_word_priors_and_bounds_additions(self):
        primary = [(b"a", -100, 30), (b"b", 200, 2)]
        combined = [(b"a", -500, 3000), (b"b", -100, 200),
                    (b"c", 300, 9), (b"d", 400, 5)]
        self.assertEqual(preserve_primary_unigrams(primary, combined, 3),
                         primary + [(b"c", 300, 9)])
        self.assertEqual(preserve_primary_unigrams(primary, combined, 2), primary)

    def test_compound_context_covers_four_and_five_tokens(self):
        tokens = [node("原因"), node("究明"), node("を", "助詞"),
                  node("進め", "動詞"), node("た", "助動詞")]
        phrases, histories = phrase_observations(tokens)
        self.assertEqual(phrases, Counter({"原因\x1f究明\x1fを\x1f進め": 1,
                                          "原因\x1f究明\x1fを\x1f進め\x1fた": 1}))
        self.assertEqual(histories["原因\x1f究明\x1fを"], 1)
        self.assertEqual(histories["原因\x1f究明\x1fを\x1f進め"], 1)

    def test_history_denominator_includes_sentence_final_occurrences(self):
        phrases, histories = phrase_observations([node("原因"), node("究明"), node("を", "助詞")])
        self.assertFalse(phrases)
        self.assertEqual(histories, Counter({"原因\x1f究明\x1fを": 1}))

    def test_suffix_supported_without_merging_names_or_skipping_particles(self):
        suffix = [node("静止"), node("画", "接尾辞", "名詞的"),
                  node("を", "助詞"), node("表示", "名詞")]
        self.assertTrue(phrase_observations(suffix)[0])
        for tokens in ([node("東京", detail="固有名詞"), node("画"), *suffix[2:]],
                       [node("原因"), node("の", "助詞"), node("究明"), node("表示")]):
            self.assertFalse(phrase_observations(tokens)[0])

    def test_selection_requires_independent_sentences_and_is_bounded(self):
        key = SEPARATOR.join(["原因", "究明", "を", "進める"])
        words = Counter({"原因": 20, "究明": 10, "を": 300, "進める": 10, "他": 9660})
        pairs = Counter({"を\x1f進める": 3, "究明\x1fを": 10})
        trigrams = Counter({"究明\x1fを\x1f進める": 3})
        args = (Counter({key: 3}), Counter({"原因\x1f究明\x1fを": 5}),
                Counter({key: 2}), words, pairs, trigrams, 10000)
        records, report = select_phrases(*args, 1, 2)
        self.assertEqual(len(records), 1)
        self.assertLess(records[0][1], 0)
        self.assertEqual(report[0]["distinct_sentences"], 2)
        self.assertEqual(select_phrases(*args, 0, 2), ([], []))
        args[2][key] = 1
        self.assertEqual(select_phrases(*args, 1, 2), ([], []))
        with self.assertRaises(ValueError):
            select_phrases(*args, 16385, 2)

    def test_supplemental_reader_excludes_heldout_and_requires_attribution(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            primary = root / "primary.tsv"
            primary.write_text("1\tjpn\t既存の文。\tauthor\n", encoding="utf-8")
            supplemental = root / "extra.jsonl"
            base = {"source_url": "https://example.org/source", "license": "CC0-1.0",
                    "document_id": "sample"}
            records = [{**base, "text": "学習する文。", "split": "train"},
                       {**base, "document_id": "evaluation", "text": "評価する文。", "split": "heldout"}]
            supplemental.write_text("\n".join(json.dumps(r) for r in records), encoding="utf-8")
            actual = list(source_sentences(primary, [supplemental]))
            self.assertEqual([r[0] for r in actual], ["既存の文。", "学習する文。"])
            records[1]["document_id"] = "sample"
            supplemental.write_text("\n".join(json.dumps(r) for r in records), encoding="utf-8")
            with self.assertRaises(ValueError):
                list(source_sentences(primary, [supplemental]))
            records[0].pop("license")
            supplemental.write_text(json.dumps(records[0]), encoding="utf-8")
            with self.assertRaises(ValueError):
                list(source_sentences(primary, [supplemental]))


if __name__ == "__main__":
    unittest.main()
