#!/usr/bin/env python3

import unittest
from unittest.mock import patch

from prepare_neural_reranker_data import (
    choose_split,
    collect_examples_parallel,
    select_hard_training_examples,
)
from train_reranker import Candidate, Example, parse_candidates


class PrepareNeuralRerankerDataTest(unittest.TestCase):
    def test_candidate_parser_accepts_structure_and_legacy_rows(self):
        surface = "本を読む".encode("utf-8").hex()
        structure = "構造".encode("utf-8").hex()
        parsed = parse_candidates(
            f"{surface}:10:1,2,3,4,5,6:{structure}\t{surface}:11:6,5,4,3,2,1\n"
        )

        self.assertEqual(parsed[0].structure, "構造")
        self.assertEqual(parsed[1].structure, "")

    def test_parallel_collection_restores_sample_order(self):
        samples = [
            (index, f"よみ{index}", f"表記{index}", f"文脈{index}")
            for index in range(80)
        ]

        def fake_collect(
            chunk, _dictionary, _language_model, _server, maximum_candidates=24, beam_width=0
        ):
            self.assertEqual(maximum_candidates, 24)
            self.assertEqual(beam_width, 40)
            examples = [
                Example(expected, (), index, reading, context)
                for index, reading, expected, context in reversed(chunk)
                if index % 7 != 0
            ]
            return examples, len(chunk)

        with patch(
            "prepare_neural_reranker_data.collect_examples",
            side_effect=fake_collect,
        ):
            examples, queried = collect_examples_parallel(
                samples, "dictionary", "language-model", "server", 4
            )

        self.assertEqual(queried, len(samples))
        self.assertEqual(
            [example.expected for example in examples],
            [
                expected
                for index, _reading, expected, _context in samples
                if index % 7 != 0
            ],
        )

    def test_hard_examples_are_wrong_runtime_top1_and_do_not_leak(self):
        wrong = Candidate("誤り", 1, (0, 0, 0, 0, 0, 0))
        correct = Candidate("正解", 2, (0, 0, 0, 0, 0, 0))
        base = [Example("既存", (wrong, correct), 1, "きそん", "")]
        candidates = [
            Example("既存", (wrong, correct), 2, "きそん", ""),
            Example("正解", (wrong, correct), 3, "たいしょう", "文脈"),
            Example("首位", (Candidate("首位", 1, wrong.features), correct), 4, "せんとう", ""),
            Example("監査", (wrong, correct), 5, "かんさ", "別文脈"),
            Example("正解", (wrong, correct), 6, "たいしょう", "文脈"),
        ]

        selected = select_hard_training_examples(
            base, candidates, {("かんさ", "監査")}
        )

        self.assertEqual(
            [(item.reading, item.expected, item.context) for item in selected],
            [("たいしょう", "正解", "文脈")],
        )

    def test_hard_examples_are_always_training_only(self):
        development = Example("正解", (), 10, "よみ", "")
        test = Example("正解", (), 15, "よみ", "")

        self.assertEqual(choose_split(development, False), "development")
        self.assertEqual(choose_split(test, False), "test")
        self.assertEqual(choose_split(development, True), "training")
        self.assertEqual(choose_split(test, True), "training")

    def test_runtime_models_are_forwarded_for_hard_mining(self):
        samples = [(0, "よみ", "表記", "文脈")]
        with patch(
            "prepare_neural_reranker_data.collect_examples",
            return_value=([], 1),
        ) as collect:
            collect_examples_parallel(
                samples,
                "dictionary",
                "language-model",
                "server",
                1,
                beam_width=32,
                linear_model="linear-model",
                neural_model="neural-model",
            )

        collect.assert_called_once_with(
            samples,
            "dictionary",
            "language-model",
            "server",
            beam_width=32,
            linear_model="linear-model",
            neural_model="neural-model",
        )


if __name__ == "__main__":
    unittest.main()
