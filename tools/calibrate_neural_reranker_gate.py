#!/usr/bin/env python3
"""Choose a conservative neural gate on development data and fixed regressions."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import sys

import numpy as np

from export_neural_reranker import quantize
from neural_gate import (
    GATE_FEATURE_NAMES,
    GateModel,
    candidate_group_features,
    fit_logistic_gate,
    gate_score,
    gate_scores,
    winner,
)
from train_neural_reranker import (
    Model,
    add_hashed_ngrams,
    group_rows,
    kanji_ratio,
    load_data,
    model_scores,
    relevant_context_suffix,
)
from train_reranker import Candidate, collect_examples


REGRESSION_ANCHOR_WEIGHT = 4


@dataclass(frozen=True)
class Decision:
    linear_correct: bool
    neural_correct: bool
    same_winner: bool
    neural_gain: float
    linear_penalty: float
    protect_linear_kana: bool
    features: np.ndarray


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("prototype", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("regressions", type=Path)
    parser.add_argument("dictionary", type=Path)
    parser.add_argument("language_model", type=Path)
    parser.add_argument("server", type=Path)
    parser.add_argument("output", type=Path)
    return parser.parse_args()


def decisions_for_groups(groups, split, base_scores, neural_scores, surfaces):
    decisions = []
    for group in groups:
        if group.split != split:
            continue
        features, linear, neural = candidate_group_features(
            group.reading,
            group.context,
            group.start,
            group.end,
            base_scores,
            neural_scores,
            surfaces,
        )
        decisions.append(
            Decision(
                linear == group.gold,
                neural == group.gold,
                linear == neural,
                max(0.0, float(neural_scores[linear] - neural_scores[neural])),
                max(0.0, float(base_scores[neural] - base_scores[linear])),
                surfaces[linear] == group.reading and linear != neural,
                features,
            )
        )
    return decisions


def vectorize_candidates(reading, context, candidates, prototype):
    hash_dim = int(prototype["hash_dim"][0])
    numerical = []
    hashed = []
    features = []
    surfaces = []
    context = relevant_context_suffix(context)
    for candidate in candidates:
        surface = candidate.surface
        base_score = float(candidate.base_score)
        numerical.append(
            [float(value) for value in candidate.features]
            + [
                base_score,
                min(len(reading), 48) / 24.0,
                min(len(surface), 48) / 24.0,
                float(surface == reading),
                kanji_ratio(surface),
            ]
        )
        hashed_row = np.zeros(hash_dim, dtype=np.float32)
        add_hashed_ngrams(hashed_row, "r", reading)
        add_hashed_ngrams(hashed_row, "c", surface)
        if context:
            add_hashed_ngrams(hashed_row, "p", context)
        if candidate.structure:
            add_hashed_ngrams(hashed_row, "m", candidate.structure)
        hashed.append(hashed_row)
        features.append(candidate.features)
        surfaces.append(surface)
    normalized = np.clip(
        (np.asarray(numerical, dtype=np.float32) - prototype["numerical_mean"])
        / prototype["numerical_std"],
        -8.0,
        8.0,
    )
    inputs = np.concatenate((normalized, np.asarray(hashed, dtype=np.float32)), axis=1)
    cost_features = np.asarray(features, dtype=np.float32)
    base_scores = (cost_features @ prototype["linear_weights"]) / float(
        prototype["base_scale"][0]
    )
    return inputs, base_scores, surfaces


def gate_accuracy(decisions, minimum_gain, maximum_penalty):
    correct = 0
    switches = 0
    for decision in decisions:
        use_neural = decision.same_winner or (
            not decision.protect_linear_kana
            and decision.neural_gain >= minimum_gain
            and decision.linear_penalty <= maximum_penalty
        )
        correct += decision.neural_correct if use_neural else decision.linear_correct
        switches += use_neural and not decision.same_winner
    return correct / len(decisions), switches


def fixed_accuracy(decisions, use_neural):
    return sum(
        decision.neural_correct if use_neural else decision.linear_correct
        for decision in decisions
    ) / len(decisions)


def learned_gate_accuracy(decisions, scores, threshold):
    correct = 0
    switches = 0
    for decision, score in zip(decisions, scores, strict=True):
        use_neural = decision.same_winner or (
            not decision.protect_linear_kana and score >= threshold
        )
        correct += decision.neural_correct if use_neural else decision.linear_correct
        switches += use_neural and not decision.same_winner
    return float(correct / len(decisions)), int(switches)


def eligible_training_decisions(decisions):
    return [
        decision
        for decision in decisions
        if not decision.same_winner
        and not decision.protect_linear_kana
        and decision.linear_correct != decision.neural_correct
    ]


def decision_training_arrays(decisions):
    eligible = eligible_training_decisions(decisions)
    features = np.asarray([decision.features for decision in eligible], dtype=np.float32)
    labels = np.asarray([decision.neural_correct for decision in eligible], dtype=np.float32)
    return eligible, features, labels


def out_of_fold_scores(decisions, anchor_decisions=(), folds=5):
    eligible, features, labels = decision_training_arrays(decisions)
    _anchors, anchor_features, anchor_labels = decision_training_arrays(
        anchor_decisions
    )
    if len(eligible) < folds * 2:
        raise SystemExit("too few decisive development examples for the learned gate")
    scores_by_identity = {}
    for fold in range(folds):
        validation = np.asarray(
            [index % folds == fold for index in range(len(eligible))], dtype=bool
        )
        training = ~validation
        training_features = features[training]
        training_labels = labels[training]
        if anchor_features.size:
            training_features = np.concatenate(
                (
                    training_features,
                    np.repeat(anchor_features, REGRESSION_ANCHOR_WEIGHT, axis=0),
                ),
                axis=0,
            )
            training_labels = np.concatenate(
                (
                    training_labels,
                    np.repeat(anchor_labels, REGRESSION_ANCHOR_WEIGHT),
                )
            )
        model = fit_logistic_gate(training_features, training_labels)
        fold_scores = gate_scores(features[validation], model)
        for decision, score in zip(
            np.asarray(eligible, dtype=object)[validation], fold_scores, strict=True
        ):
            scores_by_identity[id(decision)] = float(score)
    return np.asarray(
        [scores_by_identity.get(id(decision), float("-inf")) for decision in decisions],
        dtype=np.float64,
    )


def learned_thresholds(values):
    finite = sorted({float(value) for value in values if math.isfinite(value)})
    if not finite:
        return [0.0]
    thresholds = [finite[0] - 1.0]
    thresholds.extend((left + right) / 2.0 for left, right in zip(finite, finite[1:]))
    thresholds.append(finite[-1] + 1.0)
    return thresholds


def candidate_thresholds(values, include_infinity=False):
    finite = np.asarray([value for value in values if math.isfinite(value)], dtype=np.float64)
    thresholds = {0.0}
    if finite.size:
        for quantile in np.linspace(0.0, 1.0, 65):
            thresholds.add(float(np.quantile(finite, quantile)))
    if include_infinity:
        thresholds.add(float("inf"))
    return sorted(thresholds)


def main() -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = parse_args()
    with np.load(args.prototype) as source:
        prototype = {name: source[name].copy() for name in source.files}
    quantized_first, first_scale = quantize(prototype["first_weight"])
    quantized_output, output_scale = quantize(prototype["output_weight"])
    runtime_model = Model(
        quantized_first.astype(np.float32) * first_scale,
        prototype["first_bias"],
        quantized_output.astype(np.float32) * output_scale,
    )

    numerical, hashed, cost_features, surfaces, groups = load_data(
        args.data, int(prototype["hash_dim"][0])
    )
    normalized = np.clip(
        (numerical - prototype["numerical_mean"]) / prototype["numerical_std"],
        -8.0,
        8.0,
    )
    inputs = np.concatenate((normalized.astype(np.float32), hashed), axis=1)
    base_scores = (cost_features @ prototype["linear_weights"]) / float(
        prototype["base_scale"][0]
    )
    neural_scores = model_scores(runtime_model, inputs, base_scores)
    development = decisions_for_groups(
        groups, "development", base_scores, neural_scores, surfaces
    )
    test = decisions_for_groups(groups, "test", base_scores, neural_scores, surfaces)

    regression_records = json.loads(args.regressions.read_text(encoding="utf-8"))
    samples = [
        (
            index,
            record["reading"],
            record["expected"],
            record.get("context", ""),
        )
        for index, record in enumerate(regression_records)
    ]
    regression_examples, queried = collect_examples(
        samples, args.dictionary, args.language_model, args.server
    )
    if queried != len(samples) or len(regression_examples) != len(samples):
        reached = {
            (example.reading, example.expected, example.context)
            for example in regression_examples
        }
        missing = [
            record
            for record in regression_records
            if (
                record["reading"],
                record["expected"],
                record.get("context", ""),
            ) not in reached
        ]
        raise SystemExit(f"regression candidates not reachable: {missing}")
    regressions = []
    regression_decisions = []
    regression_details = []
    for example in regression_examples:
        candidate_inputs, candidate_base, candidate_surfaces = vectorize_candidates(
            example.reading, example.context, example.candidates, prototype
        )
        candidate_neural = model_scores(runtime_model, candidate_inputs, candidate_base)
        features, linear, neural = candidate_group_features(
            example.reading,
            example.context,
            0,
            len(candidate_surfaces),
            candidate_base,
            candidate_neural,
            candidate_surfaces,
        )
        gold = candidate_surfaces.index(example.expected)
        decision = Decision(
            linear == gold,
            neural == gold,
            linear == neural,
            max(0.0, float(candidate_neural[linear] - candidate_neural[neural])),
            max(0.0, float(candidate_base[neural] - candidate_base[linear])),
            candidate_surfaces[linear] == example.reading and linear != neural,
            features,
        )
        if decision.linear_correct:
            regressions.append(decision)
            regression_decisions.append(decision)
        else:
            regression_decisions.append(None)
        regression_details.append(
            {
                "reading": example.reading,
                "context": example.context,
                "expected": example.expected,
                "linear": candidate_surfaces[linear],
                "neural": candidate_surfaces[neural],
                "neural_gain": decision.neural_gain,
                "linear_penalty": decision.linear_penalty,
                "protect_linear_kana": decision.protect_linear_kana,
            }
        )

    gains = [decision.neural_gain for decision in development + regressions]
    penalties = [decision.linear_penalty for decision in development + regressions]
    minimum_gains = candidate_thresholds(gains)
    maximum_penalties = candidate_thresholds(penalties, include_infinity=True)
    best = None
    for minimum_gain in minimum_gains:
        for maximum_penalty in maximum_penalties:
            regression_accuracy, regression_switches = gate_accuracy(
                regressions, minimum_gain, maximum_penalty
            )
            if regression_accuracy < 1.0:
                continue
            development_accuracy, development_switches = gate_accuracy(
                development, minimum_gain, maximum_penalty
            )
            key = (development_accuracy, -development_switches, minimum_gain, -maximum_penalty)
            if best is None or key > best[0]:
                best = (
                    key,
                    minimum_gain,
                    maximum_penalty,
                    development_accuracy,
                    development_switches,
                    regression_switches,
                )
    if best is None:
        raise SystemExit("no gate preserves every regression example")
    (
        _,
        minimum_gain,
        maximum_penalty,
        fixed_development_accuracy,
        fixed_development_switches,
        fixed_regression_switches,
    ) = best
    fixed_test_accuracy, fixed_test_switches = gate_accuracy(
        test, minimum_gain, maximum_penalty
    )

    _eligible, training_features, training_labels = decision_training_arrays(
        development + regressions * REGRESSION_ANCHOR_WEIGHT
    )
    learned_model = fit_logistic_gate(training_features, training_labels)
    oof_development_scores = out_of_fold_scores(
        development, anchor_decisions=regressions
    )
    final_development_scores = np.asarray(
        [gate_score(decision.features, learned_model) for decision in development],
        dtype=np.float64,
    )
    test_scores = np.asarray(
        [gate_score(decision.features, learned_model) for decision in test],
        dtype=np.float64,
    )
    regression_scores = np.asarray(
        [gate_score(decision.features, learned_model) for decision in regressions],
        dtype=np.float64,
    )
    learned_best = None
    for threshold in learned_thresholds(
        np.concatenate((oof_development_scores, regression_scores))
    ):
        regression_accuracy, regression_switches = learned_gate_accuracy(
            regressions, regression_scores, threshold
        )
        if regression_accuracy < 1.0:
            continue
        development_accuracy, development_switches = learned_gate_accuracy(
            development, oof_development_scores, threshold
        )
        key = (development_accuracy, -development_switches, threshold)
        if learned_best is None or key > learned_best[0]:
            learned_best = (
                key,
                threshold,
                development_accuracy,
                development_switches,
                regression_switches,
            )
    if learned_best is None:
        raise SystemExit("no learned gate preserves every regression example")
    (
        _,
        learned_threshold,
        oof_development_accuracy,
        oof_development_switches,
        learned_regression_switches,
    ) = learned_best
    final_development_accuracy, final_development_switches = learned_gate_accuracy(
        development, final_development_scores, learned_threshold
    )
    learned_test_accuracy, learned_test_switches = learned_gate_accuracy(
        test, test_scores, learned_threshold
    )
    learned_regression_accuracy, _ = learned_gate_accuracy(
        regressions, regression_scores, learned_threshold
    )

    for detail, decision in zip(
        regression_details, regression_decisions, strict=True
    ):
        if decision is not None:
            score = gate_score(decision.features, learned_model)
            detail["learned_gate_score"] = score
            detail["learned_gate_switch"] = (
                not decision.protect_linear_kana and score >= learned_threshold
            )

    result = {
        "format": 2,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "strategy": "regression-anchored candidate-group logistic confidence gate",
        "regression_anchor_weight": REGRESSION_ANCHOR_WEIGHT,
        "feature_names": list(GATE_FEATURE_NAMES),
        "feature_mean": learned_model.mean.tolist(),
        "feature_std": learned_model.std.tolist(),
        "weights": learned_model.weights.tolist(),
        "bias": learned_model.bias,
        "threshold": learned_threshold,
        "fallback_minimum_neural_gain": minimum_gain,
        "fallback_maximum_linear_penalty": maximum_penalty,
        "protect_linear_kana": True,
        "development_examples": len(development),
        "development_linear_accuracy": fixed_accuracy(development, False),
        "development_full_neural_accuracy": fixed_accuracy(development, True),
        "development_fixed_gate_accuracy": fixed_development_accuracy,
        "development_fixed_gate_switches": fixed_development_switches,
        "development_oof_learned_gate_accuracy": oof_development_accuracy,
        "development_oof_learned_gate_switches": oof_development_switches,
        "development_final_learned_gate_accuracy": final_development_accuracy,
        "development_final_learned_gate_switches": final_development_switches,
        "test_examples": len(test),
        "test_linear_accuracy": fixed_accuracy(test, False),
        "test_full_neural_accuracy": fixed_accuracy(test, True),
        "test_fixed_gate_accuracy": fixed_test_accuracy,
        "test_fixed_gate_switches": fixed_test_switches,
        "test_learned_gate_accuracy": learned_test_accuracy,
        "test_learned_gate_switches": learned_test_switches,
        "regression_examples": len(regressions),
        "regression_records_queried": len(regression_records),
        "regression_accuracy": learned_regression_accuracy,
        "regression_learned_gate_switches": learned_regression_switches,
        "regression_fixed_gate_switches": fixed_regression_switches,
        "regression_details": regression_details,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
