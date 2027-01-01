#!/usr/bin/env python3
"""Generate CommonIME's compact reading-to-surface dictionary from UniDic lex.csv."""

from __future__ import annotations

import argparse
import csv
import gzip
import hashlib
import json
import math
import mmap
import struct
import sys
import unicodedata
from collections import Counter, defaultdict
from pathlib import Path


MAGIC = b"CIDIC001"
FORMAT_VERSION = 6
MAX_CANDIDATES_PER_READING = 16
MAX_OVERFLOW_CANDIDATES_PER_READING = 8
MAX_SINGLE_KANJI_CANDIDATES_PER_READING = 128
MAX_READING_LENGTH = 24
MAX_SURFACE_LENGTH = 24
INFLECTING_CANDIDATES_PER_READING = 8
SUFFIX_CANDIDATES_PER_READING = 4
CORPUS_FREQUENCY_BONUS_SCALE = 900.0
FLAG_PREFIX = 0x01
FLAG_SUFFIX = 0x02
FLAG_GRAMMATICAL_KANA = 0x04
FLAG_NDLSH = 0x08
FLAG_WIKIDATA = 0x10
POS_OTHER = 0
POS_NOUN = 1
POS_PROPER_NOUN = 2
POS_VERB = 3
POS_ADJECTIVE = 4
POS_ADVERB = 5
POS_PARTICLE = 6
POS_AUXILIARY = 7
POS_PREFIX = 8
POS_SUFFIX = 9
POS_INTERJECTION = 10
POS_SYMBOL = 11
DETAIL_NONE = 0
DETAIL_NOUN_GENERAL = 1
DETAIL_NOUN_VERBAL = 2
DETAIL_NOUN_ADJECTIVAL = 3
DETAIL_NOUN_PROPER = 4
DETAIL_PRONOUN = 5
DETAIL_NUMERAL = 6
DETAIL_VERB_GENERAL = 7
DETAIL_VERB_DEPENDENT = 8
DETAIL_ADJECTIVE_GENERAL = 9
DETAIL_ADJECTIVE_DEPENDENT = 10
DETAIL_ADJECTIVAL_NOUN = 11
DETAIL_ADVERB = 12
DETAIL_ADNOMINAL = 13
DETAIL_CONJUNCTION = 14
DETAIL_PARTICLE_CASE = 15
DETAIL_PARTICLE_BINDING = 16
DETAIL_PARTICLE_CONJUNCTIVE = 17
DETAIL_PARTICLE_ADVERBIAL = 18
DETAIL_PARTICLE_FINAL = 19
DETAIL_PARTICLE_OTHER = 20
DETAIL_AUXILIARY = 21
DETAIL_PREFIX = 22
DETAIL_SUFFIX_NOUN = 23
DETAIL_SUFFIX_VERB = 24
DETAIL_SUFFIX_ADJECTIVE = 25
DETAIL_SUFFIX_OTHER = 26
DETAIL_INTERJECTION = 27
DETAIL_SYMBOL = 28
CONJ_NONE = 0
CONJ_GODAN = 1
CONJ_ICHIDAN = 2
CONJ_SAHEN = 3
CONJ_KAHEN = 4
CONJ_ADJECTIVE = 5
CONJ_OTHER_MODERN = 6
CONJ_CLASSICAL = 7
FORM_IRREALIS = 0x01
FORM_CONTINUATIVE = 0x02
FORM_TERMINAL = 0x04
FORM_ATTRIBUTIVE = 0x08
FORM_CONDITIONAL = 0x10
FORM_IMPERATIVE = 0x20
FORM_VOLITIONAL = 0x40
FORM_CONNECTIVE_TE = 0x80
CONTEXT_REPRESENTATIVES = 3
MAX_NDLSH_CANDIDATES_PER_READING = 2
NDLSH_PREFERRED_COST = 13000
NDLSH_SYNONYM_COST = 15000
MAX_WIKIDATA_CANDIDATES_PER_READING = 2
WIKIDATA_PROPER_NOUN_COST = 14000
PROPER_NOUN_CONTEXT_SIGNATURE = ("名詞", "固有名詞", "一般", "none", "none")
ALLOWED_PROPER_NAME_MARKS = frozenset("々〆ヵヶー・")
NUMERIC_KANJI = frozenset("〇零一二三四五六七八九十百千万億兆壱弐参肆伍陸漆柒捌玖拾佰仟萬廿卅卌")
STRONG_NUMERIC_UNIT_CHARACTERS = frozenset("年月日時分秒週人歳才円銭両")
NUMERIC_COUNTER_CHARACTERS = frozenset(
    "年月日時分秒週人名個本枚冊台回度歳才円銭厘割丈尺寸間町里坪合升斗石貫匁斤両文匹頭羽杯軒戸棟室階段級等番号着足脚双対組通件社校館店局機基隻艘輪部葉束把振挺丁張門面曲首篇編章行列泊夜朝昼晩つ"
)
NUMERIC_READING_PREFIXES = {
    "〇": ("れい", "ぜろ", "まる"), "零": ("れい", "ぜろ"),
    "一": ("いち", "いっ", "ひと", "ひ"), "二": ("に", "ふた", "ふつ"),
    "三": ("さん", "み", "みっ"), "四": ("し", "よ", "よん", "よっ"),
    "五": ("ご", "いつ"), "六": ("ろく", "ろっ", "む", "むっ"),
    "七": ("しち", "なな"), "八": ("はち", "はっ", "や", "やっ"),
    "九": ("きゅう", "く", "ここの"), "十": ("じゅう", "じゅっ", "じっ", "とお"),
    "百": ("ひゃく", "びゃく", "ぴゃく", "もも"), "千": ("せん", "ぜん", "ち"),
    "万": ("まん", "ばん", "よろず"), "萬": ("まん", "ばん", "よろず"),
    "億": ("おく",), "兆": ("ちょう",),
}


def katakana_to_hiragana(text: str) -> str:
    converted: list[str] = []
    for character in text:
        codepoint = ord(character)
        if 0x30A1 <= codepoint <= 0x30F6:
            converted.append(chr(codepoint - 0x60))
        else:
            converted.append(character)
    return "".join(converted)


