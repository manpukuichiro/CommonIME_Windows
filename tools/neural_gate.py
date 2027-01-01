#!/usr/bin/env python3
"""Candidate-group confidence features and a tiny logistic gate."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from train_neural_reranker import kanji_ratio, relevant_context_suffix


GATE_FEATURE_NAMES = (
    "neural_gain",
    "linear_penalty",
    "neural_margin",
    "linear_margin",
    "candidate_count",
    "reading_length",
    "context_length",
    "linear_surface_length",
    "neural_surface_length",
    "linear_same_as_reading",
    "neural_same_as_reading",
    "kanji_ratio_delta",
)


@dataclass(frozen=True)
class GateModel:
    mean: np.ndarray
    std: np.ndarray
    weights: np.ndarray
    bias: float
    threshold: float = 0.0


def winner(start: int, end: int, scores: np.ndarray, surfaces: list[str]) -> int:
    return min(range(start, end), key=lambda index: (float(scores[index]), surfaces[index]))


def _winner_margin(start: int, end: int, scores: np.ndarray, surfaces: list[str]) -> float:
    ordered = sorted(
        range(start, end), key=lambda index: (float(scores[index]), surfaces[index])
    )
    if len(ordered) < 2:
        return 0.0
    return max(0.0, float(scores[ordered[1]] - scores[ordered[0]]))


def candidate_group_features(
    reading: str,
    context: str,
    start: int,
    end: int,
    base_scores: np.ndarray,
    neural_scores: np.ndarray,
    surfaces: list[str],
) -> tuple[np.ndarray, int, int]:
    linear = winner(start, end, base_scores, surfaces)
    neural = winner(start, end, neural_scores, surfaces)
    linear_surface = surfaces[linear]
    neural_surface = surfaces[neural]
    relevant_context = relevant_context_suffix(context)
    features = np.asarray(
        [
            max(0.0, float(neural_scores[linear] - neural_scores[neural])),
            max(0.0, float(base_scores[neural] - base_scores[linear])),
            _winner_margin(start, end, neural_scores, surfaces),
            _winner_margin(start, end, base_scores, surfaces),
            min(end - start, 24) / 24.0,
            min(len(reading), 48) / 24.0,
            min(len(relevant_context), 16) / 16.0,
            min(len(linear_surface), 48) / 24.0,
            min(len(neural_surface), 48) / 24.0,
            float(linear_surface == reading),
            float(neural_surface == reading),
            kanji_ratio(neural_surface) - kanji_ratio(linear_surface),
        ],
        dtype=np.float32,
    )
    return features, linear, neural


def fit_logistic_gate(
    features: np.ndarray,
    labels: np.ndarray,
    regularization: float = 1.0,
    maximum_iterations: int = 80,
) -> GateModel:
    if features.ndim != 2 or features.shape[1] != len(GATE_FEATURE_NAMES):
        raise ValueError("gate features have an incompatible shape")
    if labels.shape != (features.shape[0],) or features.shape[0] < 2:
        raise ValueError("gate labels have an incompatible shape")
    if set(np.unique(labels).tolist()) != {0.0, 1.0}:
        raise ValueError("gate training requires both decision classes")

    mean = features.mean(axis=0, dtype=np.float64)
    std = features.std(axis=0, dtype=np.float64)
    std = np.where(std < 1e-6, 1.0, std)
    normalized = (features.astype(np.float64) - mean) / std
    design = np.concatenate(
        (normalized, np.ones((normalized.shape[0], 1), dtype=np.float64)), axis=1
    )
    parameters = np.zeros(design.shape[1], dtype=np.float64)
    penalty = np.eye(design.shape[1], dtype=np.float64) * regularization
    penalty[-1, -1] = 0.0
    labels64 = labels.astype(np.float64)
    for _ in range(maximum_iterations):
        logits = np.clip(design @ parameters, -30.0, 30.0)
        probabilities = 1.0 / (1.0 + np.exp(-logits))
        gradient = design.T @ (probabilities - labels64) + penalty @ parameters
        curvature = probabilities * (1.0 - probabilities)
        hessian = design.T @ (design * curvature[:, None]) + penalty
        try:
            update = np.linalg.solve(hessian, gradient)
        except np.linalg.LinAlgError:
            update = np.linalg.lstsq(hessian, gradient, rcond=None)[0]
        parameters -= update
        if float(np.max(np.abs(update))) < 1e-7:
            break
    return GateModel(
        mean.astype(np.float32),
        std.astype(np.float32),
        parameters[:-1].astype(np.float32),
        float(np.float32(parameters[-1])),
    )


def gate_scores(features: np.ndarray, model: GateModel) -> np.ndarray:
    normalized = (features.astype(np.float32) - model.mean) / model.std
    return normalized @ model.weights + np.float32(model.bias)


def gate_score(features: np.ndarray, model: GateModel) -> float:
    return float(gate_scores(features.reshape(1, -1), model)[0])
