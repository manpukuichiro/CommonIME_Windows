"""Bounded longer-context associations anchored by attested noun compounds.

This is a first phrase-context extension, not a full phrase-class language model.
It replaces the terminal token's short-context association at runtime; it does
not add a second reward for the same terminal transition.
"""

from collections import Counter
import math
import unicodedata

SEPARATOR = "\x1f"
MAXIMUM_PHRASES = 16_384


def compound_member(node, first=False):
    feature = node.feature
    pos = getattr(feature, "pos1", "")
    detail = getattr(feature, "pos2", "")
    return ((pos == "名詞" and detail == "普通名詞") or
            (not first and pos == "接尾辞" and detail == "名詞的"))


def phrase_observations(nodes):
    """Return occurrence counts, including sentence-final history denominators.

    The caller provides punctuation-free chunks of valid, bounded tokens.
    A compound must already be in the history, not invented by skipping words.
    """
    surfaces = [unicodedata.normalize("NFKC", node.surface) for node in nodes]
    pairs = [compound_member(nodes[i], True) and compound_member(nodes[i + 1])
             for i in range(len(nodes) - 1)]
    histories = Counter()
    phrases = Counter()
    for start in range(len(nodes)):
        for width in (3, 4):
            end = start + width
            if end > len(nodes) or not any(pairs[start:end - 1]):
                continue
            history = SEPARATOR.join(surfaces[start:end])
            histories[history] += 1
            if end < len(nodes):
                phrases[history + SEPARATOR + surfaces[end]] += 1
    return phrases, histories


def select_phrases(occurrences, histories, distinct_sentences, unigrams,
                   bigrams, trigrams, total_tokens, limit, minimum):
    # Imported lazily so the helpers can also be imported by the generator.
    from generate_language_model import (bigram_probability, clamp,
                                        unigram_probability)
    if not 0 <= limit <= MAXIMUM_PHRASES:
        raise ValueError(f"phrase limit must be between 0 and {MAXIMUM_PHRASES}")
    records = []
    for key, count in occurrences.items():
        if count < minimum or distinct_sentences[key] < 2:
            continue
        tokens = key.split(SEPARATOR)
        encoded = key.encode("utf-8")
        if len(tokens) not in (4, 5) or len(encoded) > 512:
            continue
        base = unigram_probability(tokens[-1], unigrams, total_tokens)
        lower_pair = SEPARATOR.join(tokens[-2:])
        lower = bigram_probability(tokens[-2], tokens[-1], bigrams[lower_pair],
                                   unigrams, total_tokens)
        lower_context = SEPARATOR.join(tokens[-3:-1])
        lower = (trigrams[SEPARATOR.join(tokens[-3:])] + 10.0 * lower) / (
            bigrams[lower_context] + 10.0)
        conditional = (count + 10.0 * lower) / (
            histories[SEPARATOR.join(tokens[:-1])] + 10.0)
        adjustment = clamp(round(-700 * math.log(max(conditional, 1e-12) /
                                                max(base, 1e-12)) *
                                 count / (count + 3.0)), -4500, 2000)
        if adjustment < 0:
            records.append((encoded, adjustment, count))
    # Prefer repeatedly supported relations; UTF-8 tie breaking is reproducible.
    records.sort(key=lambda row: (
        row[1] * min(distinct_sentences[row[0].decode("utf-8")], 10), row[0]))
    chosen = records[:limit]
    report = [{"tokens": key.decode("utf-8").split(SEPARATOR),
               "adjustment": score, "occurrences": count,
               "distinct_sentences": distinct_sentences[key.decode("utf-8")]}
              for key, score, count in chosen]
    return sorted(chosen), report
