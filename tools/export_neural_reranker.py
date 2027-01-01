#!/usr/bin/env python3
"""Export the NumPy prototype to CommonIME's compact runtime format."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import struct

import numpy as np

from neural_gate import (
    GATE_FEATURE_NAMES,
    GateModel,
    candidate_group_features,
    gate_score,
)
from train_neural_reranker import (
    Model,
    NUMERIC_NAMES,
    accuracy,
    group_rows,
    load_data,
    model_scores,
    reciprocal_rank,
)


MAGIC = b"CINN0006"
VERSION = 6
LINEAR_FEATURE_COUNT = 6
PROTECT_LINEAR_KANA = 1
LEARNED_CANDIDATE_GATE = 2
PROTECT_WINNER_AND_RERANK_TAIL = 4


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("prototype", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--gate-config", type=Path, required=True)
    return parser.parse_args()


def quantize(values: np.ndarray) -> tuple[np.ndarray, float]:
    maximum = float(np.max(np.abs(values))) if values.size else 0.0
    scale = maximum / 127.0 if maximum > 1e-12 else 1.0
    quantized = np.clip(np.rint(values / scale), -127, 127).astype(np.int8)
    return quantized, scale


def gated_scores(
    groups,
    base_scores,
    neural_scores,
    surfaces,
    minimum_gain,
    maximum_penalty,
    protect_linear_kana,
    learned_gate=None,
    protect_winner_and_rerank_tail=False,
):
    output = base_scores.copy()
    switches = 0
    for group in groups:
        features, linear, neural = candidate_group_features(
            group.reading,
            group.context,
            group.start,
            group.end,
            base_scores,
            neural_scores,
            surfaces,
        )
        protect = (
            protect_linear_kana
            and linear != neural
            and surfaces[linear] == group.reading
        )
        if learned_gate is None:
            gate_accepts = (
                float(neural_scores[linear] - neural_scores[neural]) >= minimum_gain
                and float(base_scores[neural] - base_scores[linear]) <= maximum_penalty
            )
        else:
            gate_accepts = gate_score(features, learned_gate) >= learned_gate.threshold
        use_neural = linear == neural or (not protect and gate_accepts)
        if use_neural:
            output[group.start : group.end] = neural_scores[group.start : group.end]
            switches += linear != neural
        elif protect_winner_and_rerank_tail:
            output[group.start : group.end] = neural_scores[group.start : group.end]
            tail_scores = [
                float(neural_scores[index])
                for index in range(group.start, group.end)
                if index != linear
            ]
            if tail_scores:
                output[linear] = np.nextafter(
                    np.float32(min(tail_scores)), np.float32("-inf")
                )
    return output, switches


def average_space_presses(groups, split, scores, surfaces):
    selected = [group for group in groups if group.split == split]
    if not selected:
        return 0.0
    total = 0
    for group in selected:
        order = sorted(
            range(group.start, group.end),
            key=lambda index: (float(scores[index]), surfaces[index]),
        )
        total += order.index(group.gold) + 1
    return total / len(selected)


def top_rank_rate(groups, split, scores, surfaces, maximum_rank):
    selected = [group for group in groups if group.split == split]
    if not selected:
        return 0.0
    reached = 0
    for group in selected:
        order = sorted(
            range(group.start, group.end),
            key=lambda index: (float(scores[index]), surfaces[index]),
        )
        reached += order.index(group.gold) < maximum_rank
    return reached / len(selected)


def subset_accuracy(groups, scores, surfaces, predicate):
    selected = [group for group in groups if group.split == "test" and predicate(group)]
    if not selected:
        return 0.0
    return sum(
        min(
            range(group.start, group.end),
            key=lambda index: (float(scores[index]), surfaces[index]),
        )
        == group.gold
        for group in selected
    ) / len(selected)


def main() -> int:
    args = parse_args()
    with np.load(args.prototype) as prototype:
        first_weight = prototype["first_weight"].astype(np.float32)
        first_bias = prototype["first_bias"].astype(np.float32)
        full_output_weight = prototype["output_weight"].astype(np.float32)
        numerical_mean = prototype["numerical_mean"].astype(np.float32)
        numerical_std = prototype["numerical_std"].astype(np.float32)
        linear_weights = prototype["linear_weights"].astype(np.float32)
        base_scale = float(prototype["base_scale"][0])
        hash_dim = int(prototype["hash_dim"][0])
        structure_features = int(prototype.get("structure_features", [0])[0])

    if structure_features != 1:
        raise SystemExit("prototype does not contain morphology structure features")

    gate = json.loads(args.gate_config.read_text(encoding="utf-8"))
    gate_format = int(gate.get("format", 1))
    if gate_format == 2:
        if tuple(gate.get("feature_names", ())) != GATE_FEATURE_NAMES:
            raise SystemExit("learned gate feature names are incompatible")
        learned_gate = GateModel(
            np.asarray(gate["feature_mean"], dtype=np.float32),
            np.asarray(gate["feature_std"], dtype=np.float32),
            np.asarray(gate["weights"], dtype=np.float32),
            float(gate["bias"]),
            float(gate["threshold"]),
        )
        minimum_gain = float(gate["fallback_minimum_neural_gain"])
        maximum_penalty = float(gate["fallback_maximum_linear_penalty"])
        runtime_magic = MAGIC
        runtime_version = VERSION
    elif gate_format == 1:
        if structure_features:
            raise SystemExit(
                "morphology structure features require the v5 learned gate format"
            )
        learned_gate = None
        minimum_gain = float(gate["minimum_neural_gain"])
        maximum_penalty = float(gate["maximum_linear_penalty"])
        runtime_magic = b"CINN0003"
        runtime_version = 3
    else:
        raise SystemExit("unsupported neural gate format")
    protect_linear_kana = bool(gate["protect_linear_kana"])
    if not all(np.isfinite(value) and value >= 0 for value in (minimum_gain, maximum_penalty)):
        raise SystemExit("gate thresholds must be finite and nonnegative")
    numeric_count = len(NUMERIC_NAMES)
    output_weight = full_output_weight
    hidden_size = first_bias.size
    input_size = numeric_count + hash_dim
    expected_shapes = {
        "first_weight": (input_size, hidden_size),
        "first_bias": (hidden_size,),
        "output_weight": (hidden_size,),
        "numerical_mean": (numeric_count,),
        "numerical_std": (numeric_count,),
        "linear_weights": (LINEAR_FEATURE_COUNT,),
    }
    actual = {
        "first_weight": first_weight.shape,
        "first_bias": first_bias.shape,
        "output_weight": output_weight.shape,
        "numerical_mean": numerical_mean.shape,
        "numerical_std": numerical_std.shape,
        "linear_weights": linear_weights.shape,
    }
    if actual != expected_shapes or hash_dim != 128 or hidden_size != 32:
        raise SystemExit(f"incompatible neural prototype shapes: {actual}")
    if not all(
        np.all(np.isfinite(values))
        for values in (
            first_weight,
            first_bias,
            full_output_weight,
            numerical_mean,
            numerical_std,
            linear_weights,
        )
    ) or not np.isfinite(base_scale) or base_scale <= 0:
        raise SystemExit("neural prototype contains invalid values")
    if np.any(numerical_std <= 0):
        raise SystemExit("neural prototype contains an invalid standard deviation")
    if learned_gate is not None:
        expected_gate_shape = (len(GATE_FEATURE_NAMES),)
        if (
            learned_gate.mean.shape != expected_gate_shape
            or learned_gate.std.shape != expected_gate_shape
            or learned_gate.weights.shape != expected_gate_shape
            or not all(
                np.all(np.isfinite(values))
                for values in (
                    learned_gate.mean,
                    learned_gate.std,
                    learned_gate.weights,
                )
            )
            or np.any(learned_gate.std <= 0)
            or not np.isfinite(learned_gate.bias)
            or not np.isfinite(learned_gate.threshold)
        ):
            raise SystemExit("learned gate parameters are invalid")

    quantized_first, first_scale = quantize(first_weight)
    quantized_output, output_scale = quantize(output_weight)
    runtime_model = Model(
        quantized_first.astype(np.float32) * first_scale,
        first_bias,
        quantized_output.astype(np.float32) * output_scale,
    )

    numerical, hashed, cost_features, surfaces, groups = load_data(args.data, hash_dim)
    training_rows = group_rows(groups, "training")
    normalized = np.clip((numerical - numerical_mean) / numerical_std, -8.0, 8.0)
    inputs = np.concatenate((normalized.astype(np.float32), hashed), axis=1)
    installed_scores = (cost_features @ linear_weights) / base_scale
    full_model = Model(first_weight, first_bias, full_output_weight)
    float_neural_scores = model_scores(full_model, inputs, installed_scores)
    full_scores = float_neural_scores
    runtime_neural_scores = model_scores(runtime_model, inputs, installed_scores)
    float_scores, float_switches = gated_scores(
        groups,
        installed_scores,
        float_neural_scores,
        surfaces,
        minimum_gain,
        maximum_penalty,
        protect_linear_kana,
        learned_gate,
        True,
    )
    runtime_scores, runtime_switches = gated_scores(
        groups,
        installed_scores,
        runtime_neural_scores,
        surfaces,
        minimum_gain,
        maximum_penalty,
        protect_linear_kana,
        learned_gate,
        True,
    )
    (
        ablation_numerical,
        ablation_hashed,
        ablation_cost_features,
        ablation_surfaces,
        ablation_groups,
    ) = load_data(args.data, hash_dim, include_context=False)
    if (
        not np.array_equal(ablation_numerical, numerical)
        or not np.array_equal(ablation_cost_features, cost_features)
        or ablation_surfaces != surfaces
        or ablation_groups != groups
    ):
        raise SystemExit("context ablation changed non-context evaluation data")
    ablation_inputs = np.concatenate(
        (normalized.astype(np.float32), ablation_hashed), axis=1
    )
    ablation_neural_scores = model_scores(
        runtime_model, ablation_inputs, installed_scores
    )
    ablation_scores, _ablation_switches = gated_scores(
        groups,
        installed_scores,
        ablation_neural_scores,
        surfaces,
        minimum_gain,
        maximum_penalty,
        protect_linear_kana,
        learned_gate,
        True,
    )
    (
        structure_ablation_numerical,
        structure_ablation_hashed,
        structure_ablation_cost_features,
        structure_ablation_surfaces,
        structure_ablation_groups,
    ) = load_data(args.data, hash_dim, include_structure=False)
    if (
        not np.array_equal(structure_ablation_numerical, numerical)
        or not np.array_equal(structure_ablation_cost_features, cost_features)
        or structure_ablation_surfaces != surfaces
        or structure_ablation_groups != groups
    ):
        raise SystemExit("structure ablation changed non-structure evaluation data")
    structure_ablation_inputs = np.concatenate(
        (normalized.astype(np.float32), structure_ablation_hashed), axis=1
    )
    structure_ablation_neural_scores = model_scores(
        runtime_model, structure_ablation_inputs, installed_scores
    )
    structure_ablation_scores, _structure_ablation_switches = gated_scores(
        groups,
        installed_scores,
        structure_ablation_neural_scores,
        surfaces,
        minimum_gain,
        maximum_penalty,
        protect_linear_kana,
        learned_gate,
        True,
    )

    header = struct.pack(
        "<8sIIIIfffffI",
        runtime_magic,
        runtime_version,
        numeric_count,
        hash_dim,
        hidden_size,
        first_scale,
        output_scale,
        base_scale,
        minimum_gain,
        maximum_penalty,
        (PROTECT_LINEAR_KANA if protect_linear_kana else 0)
        | (LEARNED_CANDIDATE_GATE if learned_gate is not None else 0)
        | PROTECT_WINNER_AND_RERANK_TAIL,
    )
    sections = [
        header,
        numerical_mean.astype("<f4").tobytes(),
        numerical_std.astype("<f4").tobytes(),
        linear_weights.astype("<f4").tobytes(),
        quantized_first.tobytes(),
        first_bias.astype("<f4").tobytes(),
        quantized_output.tobytes(),
    ]
    if learned_gate is not None:
        sections.extend(
            (
                learned_gate.mean.astype("<f4").tobytes(),
                learned_gate.std.astype("<f4").tobytes(),
                learned_gate.weights.astype("<f4").tobytes(),
                struct.pack("<ff", learned_gate.bias, learned_gate.threshold),
            )
        )
    data = b"".join(sections)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(data)

    test_groups = [group for group in groups if group.split == "test"]
    prediction_agreement = sum(
        min(
            range(group.start, group.end),
            key=lambda index: (float(float_scores[index]), surfaces[index]),
        )
        == min(
            range(group.start, group.end),
            key=lambda index: (float(runtime_scores[index]), surfaces[index]),
        )
        for group in test_groups
    ) / len(test_groups)
    metadata = {
        "format": runtime_version,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "architecture": "context-and-morphology-aware int8 one-hidden-layer tanh residual reranker",
        "numeric_feature_count": numeric_count,
        "hash_dimension": hash_dim,
        "hidden_size": hidden_size,
        "gate_minimum_neural_gain": minimum_gain,
        "gate_maximum_linear_penalty": maximum_penalty,
        "gate_strategy": (
            gate.get("strategy", "candidate-group logistic confidence gate")
            if learned_gate is not None
            else "fixed thresholds"
        ),
        "regression_anchor_weight": gate.get("regression_anchor_weight", 0),
        "gate_feature_names": list(GATE_FEATURE_NAMES) if learned_gate is not None else [],
        "gate_threshold": learned_gate.threshold if learned_gate is not None else None,
        "protect_linear_kana": protect_linear_kana,
        "protect_winner_and_rerank_tail": True,
        "first_weight_scale": first_scale,
        "output_weight_scale": output_scale,
        "model_bytes": len(data),
        "model_sha256": hashlib.sha256(data).hexdigest().upper(),
        "prototype_sha256": hashlib.sha256(args.prototype.read_bytes()).hexdigest().upper(),
        "data_sha256": hashlib.sha256(args.data.read_bytes()).hexdigest().upper(),
        "full_neural_test_accuracy": accuracy(groups, "test", full_scores, surfaces),
        "gated_float_test_accuracy": accuracy(groups, "test", float_scores, surfaces),
        "quantized_test_accuracy": accuracy(groups, "test", runtime_scores, surfaces),
        "full_neural_test_mrr": reciprocal_rank(groups, "test", full_scores, surfaces),
        "gated_float_test_mrr": reciprocal_rank(groups, "test", float_scores, surfaces),
        "quantized_test_mrr": reciprocal_rank(groups, "test", runtime_scores, surfaces),
        "installed_linear_test_average_space_presses": average_space_presses(
            groups, "test", installed_scores, surfaces
        ),
        "full_neural_test_average_space_presses": average_space_presses(
            groups, "test", full_scores, surfaces
        ),
        "quantized_test_average_space_presses": average_space_presses(
            groups, "test", runtime_scores, surfaces
        ),
        "quantized_test_within_two_spaces": top_rank_rate(
            groups, "test", runtime_scores, surfaces, 2
        ),
        "quantized_test_within_three_spaces": top_rank_rate(
            groups, "test", runtime_scores, surfaces, 3
        ),
        "contextual_test_examples": sum(
            group.split == "test" and bool(group.context) for group in groups
        ),
        "contextual_full_neural_test_accuracy": subset_accuracy(
            groups, runtime_neural_scores, surfaces, lambda group: bool(group.context)
        ),
        "contextual_gated_test_accuracy": subset_accuracy(
            groups, runtime_scores, surfaces, lambda group: bool(group.context)
        ),
        "context_feature_ablation_full_test_accuracy": accuracy(
            groups, "test", ablation_neural_scores, surfaces
        ),
        "context_feature_ablation_gated_test_accuracy": accuracy(
            groups, "test", ablation_scores, surfaces
        ),
        "structure_feature_ablation_full_test_accuracy": accuracy(
            groups, "test", structure_ablation_neural_scores, surfaces
        ),
        "structure_feature_ablation_gated_test_accuracy": accuracy(
            groups, "test", structure_ablation_scores, surfaces
        ),
        "gated_float_switches": float_switches,
        "quantized_gate_switches": runtime_switches,
        "test_top1_agreement": prediction_agreement,
    }
    if args.metadata:
        args.metadata.parent.mkdir(parents=True, exist_ok=True)
        args.metadata.write_text(
            json.dumps(metadata, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
    print(json.dumps(metadata, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