def is_supported_reading(reading: str) -> bool:
    if not reading or len(reading) > MAX_READING_LENGTH:
        return False
    return all("ぁ" <= character <= "ゖ" or character == "ー" for character in reading)


# Ligature kana (ゟ より, ヿ こと) are archaic and outranked ordinary text.
ARCHAIC_KANA = frozenset("ゟヿ")


def is_supported_surface(surface: str) -> bool:
    return (
        bool(surface)
        and len(surface) <= MAX_SURFACE_LENGTH
        and not any(character.isspace() or ord(character) < 0x20 or character in ARCHAIC_KANA
                    for character in surface)
    )


def utf16_length(value: str) -> int:
    return len(value.encode("utf-16-le")) // 2


def is_kanji(character: str) -> bool:
    codepoint = ord(character)
    return (
        0x3400 <= codepoint <= 0x9FFF
        or 0xF900 <= codepoint <= 0xFAFF
        or 0x20000 <= codepoint <= 0x2FA1F
        or character in "々〆ヵヶ"
    )


def normalize_external_surface(value: str) -> str:
    normalized = unicodedata.normalize("NFKC", value).strip()
    return "".join(character for character in normalized if not character.isspace())


def normalize_external_reading(value: str) -> str:
    normalized = unicodedata.normalize("NFKC", value)
    output: list[str] = []
    for character in normalized:
        if character.isspace():
            continue
        codepoint = ord(character)
        if 0x30A1 <= codepoint <= 0x30F6:
            output.append(chr(codepoint - 0x60))
        elif character == "ヽ":
            output.append("ゝ")
        elif character == "ヾ":
            output.append("ゞ")
        else:
            output.append(character)
    return "".join(output)


def is_precision_proper_name_surface(value: str) -> bool:
    starts_at_lookup_boundary = bool(value) and (
        is_kanji(value[0])
        or (len(value) >= 2 and value[0] in "おご" and is_kanji(value[1]))
    )
    return (
        starts_at_lookup_boundary
        and 0 < utf16_length(value) <= MAX_SURFACE_LENGTH
        and sum(is_kanji(character) for character in value) >= 2
        and not any(character.isdigit() for character in value)
        and all(character.isalnum() or character in ALLOWED_PROPER_NAME_MARKS for character in value)
    )


SMALL_KANA = frozenset("ぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶー")


def is_reading_too_short(surface: str, reading: str) -> bool:
    """A reading that cannot spell the surface (鹿児島市立吉野小学校 read よしの).

    Every kanji and full-size kana needs at least one kana of reading. External
    proper names get no slack; KanaKanjiConverter applies the same rule at load
    time, with slack for all-kanji common nouns.
    """
    spelled = sum(
        is_kanji(character)
        or (("ぁ" <= character <= "ゖ" or "ァ" <= character <= "ヺ") and character not in SMALL_KANA)
        for character in surface
    )
    return spelled >= 4 and spelled > len(reading)


def is_uncertain_numeric_surface(surface: str, reading: str) -> bool:
    characters = list(surface)
    first_numeric_index = next(
        (index for index, character in enumerate(characters) if character in NUMERIC_KANJI),
        -1,
    )
    if first_numeric_index < 0:
        return False
    if surface.startswith("第") or surface.startswith("数"):
        return True
    if all(character in NUMERIC_KANJI for character in characters):
        return True
    suffix = characters[first_numeric_index + 1:]
    if any(character in STRONG_NUMERIC_UNIT_CHARACTERS for character in suffix):
        return True
    if first_numeric_index != 0 or not any(
        character in NUMERIC_COUNTER_CHARACTERS for character in suffix
    ):
        return False
    return any(
        reading.startswith(prefix)
        for prefix in NUMERIC_READING_PREFIXES.get(characters[0], ())
    )


def contains_japanese_letter(text: str) -> bool:
    return any(
        "ぁ" <= character <= "ゖ"
        or "ァ" <= character <= "ヺ"
        or 0x3400 <= ord(character) <= 0x9FFF
        or 0x20000 <= ord(character) <= 0x2FA1F
        for character in text
    )


def is_single_kanji(text: str) -> bool:
    if len(text) != 1:
        return False
    codepoint = ord(text)
    return (
        0x3400 <= codepoint <= 0x4DBF
        or 0x4E00 <= codepoint <= 0x9FFF
        or 0xF900 <= codepoint <= 0xFAFF
    )


def canonical_lemma(lemma: str) -> str:
    """Remove UniDic's Japanese semantic qualifier from a lemma.

    Entries such as 引く-他動詞 use the suffix to distinguish lexemes.  The
    suffix is useful to analyzers, but it must not stop the ordinary surface
    spelling from receiving the canonical-form ranking bonus.  Latin loanword
    spellings containing a hyphen are deliberately left untouched.
    """
    base, separator, qualifier = lemma.partition("-")
    if separator and contains_japanese_letter(base) and contains_japanese_letter(qualifier):
        return base
    return lemma


