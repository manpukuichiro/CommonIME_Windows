#!/usr/bin/env python3

import unittest

import numpy as np

from neural_gate import GATE_FEATURE_NAMES, fit_logistic_gate, gate_scores


class NeuralGateTest(unittest.TestCase):
    def test_logistic_gate_learns_a_separable_candidate_decision(self):
        features = np.zeros((8, len(GATE_FEATURE_NAMES)), dtype=np.float32)
        features[:, 0] = np.asarray([-4, -3, -2, -1, 1, 2, 3, 4], dtype=np.float32)
        labels = np.asarray([0, 0, 0, 0, 1, 1, 1, 1], dtype=np.float32)
        model = fit_logistic_gate(features, labels)
        predictions = gate_scores(features, model) >= 0.0
        self.assertEqual(predictions.tolist(), labels.astype(bool).tolist())
        self.assertTrue(np.all(np.isfinite(model.weights)))
        self.assertTrue(np.all(model.std > 0))


if __name__ == "__main__":
    unittest.main()
