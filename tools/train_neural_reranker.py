#!/usr/bin/env python3
"""Train a small NumPy MLP that reranks CommonIME candidate lists.

This is an offline prototype.  It preserves the installed linear score and
learns a bounded nonlinear residual from cost features plus hashed character
n-grams of the reading and candidate surface.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import json
import math
from pathlib import Path
import struct
import sys
import time
import zlib

import numpy as np


LINEAR_MAGIC = b"CIRANK01"
LINEAR_WEIGHT_SCALE = 256
NUMERIC_NAMES = (
    "word_cost",
    "connection_cost",
    "grammar_cost",
    "language_model_cost",
    "semantic_cost",
    "structure_cost",
    "base_score",
    "reading_length",
    "surface_length",
    "same_as_reading",
    "kanji_ratio",
)
CONTEXT_BOUNDARIES = "。！？!?；;\n\r\u2028\u2029"
MAXIMUM_CONTEXT_LENGTH = 16
MAXIMUM_RUNTIME_CANDIDATES = 24


@dataclass(frozen=True)
class Group:
    start: int
    end: int
    gold: int
    split: str
    reading: str = ""
    context: str = ""


@dataclass
class Model:
    first_weight: np.ndarray
    first_bias: np.ndarray
    output_weight: np.ndarray


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--metadata", type=Path)
    parser.add_argument("--data-metadata", type=Path)
    parser.add_argument("--linear-model", type=Path, required=True)
    parser.add_argument("--epochs", type=int, default=40)
    parser.add_argument("--hidden-size", type=int, default=32)
    parser.add_argument("--hash-dim", type=int, default=128)
    parser.add_argument("--batch-size", type=int, default=128)
    parser.add_argument("--learning-rate", type=float, default=0.003)
    parser.add_argument("--patience", type=int, default=8)
    parser.add_argument("--seed", type=int, default=20260823)
    parser.add_argument("--context-contrast-weight", type=int, default=0)
    parser.add_argument("--initial-prototype", type=Path)
    return parser.parse_args()


def load_linear_weights(path: Path) -> np.ndarray:
    data = path.read_bytes()
    if len(data) < 16:
        raise ValueError("linear reranker is truncated")
    magic, version, count = struct.unpack_from("<8sII", data)
    if magic != LINEAR_MAGIC or version != 1 or count != 6 or len(data) != 16 + count * 2:
        raise ValueError("linear reranker has an incompatible format")
    quantized = struct.unpack_from("<" + "h" * count, data, 16)
    return np.asarray(quantized, dtype=np.float32) / LINEAR_WEIGHT_SCALE


def add_hashed_ngrams(vector: np.ndarray, namespace: str, text: str) -> None:
    bordered = "^" + text + "$"
    token_count = 0
    for width in (1, 2, 3):
        for start in range(max(0, len(bordered) - width + 1)):
            token = f"{namespace}{width}:{bordered[start:start + width]}".encode("utf-8")
            value = zlib.crc32(token) & 0xFFFFFFFF
            sign_value = zlib.crc32(b"sign:" + token) & 0xFFFFFFFF
            vector[value % vector.size] += 1.0 if sign_value & 1 else -1.0
            token_count += 1
    if token_count:
        vector /= math.sqrt(token_count)


def relevant_context_suffix(text: str) -> str:
    boundary = max((text.rfind(character) for character in CONTEXT_BOUNDARIES), default=-1)
    if boundary >= 0:
        text = text[boundary + 1 :]
    return text.strip()[-MAXIMUM_CONTEXT_LENGTH:]


def kanji_ratio(text: str) -> float:
    if not text:
        return 0.0
    kanji = sum(
        1
        for character in text
        if "\u3400" <= character <= "\u4dbf"
        or "\u4e00" <= character <= "\u9fff"
        or "\uf900" <= character <= "\ufaff"
    )
    return kanji / len(text)


def load_data(
    path: Path,
    hash_dim: int,
    include_context: bool = True,
    include_structure: bool = True,
):
    numerical_rows: list[list[float]] = []
    hashed_rows: list[np.ndarray] = []
    feature_rows: list[list[float]] = []
    surfaces: list[str] = []
    groups: list[Group] = []
    with path.open("r", encoding="utf-8") as source:
        for line_number, line in enumerate(source, 1):
            record = json.loads(line)
            reading = record["reading"]
            expected = record["expected"]
            context = relevant_context_suffix(record.get("context", ""))
            # Single-kanji assistance is appended after the ordinary N-best and is
            # never allowed to become the default conversion.  Older prepared data
            # can contain that tail, so train and evaluate only the runtime Top 24.
            candidates = record["candidates"][:MAXIMUM_RUNTIME_CANDIDATES]
            start = len(surfaces)
            gold = None
            for candidate in candidates:
                surface = candidate["surface"]
                features = [float(value) for value in candidate["features"]]
                if len(features) != 6:
                    raise ValueError(f"line {line_number}: expected six cost features")
                base_score = float(candidate["base_score"])
                numerical_rows.append(
                    features
                    + [
                        base_score,
                        min(len(reading), 48) / 24.0,
                        min(len(surface), 48) / 24.0,
                        float(surface == reading),
                        kanji_ratio(surface),
                    ]
                )
                hashed = np.zeros(hash_dim, dtype=np.float32)
                add_hashed_ngrams(hashed, "r", reading)
                add_hashed_ngrams(hashed, "c", surface)
                if include_context and context:
                    add_hashed_ngrams(hashed, "p", context)
                structure = candidate.get("structure", "")
                if include_structure and structure:
                    add_hashed_ngrams(hashed, "m", structure)
                hashed_rows.append(hashed)
                feature_rows.append(features)
                surfaces.append(surface)
                if surface == expected:
                    gold = len(surfaces) - 1
            if gold is None or len(surfaces) - start < 2:
                del numerical_rows[start:]
                del hashed_rows[start:]
                del feature_rows[start:]
                del surfaces[start:]
                continue
            groups.append(
                Group(start, len(surfaces), gold, record["split"], reading, context)
            )
    if not groups:
        raise ValueError("no usable neural reranker examples")
    return (
        np.asarray(numerical_rows, dtype=np.float32),
        np.asarray(hashed_rows, dtype=np.float32),
        np.asarray(feature_rows, dtype=np.float32),
        surfaces,
        groups,
    )


def group_rows(groups: list[Group], split: str) -> np.ndarray:
    rows = [index for group in groups if group.split == split for index in range(group.start, group.end)]
    return np.asarray(rows, dtype=np.int64)


def model_scores(model: Model, inputs: np.ndarray, base_scores: np.ndarray) -> np.ndarray:
    output = np.empty(inputs.shape[0], dtype=np.float32)
    for start in range(0, inputs.shape[0], 4096):
        end = min(inputs.shape[0], start + 4096)
        hidden = np.tanh(inputs[start:end] @ model.first_weight + model.first_bias)
        output[start:end] = base_scores[start:end] + hidden @ model.output_weight
    return output


def best_candidate(group: Group, scores: np.ndarray, surfaces: list[str]) -> int:
    return min(
        range(group.start, group.end),
        key=lambda index: (float(scores[index]), surfaces[index]),
    )


def accuracy(groups: list[Group], split: str, scores: np.ndarray, surfaces: list[str]) -> float:
    selected = [group for group in groups if group.split == split]
    if not selected:
        return 0.0
    return sum(best_candidate(group, scores, surfaces) == group.gold for group in selected) / len(selected)


def reciprocal_rank(
    groups: list[Group], split: str, scores: np.ndarray, surfaces: list[str]
) -> float:
    selected = [group for group in groups if group.split == split]
    total = 0.0
    for group in selected:
        order = sorted(
            range(group.start, group.end),
            key=lambda index: (float(scores[index]), surfaces[index]),
        )
        total += 1.0 / (order.index(group.gold) + 1)
    return total / len(selected) if selected else 0.0


def hardest_pairs(groups: list[Group], split: str, scores: np.ndarray):
    gold_rows = []
    negative_rows = []
    for group in groups:
        if group.split != split:
            continue
        negative = min(
            (index for index in range(group.start, group.end) if index != group.gold),
            key=lambda index: scores[index],
        )
        gold_rows.append(group.gold)
        negative_rows.append(negative)
    return np.asarray(gold_rows, dtype=np.int64), np.asarray(negative_rows, dtype=np.int64)


def contextual_contrastive_readings(
    groups: list[Group], surfaces: list[str]
) -> set[str]:
    variants: dict[str, set[str]] = {}
    for group in groups:
        if group.split != "training" or not group.context:
            continue
        variants.setdefault(group.reading, set()).add(surfaces[group.gold])
    return {reading for reading, expected in variants.items() if len(expected) >= 2}


def contextual_contrastive_pairs(
    groups: list[Group], surfaces: list[str], scores: np.ndarray
):
    contrastive_readings = contextual_contrastive_readings(groups, surfaces)
    variants: dict[str, set[str]] = {reading: set() for reading in contrastive_readings}
    for group in groups:
        if (
            group.split == "training"
            and group.context
            and group.reading in contrastive_readings
        ):
            variants[group.reading].add(surfaces[group.gold])

    gold_rows = []
    alternate_rows = []
    for group in groups:
        expected_variants = variants.get(group.reading)
        if group.split != "training" or not group.context or not expected_variants:
            continue
        gold_surface = surfaces[group.gold]
        alternates = [
            index
            for index in range(group.start, group.end)
            if index != group.gold
            and surfaces[index] in expected_variants
            and surfaces[index] != gold_surface
        ]
        if not alternates:
            continue
        gold_rows.append(group.gold)
        alternate_rows.append(min(alternates, key=lambda index: scores[index]))
    return (
        np.asarray(gold_rows, dtype=np.int64),
        np.asarray(alternate_rows, dtype=np.int64),
        len(contrastive_readings),
    )


def subset_accuracy(
    groups: list[Group],
    split: str,
    scores: np.ndarray,
    surfaces: list[str],
    readings: set[str],
) -> tuple[float, int]:
    selected = [
        group
        for group in groups
        if group.split == split and group.context and group.reading in readings
    ]
    if not selected:
        return 0.0, 0
    correct = sum(
        best_candidate(group, scores, surfaces) == group.gold for group in selected
    )
    return correct / len(selected), len(selected)


def pairwise_loss(groups: list[Group], split: str, scores: np.ndarray) -> float:
    gold, negative = hardest_pairs(groups, split, scores)
    margin = 0.05 + scores[gold] - scores[negative]
    return float(np.logaddexp(0.0, margin).mean()) if margin.size else 0.0


def update_adam(
    parameter: np.ndarray,
    gradient: np.ndarray,
    first_moment: np.ndarray,
    second_moment: np.ndarray,
    step: int,
    learning_rate: float,
) -> None:
    beta1 = 0.9
    beta2 = 0.999
    first_moment *= beta1
    first_moment += (1.0 - beta1) * gradient
    second_moment *= beta2
    second_moment += (1.0 - beta2) * gradient * gradient
    corrected_first = first_moment / (1.0 - beta1**step)
    corrected_second = second_moment / (1.0 - beta2**step)
    parameter -= learning_rate * corrected_first / (np.sqrt(corrected_second) + 1e-8)


def train(
    inputs: np.ndarray,
    base_scores: np.ndarray,
    groups: list[Group],
    surfaces: list[str],
    args: argparse.Namespace,
    initial_model: Model | None = None,
) -> tuple[Model, int, list[dict]]:
    random = np.random.default_rng(args.seed)
    if initial_model is None:
        model = Model(
            random.normal(0.0, 0.04, (inputs.shape[1], args.hidden_size)).astype(np.float32),
            np.zeros(args.hidden_size, dtype=np.float32),
            np.zeros(args.hidden_size, dtype=np.float32),
        )
    else:
        model = Model(
            initial_model.first_weight.copy(),
            initial_model.first_bias.copy(),
            initial_model.output_weight.copy(),
        )
    moments = {
        "w1": [np.zeros_like(model.first_weight), np.zeros_like(model.first_weight)],
        "b1": [np.zeros_like(model.first_bias), np.zeros_like(model.first_bias)],
        "w2": [np.zeros_like(model.output_weight), np.zeros_like(model.output_weight)],
    }
    initial_scores = model_scores(model, inputs, base_scores)
    best_accuracy = accuracy(groups, "development", initial_scores, surfaces)
    contrastive_readings = contextual_contrastive_readings(groups, surfaces)
    best_contrastive_accuracy, _contrastive_examples = subset_accuracy(
        groups, "development", initial_scores, surfaces, contrastive_readings
    )
    best_loss = pairwise_loss(groups, "development", initial_scores)
    best_model = Model(
        model.first_weight.copy(), model.first_bias.copy(), model.output_weight.copy()
    )
    best_epoch = 0
    history = []
    step = 0
    stale_epochs = 0
    contrast_weight = max(0, int(getattr(args, "context_contrast_weight", 0)))
    for epoch in range(1, args.epochs + 1):
        current_scores = model_scores(model, inputs, base_scores)
        gold_rows, negative_rows = hardest_pairs(groups, "training", current_scores)
        if contrast_weight:
            contrast_gold, contrast_negative, _reading_count = contextual_contrastive_pairs(
                groups, surfaces, current_scores
            )
            if contrast_gold.size:
                gold_rows = np.concatenate(
                    (gold_rows, np.tile(contrast_gold, contrast_weight))
                )
                negative_rows = np.concatenate(
                    (negative_rows, np.tile(contrast_negative, contrast_weight))
                )
        order = random.permutation(gold_rows.size)
        for batch_start in range(0, order.size, args.batch_size):
            batch = order[batch_start : batch_start + args.batch_size]
            gold = gold_rows[batch]
            negative = negative_rows[batch]
            gold_input = inputs[gold]
            negative_input = inputs[negative]
            gold_hidden = np.tanh(gold_input @ model.first_weight + model.first_bias)
            negative_hidden = np.tanh(
                negative_input @ model.first_weight + model.first_bias
            )
            gold_score = base_scores[gold] + gold_hidden @ model.output_weight
            negative_score = base_scores[negative] + negative_hidden @ model.output_weight
            margin = np.clip(0.05 + gold_score - negative_score, -30.0, 30.0)
            derivative = 1.0 / (1.0 + np.exp(-margin)) / max(1, batch.size)
            gold_derivative = derivative
            negative_derivative = -derivative
            output_gradient = (
                gold_hidden.T @ gold_derivative
                + negative_hidden.T @ negative_derivative
                + 1e-5 * model.output_weight
            )
            gold_hidden_gradient = gold_derivative[:, None] * model.output_weight
            negative_hidden_gradient = negative_derivative[:, None] * model.output_weight
            gold_activation_gradient = gold_hidden_gradient * (1.0 - gold_hidden**2)
            negative_activation_gradient = negative_hidden_gradient * (
                1.0 - negative_hidden**2
            )
            first_gradient = (
                gold_input.T @ gold_activation_gradient
                + negative_input.T @ negative_activation_gradient
                + 1e-5 * model.first_weight
            )
            bias_gradient = gold_activation_gradient.sum(axis=0) + negative_activation_gradient.sum(axis=0)
            step += 1
            update_adam(
                model.first_weight,
                first_gradient,
                moments["w1"][0],
                moments["w1"][1],
                step,
                args.learning_rate,
            )
            update_adam(
                model.first_bias,
                bias_gradient,
                moments["b1"][0],
                moments["b1"][1],
                step,
                args.learning_rate,
            )
            update_adam(
                model.output_weight,
                output_gradient,
                moments["w2"][0],
                moments["w2"][1],
                step,
                args.learning_rate,
            )

        scores = model_scores(model, inputs, base_scores)
        development_accuracy = accuracy(groups, "development", scores, surfaces)
        development_loss = pairwise_loss(groups, "development", scores)
        contrastive_development_accuracy, _contrastive_examples = subset_accuracy(
            groups, "development", scores, surfaces, contrastive_readings
        )
        training_accuracy = accuracy(groups, "training", scores, surfaces)
        history.append(
            {
                "epoch": epoch,
                "training_accuracy": training_accuracy,
                "development_accuracy": development_accuracy,
                "development_pairwise_loss": development_loss,
                "context_contrast_development_accuracy": contrastive_development_accuracy,
            }
        )
        print(
            f"epoch {epoch:02d}: train={training_accuracy:.4f} "
            f"dev={development_accuracy:.4f} loss={development_loss:.4f}",
            file=sys.stderr,
        )
        tied_overall = abs(development_accuracy - best_accuracy) <= 1e-12
        improved = development_accuracy > best_accuracy + 1e-12
        if tied_overall and contrast_weight:
            improved = (
                contrastive_development_accuracy > best_contrastive_accuracy + 1e-12
                or (
                    abs(
                        contrastive_development_accuracy - best_contrastive_accuracy
                    )
                    <= 1e-12
                    and development_loss < best_loss - 1e-6
                )
            )
        elif tied_overall:
            improved = development_loss < best_loss - 1e-6
        if improved:
            best_accuracy = development_accuracy
            best_contrastive_accuracy = contrastive_development_accuracy
            best_loss = development_loss
            best_epoch = epoch
            best_model = Model(
                model.first_weight.copy(),
                model.first_bias.copy(),
                model.output_weight.copy(),
            )
            stale_epochs = 0
        else:
            stale_epochs += 1
            if stale_epochs >= args.patience:
                break
    return best_model, best_epoch, history


def inference_latency(
    model: Model,
    inputs: np.ndarray,
    base_scores: np.ndarray,
    groups: list[Group],
) -> tuple[float, float]:
    selected = [group for group in groups if group.split == "test"]
    if not selected:
        return 0.0, 0.0
    durations = []
    for iteration in range(max(1000, len(selected) * 4)):
        group = selected[iteration % len(selected)]
        start_time = time.perf_counter_ns()
        hidden = np.tanh(
            inputs[group.start : group.end] @ model.first_weight + model.first_bias
        )
        _scores = base_scores[group.start : group.end] + hidden @ model.output_weight
        durations.append((time.perf_counter_ns() - start_time) / 1_000_000.0)
    measured = np.asarray(durations[100:], dtype=np.float64)
    return float(np.median(measured)), float(np.percentile(measured, 95))


def main() -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = parse_args()
    if (
        args.hidden_size <= 0
        or args.hash_dim <= 0
        or args.epochs <= 0
        or args.context_contrast_weight < 0
    ):
        raise SystemExit("model dimensions and epochs must be positive")
    linear_weights = load_linear_weights(args.linear_model)
    numerical, hashed, cost_features, surfaces, groups = load_data(
        args.data, args.hash_dim
    )
    training_rows = group_rows(groups, "training")
    if training_rows.size == 0 or not any(group.split == "development" for group in groups) or not any(
        group.split == "test" for group in groups
    ):
        raise SystemExit("training, development, and test examples are required")
    numerical_mean = numerical[training_rows].mean(axis=0)
    numerical_std = numerical[training_rows].std(axis=0)
    numerical_std[numerical_std < 1e-5] = 1.0
    normalized = np.clip((numerical - numerical_mean) / numerical_std, -8.0, 8.0)
    inputs = np.concatenate((normalized.astype(np.float32), hashed), axis=1)

    installed_raw = cost_features @ linear_weights
    neutral_raw = cost_features.sum(axis=1)
    base_scale = float(installed_raw[training_rows].std())
    if base_scale < 1e-5:
        base_scale = 1.0
    installed_scores = installed_raw / base_scale
    neutral_scores = neutral_raw / max(float(neutral_raw[training_rows].std()), 1.0)

    initial_model = None
    initial_prototype_sha256 = None
    if args.initial_prototype:
        with np.load(args.initial_prototype) as initial:
            required = {
                "first_weight",
                "first_bias",
                "output_weight",
                "numerical_mean",
                "numerical_std",
                "linear_weights",
                "base_scale",
                "hash_dim",
            }
            if not required.issubset(initial.files):
                raise SystemExit("initial prototype is missing required arrays")
            initial_model = Model(
                initial["first_weight"].astype(np.float32),
                initial["first_bias"].astype(np.float32),
                initial["output_weight"].astype(np.float32),
            )
            compatible = (
                initial_model.first_weight.shape == (inputs.shape[1], args.hidden_size)
                and initial_model.first_bias.shape == (args.hidden_size,)
                and initial_model.output_weight.shape == (args.hidden_size,)
                and int(initial["hash_dim"][0]) == args.hash_dim
                and np.allclose(initial["numerical_mean"], numerical_mean)
                and np.allclose(initial["numerical_std"], numerical_std)
                and np.allclose(initial["linear_weights"], linear_weights)
                and abs(float(initial["base_scale"][0]) - base_scale) < 1e-6
            )
            if not compatible:
                raise SystemExit("initial prototype is incompatible with current training data")
        initial_prototype_sha256 = hashlib.sha256(
            args.initial_prototype.read_bytes()
        ).hexdigest().upper()

    model, best_epoch, history = train(
        inputs, installed_scores, groups, surfaces, args, initial_model
    )
    neural_scores = model_scores(model, inputs, installed_scores)
    _contrast_gold, _contrast_negative, contrastive_reading_count = (
        contextual_contrastive_pairs(groups, surfaces, neural_scores)
    )
    contrastive_readings = contextual_contrastive_readings(groups, surfaces)
    contrastive_development_accuracy, contrastive_development_examples = subset_accuracy(
        groups, "development", neural_scores, surfaces, contrastive_readings
    )
    contrastive_test_accuracy, contrastive_test_examples = subset_accuracy(
        groups, "test", neural_scores, surfaces, contrastive_readings
    )
    neutral_dev = accuracy(groups, "development", neutral_scores, surfaces)
    neutral_test = accuracy(groups, "test", neutral_scores, surfaces)
    installed_dev = accuracy(groups, "development", installed_scores, surfaces)
    installed_test = accuracy(groups, "test", installed_scores, surfaces)
    neural_dev = accuracy(groups, "development", neural_scores, surfaces)
    neural_test = accuracy(groups, "test", neural_scores, surfaces)
    median_latency, p95_latency = inference_latency(
        model, inputs, installed_scores, groups
    )

    args.output.parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(
        args.output,
        first_weight=model.first_weight.astype(np.float32),
        first_bias=model.first_bias.astype(np.float32),
        output_weight=model.output_weight.astype(np.float32),
        numerical_mean=numerical_mean.astype(np.float32),
        numerical_std=numerical_std.astype(np.float32),
        linear_weights=linear_weights.astype(np.float32),
        base_scale=np.asarray([base_scale], dtype=np.float32),
        hash_dim=np.asarray([args.hash_dim], dtype=np.int32),
        structure_features=np.asarray([1], dtype=np.int32),
    )
    model_data = args.output.read_bytes()
    data_metadata = None
    if args.data_metadata:
        data_metadata = json.loads(args.data_metadata.read_text(encoding="utf-8"))
    split_counts = {
        split: sum(group.split == split for group in groups)
        for split in ("training", "development", "test")
    }
    metadata = {
        "format": 1,
        "prototype": True,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "architecture": "installed-linear-score plus one-hidden-layer tanh MLP residual",
        "numeric_features": NUMERIC_NAMES,
        "text_features": (
            "signed hashed reading/candidate/preceding-context/morphology character 1-3-grams"
        ),
        "hash_dimension": args.hash_dim,
        "hidden_size": args.hidden_size,
        "parameters": int(model.first_weight.size + model.first_bias.size + model.output_weight.size),
        "best_epoch": best_epoch,
        "maximum_epochs": args.epochs,
        "split_counts": split_counts,
        "candidate_rows": len(surfaces),
        "neutral_development_accuracy": neutral_dev,
        "neutral_test_accuracy": neutral_test,
        "installed_linear_development_accuracy": installed_dev,
        "installed_linear_test_accuracy": installed_test,
        "neural_development_accuracy": neural_dev,
        "neural_test_accuracy": neural_test,
        "installed_linear_test_mrr": reciprocal_rank(
            groups, "test", installed_scores, surfaces
        ),
        "neural_test_mrr": reciprocal_rank(groups, "test", neural_scores, surfaces),
        "python_numpy_median_inference_ms": median_latency,
        "python_numpy_p95_inference_ms": p95_latency,
        "model_bytes": len(model_data),
        "model_sha256": hashlib.sha256(model_data).hexdigest().upper(),
        "data_sha256": hashlib.sha256(args.data.read_bytes()).hexdigest().upper(),
        "linear_model_sha256": hashlib.sha256(
            args.linear_model.read_bytes()
        ).hexdigest().upper(),
        "training_data": data_metadata,
        "history": history,
        "initial_prototype_sha256": initial_prototype_sha256,
        "context_contrast_weight": args.context_contrast_weight,
        "context_contrast_training_readings": contrastive_reading_count,
        "context_contrast_training_pairs": int(_contrast_gold.size),
        "context_contrast_development_examples": contrastive_development_examples,
        "context_contrast_development_accuracy": contrastive_development_accuracy,
        "context_contrast_test_examples": contrastive_test_examples,
        "context_contrast_test_accuracy": contrastive_test_accuracy,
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