def ranking_cost(row: list[str], surface: str, source_cost: int) -> int:
    """Apply small IME-oriented penalties to UniDic's analysis cost.

    UniDic's word cost is designed for morphological analysis.  Without its
    connection matrix, symbols and phonetic katakana can otherwise outrank the
    ordinary kanji spelling for the same reading.
    """
    cost = source_cost
    pos1 = row[4]
    pos2 = row[5]
    word_origin = row[16]
    has_hiragana = any("ぁ" <= character <= "ゖ" for character in surface)
    has_katakana = any(
        "ァ" <= character <= "ヺ" or "ㇰ" <= character <= "ㇿ"
        for character in surface
    )
    all_katakana = bool(surface) and all(
        "ァ" <= character <= "ヺ" or "ㇰ" <= character <= "ㇿ" or character == "ー"
        for character in surface
    )

    if row[4] in {"補助記号", "記号"}:
        cost += 30000
    if any(unicodedata.category(character)[0] in {"P", "S"} for character in surface):
        cost += 10000
    if not any(unicodedata.category(character).startswith("L") for character in surface):
        cost += 12000
    if any("LATIN" in unicodedata.name(character, "") for character in surface):
        cost += 30000
    if all_katakana:
        cost += 7000
        if word_origin != "外":
            cost += 3000
    if has_hiragana and has_katakana:
        cost += 12000
    if pos1 == "名詞" and pos2 == "固有名詞":
        cost += 9000
    # UniDic's analysis cost can place rare verbal nouns such as 自書/自署
    # above an ordinary concrete noun such as 辞書.  Keep them available, but
    # slightly lower their neutral IME ranking; grammar/context can still
    # promote them when appropriate.
    if pos1 == "名詞" and pos2 == "普通名詞" and row[6] == "サ変可能":
        cost += 600
    if any(0xF900 <= ord(character) <= 0xFAFF for character in surface):
        cost += 15000
    if any(marker in row[8] or marker in row[9] for marker in {"文語", "古典"}):
        cost += 10000
    if any(part in {"数詞", "数量"} for part in row[5:8]):
        cost += 1500
    if surface == katakana_to_hiragana(row[24]):
        if pos1 == "名詞":
            cost += 3000
        elif pos1 in {"副詞", "接続詞", "感動詞"} and len(surface) >= 3:
            cost -= 3000
        elif pos1 == "動詞" and pos2 == "非自立可能" and len(surface) <= 2:
            cost -= 3000
        elif pos1 in {"動詞", "形容詞", "形状詞"}:
            cost += 1000
    has_cjk_ideograph = any(
        0x3400 <= ord(character) <= 0x9FFF or 0x20000 <= ord(character) <= 0x2FA1F
        for character in surface
    )
    lemma = canonical_lemma(row[11])
    if has_cjk_ideograph:
        if (
            (pos1 == "動詞" or pos1 in {"形容詞", "形状詞"} and pos2 != "非自立可能")
            and (
                surface == lemma
                or (contains_japanese_letter(lemma) and surface[0] == lemma[0])
            )
        ):
            cost -= 2500
        elif pos1 == "名詞" and surface == lemma:
            # Prefer UniDic's representative spelling over historical or
            # uncommon variants that happen to have a lower analysis cost.
            cost -= 1000
    return cost


def connection_flags(row: list[str], surface: str, reading: str) -> int:
    flags = 0
    if row[4] == "接頭辞":
        flags |= FLAG_PREFIX
    if row[4] == "接尾辞":
        flags |= FLAG_SUFFIX
    # A conjugated grammatical dictionary row can have an unrelated surface
    # for the same reading.  Only the canonical kana spelling is safe to use
    # as a particle/auxiliary connection in the matrix-free runtime.
    if row[4] in {"助詞", "助動詞"} and surface == reading:
        flags |= FLAG_GRAMMATICAL_KANA
    return flags


def pos_class(row: list[str], surface: str, reading: str) -> int:
    pos1 = row[4]
    if pos1 in {"助詞", "助動詞"} and surface != reading:
        return POS_OTHER
    if pos1 in {"名詞", "代名詞"}:
        return POS_PROPER_NOUN if row[5] == "固有名詞" else POS_NOUN
    if pos1 == "動詞":
        return POS_VERB
    if pos1 in {"形容詞", "形状詞"}:
        return POS_ADJECTIVE
    if pos1 in {"副詞", "連体詞", "接続詞"}:
        return POS_ADVERB
    if pos1 == "助詞":
        return POS_PARTICLE
    if pos1 == "助動詞":
        return POS_AUXILIARY
    if pos1 == "接頭辞":
        return POS_PREFIX
    if pos1 == "接尾辞":
        return POS_SUFFIX
    if pos1 == "感動詞":
        return POS_INTERJECTION
    if pos1 in {"補助記号", "記号"}:
        return POS_SYMBOL
    return POS_OTHER


def detail_class(row: list[str], surface: str, reading: str) -> int:
    pos1, pos2, pos3 = row[4:7]
    if pos1 in {"助詞", "助動詞"} and surface != reading:
        return DETAIL_NONE
    if pos1 == "代名詞":
        return DETAIL_PRONOUN
    if pos1 == "名詞":
        if pos2 == "固有名詞":
            return DETAIL_NOUN_PROPER
        if pos2 == "数詞":
            return DETAIL_NUMERAL
        if "サ変" in pos3:
            return DETAIL_NOUN_VERBAL
        if "形状詞" in pos3:
            return DETAIL_NOUN_ADJECTIVAL
        return DETAIL_NOUN_GENERAL
    if pos1 == "動詞":
        return DETAIL_VERB_DEPENDENT if pos2 == "非自立可能" else DETAIL_VERB_GENERAL
    if pos1 == "形容詞":
        return DETAIL_ADJECTIVE_DEPENDENT if pos2 == "非自立可能" else DETAIL_ADJECTIVE_GENERAL
    if pos1 == "形状詞":
        return DETAIL_ADJECTIVAL_NOUN
    if pos1 == "副詞":
        return DETAIL_ADVERB
    if pos1 == "連体詞":
        return DETAIL_ADNOMINAL
    if pos1 == "接続詞":
        return DETAIL_CONJUNCTION
    if pos1 == "助詞":
        return {
            "格助詞": DETAIL_PARTICLE_CASE,
            "係助詞": DETAIL_PARTICLE_BINDING,
            "接続助詞": DETAIL_PARTICLE_CONJUNCTIVE,
            "副助詞": DETAIL_PARTICLE_ADVERBIAL,
            "終助詞": DETAIL_PARTICLE_FINAL,
        }.get(pos2, DETAIL_PARTICLE_OTHER)
    if pos1 == "助動詞":
        return DETAIL_AUXILIARY
    if pos1 == "接頭辞":
        return DETAIL_PREFIX
    if pos1 == "接尾辞":
        return {
            "名詞的": DETAIL_SUFFIX_NOUN,
            "動詞的": DETAIL_SUFFIX_VERB,
            "形容詞的": DETAIL_SUFFIX_ADJECTIVE,
            "形状詞的": DETAIL_SUFFIX_ADJECTIVE,
        }.get(pos2, DETAIL_SUFFIX_OTHER)
    if pos1 == "感動詞":
        return DETAIL_INTERJECTION
    if pos1 in {"補助記号", "記号"}:
        return DETAIL_SYMBOL
    return DETAIL_NONE


