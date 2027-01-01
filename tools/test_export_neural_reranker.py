#!/usr/bin/env python3

import unittest

import numpy as np

from export_neural_reranker import (
    average_space_presses,
    gated_scores,
    quantize,
    top_rank_rate,
)
from neural_gate import GATE_FEATURE_NAMES, GateModel
from train_neural_reranker import Group


class ExportNeuralRerankerTest(unittest.TestCase):
    def test_symmetric_int8_quantization(self):
        values = np.asarray([-2.0, -0.5, 0.0, 0.5, 2.0], dtype=np.float32)
        quantized, scale = quantize(values)
        self.assertEqual(quantized.dtype, np.int8)
        self.assertEqual(quantized.tolist(), [-127, -32, 0, 32, 127])
        np.testing.assert_allclose(
            quantized.astype(np.float32) * scale,
            values,
            atol=scale / 2,
        )

    def test_zero_tensor_uses_finite_scale(self):
        quantized, scale = quantize(np.zeros(4, dtype=np.float32))
        self.assertEqual(scale, 1.0)
        self.assertEqual(quantized.tolist(), [0, 0, 0, 0])

    def test_gate_protects_kana_but_accepts_confident_switch(self):
        groups = [
            Group(0, 2, 0, "test", "いる"),
            Group(2, 4, 2, "test", "よみ"),
        ]
        base = np.asarray([0.0, 0.1, 0.0, 0.5], dtype=np.float32)
        neural = np.asarray([1.0, -1.0, 1.0, -1.0], dtype=np.float32)
        scores, switches = gated_scores(
            groups,
            base,
            neural,
            ["いる", "居る", "正解", "改善"],
            minimum_gain=1.0,
            maximum_penalty=1.0,
            protect_linear_kana=True,
        )
        np.testing.assert_allclose(scores[:2], base[:2])
        np.testing.assert_allclose(scores[2:], neural[2:])
        self.assertEqual(switches, 1)

    def test_learned_gate_uses_candidate_group_features(self):
        groups = [Group(0, 2, 0, "test", "よみ", "直前の文脈")]
        base = np.asarray([0.0, 0.4], dtype=np.float32)
        neural = np.asarray([1.0, -1.0], dtype=np.float32)
        weights = np.zeros(len(GATE_FEATURE_NAMES), dtype=np.float32)
        weights[0] = 1.0
        gate = GateModel(
            np.zeros(len(GATE_FEATURE_NAMES), dtype=np.float32),
            np.ones(len(GATE_FEATURE_NAMES), dtype=np.float32),
            weights,
            0.0,
            1.0,
        )
        scores, switches = gated_scores(
            groups,
            base,
            neural,
            ["線形", "神経"],
            minimum_gain=100.0,
            maximum_penalty=0.0,
            protect_linear_kana=True,
            learned_gate=gate,
        )
        np.testing.assert_allclose(scores, neural)
        self.assertEqual(switches, 1)

    def test_rejected_gate_protects_winner_and_reranks_tail(self):
        groups = [Group(0, 4, 2, "test", "よみ")]
        base = np.asarray([0.0, 0.1, 0.2, 0.3], dtype=np.float32)
        neural = np.asarray([2.0, 1.0, 0.0, 0.5], dtype=np.float32)
        scores, switches = gated_scores(
            groups,
            base,
            neural,
            ["線形一位", "候補二", "正解", "候補四"],
            minimum_gain=100.0,
            maximum_penalty=0.0,
            protect_linear_kana=False,
            protect_winner_and_rerank_tail=True,
        )
        order = np.argsort(scores, kind="stable").tolist()
        self.assertEqual(order, [0, 2, 3, 1])
        self.assertEqual(switches, 0)
        self.assertEqual(
            average_space_presses(
                groups, "test", scores, ["線形一位", "候補二", "正解", "候補四"]
            ),
            2.0,
        )
        self.assertEqual(
            top_rank_rate(
                groups,
                "test",
                scores,
                ["線形一位", "候補二", "正解", "候補四"],
                2,
            ),
            1.0,
        )


if __name__ == "__main__":
    unittest.main()
