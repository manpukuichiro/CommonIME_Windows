import json
from pathlib import Path
import tempfile
import unittest

from evaluate_phrase_models import comparisons, length_bucket, metrics, read_cases, supplemental_records


class PhraseEvaluationTests(unittest.TestCase):
    def test_distinguishes_candidate_cap_from_all_returned(self):
        results = [{"rank": rank, "milliseconds": index + 1, "returned_count": 28}
                   for index, rank in enumerate([1, 3, 24, 27, None])]
        result = metrics(results)
        self.assertEqual(result["top1"], 1)
        self.assertEqual(result["top3"], 2)
        self.assertEqual(result["reached_first24"], 3)
        self.assertEqual(result["reached_all_returned"], 4)
        self.assertEqual(result["milliseconds_p95"], 5)

    def test_pairwise_improvement_and_reachability_are_separate(self):
        before = [{"rank": rank} for rank in [None, 27, 1, 24]]
        after = [{"rank": rank} for rank in [27, 23, 2, None]]
        result = comparisons(before, after)
        self.assertEqual(result["rank_improved"], 2)
        self.assertEqual(result["rank_worsened"], 2)
        self.assertEqual(result["first24_gained"], 1)
        self.assertEqual(result["first24_lost"], 1)
        self.assertEqual(result["top1_lost"], 1)

    def test_rejects_document_leakage_and_removes_sentence_duplicates(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "data.jsonl"
            rows = [{"document_id": "a", "split": "train", "text": "ＡＢＣ"},
                    {"document_id": "b", "split": "heldout", "text": "ABC"},
                    {"document_id": "b", "split": "heldout", "text": "分析する"}]
            path.write_text("\n".join(json.dumps(row) for row in rows), encoding="utf-8")
            self.assertEqual([row["text"] for row in supplemental_records(path)], ["分析する"])
            rows.append({"document_id": "a", "split": "heldout", "text": "別の文"})
            path.write_text("\n".join(json.dumps(row) for row in rows), encoding="utf-8")
            with self.assertRaises(ValueError):
                supplemental_records(path)

    def test_target_column_is_accepted(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "cases.tsv"
            path.write_text("reading\ttarget\nげんいんきゅうめい\t原因究明\n", encoding="utf-8")
            self.assertEqual(read_cases(path)[0]["expected"], "原因究明")

    def test_length_boundaries(self):
        self.assertEqual([length_bucket("あ" * length) for length in [8, 9, 16, 17, 24, 25, 40, 41]],
                         ["1-8", "9-16", "9-16", "17-24", "17-24", "25-40", "25-40", "41+"])


if __name__ == "__main__":
    unittest.main()