def conjugation_class(row: list[str]) -> int:
    conjugation = row[8]
    if conjugation == "*":
        return CONJ_NONE
    if conjugation.startswith("五段"):
        return CONJ_GODAN
    if "一段" in conjugation:
        return CONJ_ICHIDAN
    if conjugation.startswith("サ行変格"):
        return CONJ_SAHEN
    if conjugation.startswith("カ行変格"):
        return CONJ_KAHEN
    if conjugation == "形容詞":
        return CONJ_ADJECTIVE
    if "文語" in conjugation:
        return CONJ_CLASSICAL
    return CONJ_OTHER_MODERN


def form_mask(row: list[str]) -> int:
    form = row[9]
    if form.startswith("未然形"):
        return FORM_IRREALIS
    if form.startswith("連用形"):
        conjugation = row[8]
        connective_te = (
            "音便" in form
            or conjugation.startswith("五段-サ行")
            or "一段" in conjugation
            or conjugation.startswith("サ行変格")
            or conjugation.startswith("カ行変格")
            or conjugation == "形容詞"
        )
        return FORM_CONTINUATIVE | (FORM_CONNECTIVE_TE if connective_te else 0)
    if form.startswith("終止形"):
        return FORM_TERMINAL
    if form.startswith("連体形"):
        return FORM_ATTRIBUTIVE
    if form.startswith("仮定形") or form.startswith("已然形"):
        return FORM_CONDITIONAL
    if form.startswith("命令形"):
        return FORM_IMPERATIVE
    if form.startswith("意志推量形"):
        return FORM_VOLITIONAL
    return 0


def context_signature(fields: list[str]) -> tuple[str, ...]:
    conjugation = fields[4]
    if conjugation == "*":
        conjugation_class = "none"
    elif conjugation.startswith("五段"):
        conjugation_class = "godan"
    elif "一段" in conjugation:
        conjugation_class = "ichidan"
    elif conjugation.startswith("サ行変格"):
        conjugation_class = "sahen"
    elif conjugation.startswith("カ行変格"):
        conjugation_class = "kahen"
    elif conjugation == "形容詞":
        conjugation_class = "adjective"
    elif "文語" in conjugation:
        conjugation_class = "classical"
    else:
        conjugation_class = "other"

    form = fields[5]
    form_class = "other"
    for prefix, value in (
        ("未然形", "irrealis"),
        ("連用形", "continuative"),
        ("終止形", "terminal"),
        ("連体形", "attributive"),
        ("仮定形", "conditional"),
        ("已然形", "conditional"),
        ("命令形", "imperative"),
        ("意志推量形", "volitional"),
    ):
        if form.startswith(prefix):
            form_class = value
            break
    if form == "*":
        form_class = "none"
    return fields[0], fields[1], fields[2], conjugation_class, form_class


def read_context_definitions(path: Path) -> list[tuple[str, ...]]:
    definitions: list[tuple[str, ...]] = []
    with path.open("r", encoding="utf-8") as input_file:
        for expected_id, line in enumerate(input_file):
            raw_id, raw_fields = line.rstrip("\n").split(" ", 1)
            if int(raw_id) != expected_id:
                raise ValueError(f"Non-contiguous context ID in {path}: {raw_id}")
            definitions.append(context_signature(next(csv.reader([raw_fields]))))
    return definitions


def load_corpus_frequency_bonuses(specs: list[str] | None) -> tuple[dict[str, int], list[dict[str, object]]]:
    """Load training-only unigram counts into cost-unit selection bonuses.

    Bonuses affect only which homophones survive per-reading limits and their
    ordering inside the group; stored dictionary costs remain pure UniDic costs.
    """
    if not specs:
        return {}, []
    weighted: dict[str, float] = defaultdict(float)
    sources_meta: list[dict[str, object]] = []
    for spec in specs:
        weight = 1.0
        path_text = spec
        # Parse trailing :weight without splitting Windows drive letters (e.g. C:\...)
        colon_idx = spec.rfind(":")
        if colon_idx > 1:
            candidate_weight = spec[colon_idx + 1 :]
            try:
                weight = float(candidate_weight)
                path_text = spec[:colon_idx]
            except ValueError:
                pass
        path = Path(path_text)
        opener = gzip.open if path.suffix.lower() == ".gz" else open
        rows = 0
        with opener(path, "rt", encoding="utf-8") as input_file:
            for line in input_file:
                parts = line.rstrip("\r\n").split("\t")
                if len(parts) < 2:
                    continue
                surface = parts[0]
                try:
                    count = int(parts[1])
                except ValueError:
                    continue
                if count > 0:
                    weighted[surface] += count * weight
                    rows += 1
        sources_meta.append({
            "path": str(path),
            "weight": weight,
            "rows": rows,
            "sha256": file_sha256(path),
        })
    bonuses = {
        surface: int(round(CORPUS_FREQUENCY_BONUS_SCALE * math.log1p(score)))
        for surface, score in weighted.items()
        if score > 0.0
    }
    return bonuses, sources_meta


def make_entry_rank_key(freq_bonuses: dict[str, int] | None):
    if not freq_bonuses:
        return lambda entry: entry
    return lambda entry: (entry[0] - freq_bonuses.get(entry[1], 0), entry)


