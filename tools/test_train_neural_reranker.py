#!/usr/bin/env python3

import json
from pathlib import Path
import struct
import tempfile
import unittest

import numpy as np

import train_neural_reranker as neural


class NeuralRerankerTest(unittest.TestCase):
    def test_linear_model_reader(self):
        with tempfile.TemporaryDirectory() as directory:
            model_path = Path(directory) / "linear.bin"
            model_path.write_bytes(
                struct.pack("<8sII6h", neural.LINEAR_MAGIC, 1, 6, 256, 128, 0, -256, 512, 64)
            )
            np.testing.assert_allclose(
                neural.load_linear_weights(model_path),
                [1.0, 0.5, 0.0, -1.0, 2.0, 0.25],
            )

    def test_data_loader_preserves_splits_and_gold(self):
        records = []
        for split in ("training", "development", "test"):
            records.append(
                {
                    "reading": "ほんをよむ",
                    "context": "昨日は",
                    "expected": "本を読む",
                    "split": split,
                    "candidates": [
                        {"surface": "本を読む", "base_score": 10, "features": [1, 2, 3, 4, 5, 6], "structure": "構造A"},
                        {"surface": "本を詠む", "base_score": 11, "features": [2, 3, 4, 5, 6, 7], "structure": "構造B"},
                    ],
                }
            )
        with tempfile.TemporaryDirectory() as directory:
            data_path = Path(directory) / "data.jsonl"
            data_path.write_text(
                "".join(json.dumps(record, ensure_ascii=False) + "\n" for record in records),
                encoding="utf-8",
            )
            numerical, hashed, features, surfaces, groups = neural.load_data(data_path, 32)
        self.assertEqual(numerical.shape, (6, len(neural.NUMERIC_NAMES)))
        self.assertEqual(hashed.shape, (6, 32))
        self.assertEqual(features.shape, (6, 6))
        self.assertEqual(surfaces[groups[2].gold], "本を読む")
        self.assertEqual([group.split for group in groups], ["training", "development", "test"])
        self.assertEqual([group.context for group in groups], ["昨日は"] * 3)

    def test_structure_changes_hashed_features_and_can_be_ablated(self):
        record = {
            "reading": "ほんをよむ",
            "expected": "本を読む",
            "split": "test",
            "candidates": [
                {"surface": "本を読む", "base_score": 1, "features": [0] * 6, "structure": "名助動"},
                {"surface": "本を詠む", "base_score": 2, "features": [0] * 6, "structure": "名助名"},
            ],
        }
        with tempfile.TemporaryDirectory() as directory:
            data_path = Path(directory) / "data.jsonl"
            data_path.write_text(
                json.dumps(record, ensure_ascii=False) + "\n", encoding="utf-8"
            )
            _numerical, hashed, _features, _surfaces, _groups = neural.load_data(
                data_path, 32
            )
            _numerical, ablated, _features, _surfaces, _groups = neural.load_data(
                data_path, 32, include_structure=False
            )
        self.assertFalse(np.array_equal(hashed[0], hashed[1]))
        self.assertFalse(np.array_equal(hashed, ablated))

    def test_context_changes_hashed_features(self):
        first = np.zeros(32, dtype=np.float32)
        second = np.zeros(32, dtype=np.float32)
        neural.add_hashed_ngrams(first, "p", "辞書を")
        neural.add_hashed_ngrams(second, "p", "ギターを")
        self.assertFalse(np.array_equal(first, second))

    def test_data_loader_excludes_appended_single_kanji_tail(self):
        candidates = [
            {
                "surface": "正解" if index == 0 else f"候補{index}",
                "base_score": index,
                "features": [index] * 6,
            }
            for index in range(24)
        ]
        candidates.append(
            {"surface": "尾", "base_score": 25, "features": [25] * 6}
        )
        record = {
            "reading": "せいかい",
            "expected": "正解",
            "split": "test",
            "candidates": candidates,
        }
        with tempfile.TemporaryDirectory() as directory:
            data_path = Path(directory) / "data.jsonl"
            data_path.write_text(
                json.dumps(record, ensure_ascii=False) + "\n", encoding="utf-8"
            )
            _numerical, _hashed, _features, surfaces, groups = neural.load_data(
                data_path, 32
            )
        self.assertEqual(groups[0].end - groups[0].start, 24)
        self.assertNotIn("尾", surfaces)

    def test_relevant_context_suffix_stops_at_sentence_boundary(self):
        self.assertEqual(
            neural.relevant_context_suffix("古い文です。辞書を"),
            "辞書を",
        )

    def test_pairwise_training_can_learn_a_separable_feature(self):
        inputs = np.asarray([[0.0], [1.0]] * 24, dtype=np.float32)
        base_scores = np.zeros(48, dtype=np.float32)
        groups = []
        for index in range(24):
            split = "training" if index < 16 else "development" if index < 20 else "test"
            groups.append(neural.Group(index * 2, index * 2 + 2, index * 2, split))
        surfaces = [value for _ in range(24) for value in ("正解", "誤り")]
        args = type(
            "Args",
            (),
            {
                "seed": 1,
                "hidden_size": 4,
                "epochs": 5,
                "batch_size": 8,
                "learning_rate": 0.02,
                "patience": 3,
            },
        )()
        model, _epoch, _history = neural.train(inputs, base_scores, groups, surfaces, args)
        scores = neural.model_scores(model, inputs, base_scores)
        self.assertEqual(neural.accuracy(groups, "test", scores, surfaces), 1.0)

    def test_contextual_contrastive_pairs_use_other_context_gold(self):
        groups = [
            neural.Group(0, 3, 0, "training", "がっき", "新しい"),
            neural.Group(3, 6, 4, "training", "がっき", "音楽の"),
            neural.Group(6, 9, 6, "development", "がっき", "次の"),
        ]
        surfaces = [
            "学期", "楽器", "がっき",
            "学期", "楽器", "がっき",
            "学期", "楽器", "がっき",
        ]
        scores = np.asarray([0.0, -1.0, 2.0, -2.0, 0.0, 2.0, 0.0, -1.0, 2.0])

        gold, alternate, readings = neural.contextual_contrastive_pairs(
            groups, surfaces, scores
        )

        np.testing.assert_array_equal(gold, [0, 4])
        np.testing.assert_array_equal(alternate, [1, 3])
        self.assertEqual(readings, 1)


if __name__ == "__main__":
    unittest.main()