def read_entries(
    source: Path,
    freq_bonuses: dict[str, int] | None = None,
) -> tuple[dict[str, list[tuple[int, str, int, int, int, int, int, int]]], int, int]:
    best_costs: dict[
        str, dict[tuple[str, int, int], tuple[int, int, int, int, int]]
    ] = defaultdict(dict)
    rows_read = 0
    rows_kept = 0

    with source.open("r", encoding="utf-8", newline="") as input_file:
        for row in csv.reader(input_file):
            rows_read += 1
            if len(row) <= 24:
                continue

            surface = row[0]
            reading = katakana_to_hiragana(row[24])
            if not is_supported_reading(reading) or not is_supported_surface(surface):
                continue
            flags = connection_flags(row, surface, reading)
            candidate_pos = pos_class(row, surface, reading)
            morphology = detail_class(row, surface, reading) | (conjugation_class(row) << 5)
            candidate_forms = form_mask(row)

            try:
                cost = ranking_cost(row, surface, int(row[3]))
                left_id = int(row[1])
                right_id = int(row[2])
            except ValueError:
                continue

            analysis_key = (surface, candidate_pos, morphology)
            old_entry = best_costs[reading].get(analysis_key)
            if old_entry is None:
                best_costs[reading][analysis_key] = (
                    cost, flags, candidate_forms, left_id, right_id)
                rows_kept += old_entry is None
            elif cost < old_entry[0]:
                best_costs[reading][analysis_key] = (
                    cost, flags, candidate_forms | old_entry[2], left_id, right_id)
            else:
                best_costs[reading][analysis_key] = (
                    old_entry[0], old_entry[1], old_entry[2] | candidate_forms,
                    old_entry[3], old_entry[4])

    rank_key = make_entry_rank_key(freq_bonuses)
    groups: dict[str, list[tuple[int, str, int, int, int, int, int, int]]] = {}
    for reading, analyses in best_costs.items():
        all_entries = sorted(
            (
                (cost, surface, flags, candidate_pos, morphology, candidate_forms,
                 left_id, right_id)
                for (surface, candidate_pos, morphology),
                    (cost, flags, candidate_forms, left_id, right_id) in analyses.items()
            ),
            key=rank_key,
        )
        # Preserve at least one analysis for each detailed POS.  This keeps a
        # conjugated verb or a conjunctive particle reachable even when many
        # cheaper noun homophones exist for the same reading.
        selected: dict[
            tuple[str, int, int], tuple[int, str, int, int, int, int, int, int]
        ] = {}
        seen_details: set[int] = set()
        for entry in all_entries:
            detail = entry[4] & 0x1F
            if detail not in seen_details:
                selected[(entry[1], entry[3], entry[4])] = entry
                seen_details.add(detail)
        # A short reading can have many cheap noun homophones. Keeping only
        # one entry per detailed POS then leaves just one conjugated verb, so
        # ordinary forms such as 書い+て can disappear before context scoring.
        # Preserve several low-cost inflecting analyses and let grammar and the
        # language model choose between them at runtime.
        inflecting_counts = {POS_VERB: 0, POS_ADJECTIVE: 0}
        for entry in all_entries:
            candidate_pos = entry[3]
            if (
                candidate_pos in inflecting_counts
                and inflecting_counts[candidate_pos] < INFLECTING_CANDIDATES_PER_READING
            ):
                selected[(entry[1], entry[3], entry[4])] = entry
                inflecting_counts[candidate_pos] += 1
        suffix_count = 0
        for entry in all_entries:
            if entry[2] & FLAG_SUFFIX and suffix_count < SUFFIX_CANDIDATES_PER_READING:
                selected[(entry[1], entry[3], entry[4])] = entry
                suffix_count += 1
        for entry in all_entries:
            if len(selected) >= MAX_CANDIDATES_PER_READING:
                break
            selected.setdefault((entry[1], entry[3], entry[4]), entry)
        # Reserve reachable slots for grammatical/prefix/suffix analyses even
        # when a short reading has many cheaper noun homophones.  Re-sort the
        # chosen entries by rank_key afterwards to preserve runtime ordering.
        structural_flags = FLAG_PREFIX | FLAG_SUFFIX | FLAG_GRAMMATICAL_KANA
        ranked = sorted(
            selected.values(),
            key=lambda entry: (0 if entry[2] & structural_flags else 1, rank_key(entry)),
        )[:MAX_CANDIDATES_PER_READING]
        ranked.sort(key=rank_key)
        selected_surfaces = {entry[1] for entry in ranked}
        overflow_entries = []
        if MAX_OVERFLOW_CANDIDATES_PER_READING > 0:
            for entry in all_entries:
                surface = entry[1]
                if surface in selected_surfaces or is_single_kanji(surface):
                    continue
                overflow_entries.append(entry)
                selected_surfaces.add(surface)
                if len(overflow_entries) >= MAX_OVERFLOW_CANDIDATES_PER_READING:
                    break
        ranked.extend(overflow_entries)
        single_kanji_entries = []
        for entry in all_entries:
            surface = entry[1]
            if not is_single_kanji(surface) or surface in selected_surfaces:
                continue
            single_kanji_entries.append(entry)
            selected_surfaces.add(surface)
            if len(single_kanji_entries) >= MAX_SINGLE_KANJI_CANDIDATES_PER_READING:
                break
        ranked.extend(single_kanji_entries)
        if ranked:
            groups[reading] = ranked
    return groups, rows_read, rows_kept


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as input_file:
        for chunk in iter(lambda: input_file.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def find_context_id(
    definitions: list[tuple[str, ...]], signature: tuple[str, ...]
) -> int:
    try:
        return definitions.index(signature)
    except ValueError as error:
        raise ValueError(
            f"UniDic context is missing for external proper-name entries: {signature}"
        ) from error


def merge_ndlsh_entries(
    groups: dict[str, list[tuple[int, str, int, int, int, int, int, int]]],
    source: Path,
    left_definitions: list[tuple[str, ...]],
    right_definitions: list[tuple[str, ...]],
    freq_bonuses: dict[str, int] | None = None,
) -> dict[str, int | str]:
    """Merge explicit NDLSH readings without changing UniDic connection statistics."""
    rank_key = make_entry_rank_key(freq_bonuses)
    left_id = find_context_id(left_definitions, PROPER_NOUN_CONTEXT_SIGNATURE)
    right_id = find_context_id(right_definitions, PROPER_NOUN_CONTEXT_SIGNATURE)
    external: dict[
        str, dict[str, tuple[int, str, int, int, int, int, int, int]]
    ] = defaultdict(dict)
    source_rows = 0
    accepted_rows = 0
    skipped_invalid = 0

    with gzip.open(source, "rt", encoding="utf-8-sig", newline="") as input_file:
        reader = csv.DictReader(input_file, delimiter="\t")
        required_fields = {"surface", "reading", "record_type"}
        if reader.fieldnames is None or not required_fields.issubset(reader.fieldnames):
            raise ValueError(f"Unexpected NDLSH TSV columns: {reader.fieldnames}")
        for row in reader:
            source_rows += 1
            surface = unicodedata.normalize("NFC", row["surface"].strip())
            reading = katakana_to_hiragana(
                unicodedata.normalize(
                    "NFC", row["reading"].replace(" ", "").replace("　", "")))
            record_type = row["record_type"].strip()
            if (
                record_type not in {"preferred", "synonym"}
                or not is_supported_reading(reading)
                or not is_supported_surface(surface)
                or surface == reading
            ):
                skipped_invalid += 1
                continue

            cost = NDLSH_PREFERRED_COST if record_type == "preferred" else NDLSH_SYNONYM_COST
            entry = (
                cost,
                surface,
                FLAG_NDLSH,
                POS_PROPER_NOUN,
                DETAIL_NOUN_PROPER,
                0,
                left_id,
                right_id,
            )
            old_entry = external[reading].get(surface)
            if old_entry is None or entry[0] < old_entry[0]:
                external[reading][surface] = entry
            accepted_rows += 1

    added_entries = 0
    new_reading_groups = 0
    duplicate_surfaces = 0
    reserved_existing_candidates = 0
    for reading, entries_by_surface in external.items():
        existing = groups.get(reading, [])
        existing_surfaces = {entry[1] for entry in existing}
        additions = sorted(
            entry for surface, entry in entries_by_surface.items()
            if surface not in existing_surfaces
        )
        duplicate_surfaces += len(entries_by_surface) - len(additions)
        if not additions:
            continue
        additions = additions[:MAX_NDLSH_CANDIDATES_PER_READING]
        added_entries += len(additions)
        if not existing:
            groups[reading] = additions
            new_reading_groups += 1
            continue

        # The runtime analyzes the first 16 candidates for each segment. Keep
        # explicit NDLSH terms reachable, while moving rather than deleting the
        # displaced low-ranked UniDic candidates.
        normal = existing[:MAX_CANDIDATES_PER_READING]
        tail = existing[MAX_CANDIDATES_PER_READING:]
        reserve = min(len(additions), MAX_NDLSH_CANDIDATES_PER_READING)
        cutoff = max(0, MAX_CANDIDATES_PER_READING - reserve)
        reachable = sorted(normal[:cutoff] + additions[:reserve], key=rank_key)
        groups[reading] = reachable + additions[reserve:] + normal[cutoff:] + tail
        reserved_existing_candidates += reserve

    return {
        "source_file": source.name,
        "source_size": source.stat().st_size,
        "source_sha256": file_sha256(source),
        "source_rows": source_rows,
        "accepted_rows": accepted_rows,
        "skipped_invalid_or_unsupported": skipped_invalid,
        "new_reading_groups": new_reading_groups,
        "added_entries": added_entries,
        "duplicates_already_in_unidic": duplicate_surfaces,
        "reserved_existing_candidate_slots": reserved_existing_candidates,
        "max_candidates_per_reading": MAX_NDLSH_CANDIDATES_PER_READING,
    }


def merge_wikidata_entries(
    groups: dict[str, list[tuple[int, str, int, int, int, int, int, int]]],
    source: Path,
    left_definitions: list[tuple[str, ...]],
    right_definitions: list[tuple[str, ...]],
    freq_bonuses: dict[str, int] | None = None,
) -> dict[str, object]:
    """Merge a precision-filtered offline P1814 snapshot after UniDic and NDLSH."""
    rank_key = make_entry_rank_key(freq_bonuses)
    left_id = find_context_id(left_definitions, PROPER_NOUN_CONTEXT_SIGNATURE)
    right_id = find_context_id(right_definitions, PROPER_NOUN_CONTEXT_SIGNATURE)
    source_readings: dict[str, set[str]] = defaultdict(set)
    source_rows = 0
    empty_rows = 0

    with gzip.open(source, "rt", encoding="utf-8-sig", newline="") as input_file:
        reader = csv.DictReader(input_file, delimiter="\t")
        required_fields = {"surface", "reading"}
        if reader.fieldnames is None or not required_fields.issubset(reader.fieldnames):
            raise ValueError(f"Unexpected Wikidata TSV columns: {reader.fieldnames}")
        for row in reader:
            source_rows += 1
            surface = normalize_external_surface(row["surface"])
            reading = normalize_external_reading(row["reading"])
            if not surface or not reading:
                empty_rows += 1
                continue
            source_readings[surface].add(reading)

    skipped = {
        "empty_surface_or_reading": empty_rows,
        "multiple_readings": 0,
        "unsupported_surface": 0,
        "invalid_or_unsupported_reading": 0,
        "uncertain_numeric": 0,
        "reading_shorter_than_surface": 0,
        "already_in_dictionary": 0,
        "conflicts_with_dictionary": 0,
        "candidate_limit": 0,
    }
    eligible: dict[str, str] = {}
    for surface, readings in source_readings.items():
        if len(readings) != 1:
            skipped["multiple_readings"] += 1
            continue
        reading = next(iter(readings))
        if not is_precision_proper_name_surface(surface):
            skipped["unsupported_surface"] += 1
            continue
        if not is_supported_reading(reading):
            skipped["invalid_or_unsupported_reading"] += 1
            continue
        if is_uncertain_numeric_surface(surface, reading):
            skipped["uncertain_numeric"] += 1
            continue
        if is_reading_too_short(surface, reading):
            skipped["reading_shorter_than_surface"] += 1
            continue
        eligible[surface] = reading

    # Only index surfaces which survived the precision filter. This keeps the
    # collision audit small even though the generated UniDic contains hundreds
    # of thousands of candidates.
    existing_readings: dict[str, set[str]] = defaultdict(set)
    eligible_surfaces = set(eligible)
    for existing_reading, candidates in groups.items():
        for candidate in candidates:
            normalized_surface = normalize_external_surface(candidate[1])
            if normalized_surface in eligible_surfaces:
                existing_readings[normalized_surface].add(existing_reading)

    external: dict[
        str, dict[str, tuple[int, str, int, int, int, int, int, int]]
    ] = defaultdict(dict)
    for surface, reading in eligible.items():
        existing = existing_readings.get(surface)
        if existing:
            key = (
                "already_in_dictionary"
                if reading in existing
                else "conflicts_with_dictionary"
            )
            skipped[key] += 1
            continue
        external[reading][surface] = (
            WIKIDATA_PROPER_NOUN_COST,
            surface,
            FLAG_WIKIDATA,
            POS_PROPER_NOUN,
            DETAIL_NOUN_PROPER,
            0,
            left_id,
            right_id,
        )

    added_entries = 0
    new_reading_groups = 0
    reserved_existing_candidates = 0
    sample_additions: list[dict[str, str]] = []
    for reading, entries_by_surface in external.items():
        all_additions = sorted(
            entries_by_surface.values(),
            key=lambda entry: (utf16_length(entry[1]), entry[1].encode("utf-8")),
        )
        additions = all_additions[:MAX_WIKIDATA_CANDIDATES_PER_READING]
        skipped["candidate_limit"] += len(all_additions) - len(additions)
        if not additions:
            continue
        added_entries += len(additions)
        for addition in additions:
            if len(sample_additions) >= 20:
                break
            sample_additions.append({"surface": addition[1], "reading": reading})
        existing = groups.get(reading, [])
        if not existing:
            groups[reading] = additions
            new_reading_groups += 1
            continue

        # Preserve every reachable NDLSH candidate, reserve up to two slots
        # for Wikidata, and move displaced UniDic candidates to the tail rather
        # than deleting them from the dictionary.
        normal = existing[:MAX_CANDIDATES_PER_READING]
        tail = existing[MAX_CANDIDATES_PER_READING:]
        protected = [entry for entry in normal if entry[2] & FLAG_NDLSH]
        ordinary = [entry for entry in normal if not entry[2] & FLAG_NDLSH]
        reserve = min(len(additions), MAX_WIKIDATA_CANDIDATES_PER_READING)
        ordinary_limit = max(
            0, MAX_CANDIDATES_PER_READING - len(protected) - reserve
        )
        reachable = sorted(
            ordinary[:ordinary_limit] + protected + additions[:reserve],
            key=rank_key,
        )
        displaced = ordinary[ordinary_limit:]
        groups[reading] = reachable + additions[reserve:] + displaced + tail
        reserved_existing_candidates += reserve

    return {
        "source_file": source.name,
        "source_size": source.stat().st_size,
        "source_sha256": file_sha256(source),
        "source_rows": source_rows,
        "normalized_surfaces": len(source_readings),
        "eligible_surfaces_before_dictionary_collision": len(eligible),
        "new_reading_groups": new_reading_groups,
        "added_entries": added_entries,
        "reserved_existing_candidate_slots": reserved_existing_candidates,
        "max_candidates_per_reading": MAX_WIKIDATA_CANDIDATES_PER_READING,
        "sample_additions": sample_additions,
        "selection_policy": (
            "explicit P1814, one reading per normalized surface, two-or-more kanji, "
            "non-numeric, no UniDic/NDLSH collision"
        ),
        "skipped": skipped,
    }


def build_connection_model(
    groups: dict[str, list[tuple[int, str, int, int, int, int, int, int]]],
    left_definitions: list[tuple[str, ...]],
    right_definitions: list[tuple[str, ...]],
    matrix_path: Path,
) -> tuple[dict[tuple[str, ...], int], list[int], int]:
    left_frequency: Counter[int] = Counter()
    right_frequency: Counter[int] = Counter()
    used_signatures = {left_definitions[0], right_definitions[0]}
    for candidates in groups.values():
        for candidate_index, candidate in enumerate(candidates):
            left_id, right_id = candidate[6], candidate[7]
            if left_id >= len(left_definitions) or right_id >= len(right_definitions):
                raise ValueError("lex.csv contains an out-of-range context ID")
            used_signatures.add(left_definitions[left_id])
            used_signatures.add(right_definitions[right_id])
            # The appended single-kanji entries are display-only fallbacks.
            # Keep them out of representative-frequency calculation so merely
            # adding more visible kanji cannot alter ordinary path scores.
            if candidate_index < MAX_CANDIDATES_PER_READING:
                left_frequency[left_id] += 1
                right_frequency[right_id] += 1

    signatures = sorted(used_signatures)
    if len(signatures) > 255:
        raise ValueError(f"Too many compact context classes: {len(signatures)}")
    class_by_signature = {signature: index for index, signature in enumerate(signatures)}
    bos_class = class_by_signature[left_definitions[0]]

    def representatives(
        definitions: list[tuple[str, ...]], frequency: Counter[int]
    ) -> list[list[tuple[int, int]]]:
        members: list[list[tuple[int, int]]] = [[] for _ in signatures]
        for context_id, signature in enumerate(definitions):
            weight = frequency[context_id]
            if context_id == 0:
                weight = max(weight, 1)
            if weight:
                members[class_by_signature[signature]].append((context_id, weight))
        for values in members:
            values.sort(key=lambda item: (-item[1], item[0]))
            del values[CONTEXT_REPRESENTATIVES:]
        return members

    left_representatives = representatives(left_definitions, left_frequency)
    right_representatives = representatives(right_definitions, right_frequency)
    matrix_size = matrix_path.stat().st_size
    expected_size = 4 + 2 * len(left_definitions) * len(right_definitions)
    if matrix_size != expected_size:
        raise ValueError(
            f"Unexpected matrix.bin size: {matrix_size}, expected {expected_size}")

    costs: list[int] = []
    with matrix_path.open("rb") as matrix_file:
        matrix = mmap.mmap(matrix_file.fileno(), 0, access=mmap.ACCESS_READ)
        right_size, left_size = struct.unpack_from("<HH", matrix, 0)
        if right_size != len(right_definitions) or left_size != len(left_definitions):
            raise ValueError("matrix.bin dimensions do not match context definitions")
        for right_class in range(len(signatures)):
            right_values = right_representatives[right_class]
            for left_class in range(len(signatures)):
                left_values = left_representatives[left_class]
                weighted_cost = 0
                total_weight = 0
                for right_id, right_weight in right_values:
                    for left_id, left_weight in left_values:
                        weight = right_weight * left_weight
                        offset = 4 + 2 * (right_id * left_size + left_id)
                        weighted_cost += struct.unpack_from("<h", matrix, offset)[0] * weight
                        total_weight += weight
                cost = round(weighted_cost / total_weight) if total_weight else 0
                costs.append(max(-32768, min(32767, cost)))
        matrix.close()
    return class_by_signature, costs, bos_class


def encode_group(
    reading: str,
    candidates: list[tuple[int, str, int, int, int, int, int, int]],
    left_definitions: list[tuple[str, ...]],
    right_definitions: list[tuple[str, ...]],
    class_by_signature: dict[tuple[str, ...], int],
) -> bytes:
    reading_bytes = reading.encode("utf-8")
    output = bytearray(struct.pack("<HH", len(reading_bytes), len(candidates)))
    output.extend(reading_bytes)
    for (cost, surface, flags, candidate_pos, morphology, candidate_forms,
         left_id, right_id) in candidates:
        surface_bytes = surface.encode("utf-8")
        output.extend(struct.pack(
            "<iHBBBBBB", cost, len(surface_bytes), flags, candidate_pos, morphology,
            candidate_forms, class_by_signature[left_definitions[left_id]],
            class_by_signature[right_definitions[right_id]]))
        output.extend(surface_bytes)
    return bytes(output)


def write_dictionary(
    output: Path,
    groups: dict[str, list[tuple[int, str, int, int, int, int, int, int]]],
    left_definitions: list[tuple[str, ...]],
    right_definitions: list[tuple[str, ...]],
    class_by_signature: dict[tuple[str, ...], int],
    connection_costs: list[int],
    bos_class: int,
) -> int:
    encoded_groups = [
        encode_group(reading, groups[reading], left_definitions, right_definitions,
                     class_by_signature)
        for reading in sorted(groups)
    ]
    fixed_header_size = struct.calcsize("<8sIIIHBB")
    header_size = fixed_header_size + 4 * len(encoded_groups)
    offsets: list[int] = []
    position = header_size
    for group in encoded_groups:
        offsets.append(position)
        position += len(group)
    connection_offset = position

    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("wb") as output_file:
        output_file.write(struct.pack(
            "<8sIIIHBB", MAGIC, FORMAT_VERSION, len(encoded_groups), connection_offset,
            len(class_by_signature), bos_class, 0))
        if offsets:
            output_file.write(struct.pack(f"<{len(offsets)}I", *offsets))
        for group in encoded_groups:
            output_file.write(group)
        output_file.write(struct.pack(f"<{len(connection_costs)}h", *connection_costs))
    return position + 2 * len(connection_costs)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path, help="UniDic lex.csv")
    parser.add_argument("output", type=Path, help="Output dictionary file")
    parser.add_argument(
        "--unidic-directory", type=Path,
        help="Directory containing left-id.def, right-id.def, and matrix.bin")
    parser.add_argument(
        "--ndlsh", type=Path,
        help="gzip TSV generated by the local NDLSH reading dictionary")
    parser.add_argument(
        "--wikidata", type=Path,
        help="offline gzip TSV with Wikidata Japanese labels and explicit P1814 readings")
    parser.add_argument(
        "--corpus-counts", action="append", default=[],
        help="training-only unigram TSV(.gz) with optional :weight to prioritize frequent words")
    args = parser.parse_args()

    unidic_directory = args.unidic_directory or args.source.parent
    left_definitions = read_context_definitions(unidic_directory / "left-id.def")
    right_definitions = read_context_definitions(unidic_directory / "right-id.def")
    freq_bonuses, corpus_sources = load_corpus_frequency_bonuses(args.corpus_counts)
    groups, rows_read, rows_kept = read_entries(args.source, freq_bonuses)
    class_by_signature, connection_costs, bos_class = build_connection_model(
        groups, left_definitions, right_definitions, unidic_directory / "matrix.bin")
    ndlsh_metadata = None
    if args.ndlsh is not None:
        ndlsh_metadata = merge_ndlsh_entries(
            groups, args.ndlsh, left_definitions, right_definitions, freq_bonuses)
    wikidata_metadata = None
    if args.wikidata is not None:
        wikidata_metadata = merge_wikidata_entries(
            groups, args.wikidata, left_definitions, right_definitions, freq_bonuses)
    output_size = write_dictionary(
        args.output, groups, left_definitions, right_definitions, class_by_signature,
        connection_costs, bos_class)
    metadata = {
        "format": FORMAT_VERSION,
        "source_package": args.source.parent.name,
        "source_file": args.source.name,
        "source_size": args.source.stat().st_size,
        "rows_read": rows_read,
        "unique_entries_before_limit": rows_kept,
        "reading_groups": len(groups),
        "entries": sum(len(candidates) for candidates in groups.values()),
        "max_candidates_per_reading": MAX_CANDIDATES_PER_READING,
        "max_overflow_candidates_per_reading": MAX_OVERFLOW_CANDIDATES_PER_READING,
        "max_additional_single_kanji_per_reading": MAX_SINGLE_KANJI_CANDIDATES_PER_READING,
        "inflecting_candidates_per_reading": INFLECTING_CANDIDATES_PER_READING,
        "suffix_candidates_per_reading": SUFFIX_CANDIDATES_PER_READING,
        "connection_classes": len(class_by_signature),
        "connection_matrix_entries": len(connection_costs),
        "connection_matrix_size": 2 * len(connection_costs),
        "connection_representatives_per_class": CONTEXT_REPRESENTATIVES,
        "output_size": output_size,
    }
    if corpus_sources:
        metadata["corpus_frequency_priority"] = {
            "bonus_scale": CORPUS_FREQUENCY_BONUS_SCALE,
            "sources": corpus_sources,
        }
    if ndlsh_metadata is not None:
        metadata["ndlsh"] = ndlsh_metadata
    if wikidata_metadata is not None:
        metadata["wikidata"] = wikidata_metadata
    metadata_path = args.output.with_suffix(args.output.suffix + ".json")
    metadata_path.write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    print(json.dumps(metadata, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
