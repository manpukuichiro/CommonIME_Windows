#!/usr/bin/env python3

from __future__ import annotations

import csv
import gzip
import tempfile
import unittest
from pathlib import Path

import generate_unidic_dictionary as generator


def candidate(
    surface: str,
    *,
    flags: int = 0,
    cost: int = 1000,
) -> tuple[int, str, int, int, int, int, int, int]:
    return (cost, surface, flags, generator.POS_NOUN, generator.DETAIL_NOUN_GENERAL, 0, 0, 0)


class ReadingLengthTests(unittest.TestCase):
    def test_partial_external_readings_are_rejected(self) -> None:
        self.assertTrue(generator.is_reading_too_short("鹿児島市立吉野小学校", "よしの"))
        self.assertTrue(generator.is_reading_too_short("三重県立盲学校", "もうがっこう"))
        self.assertFalse(generator.is_reading_too_short("国立国会図書館", "こくりつこっかいとしょかん"))
        self.assertFalse(generator.is_reading_too_short("ヴィクトリア", "びくとりあ"))
        self.assertFalse(generator.is_reading_too_short("百舌鳥", "もず"))  # short surfaces are left alone


class WikidataMergeTests(unittest.TestCase):
    def test_crowded_reading_keeps_multiple_productive_suffixes_reachable(self) -> None:
        rows: list[list[str]] = []

        def add_row(surface: str, cost: int, pos1: str, pos2: str = "一般") -> None:
            row = ["*"] * 25
            row[0] = surface
            row[1] = "0"
            row[2] = "0"
            row[3] = str(cost)
            row[4] = pos1
            row[5] = pos2
            row[11] = surface
            row[24] = "セイ"
            rows.append(row)

        for index in range(20):
            add_row(chr(0x4E20 + index), 1000 + index, "名詞")
        for index, surface in enumerate(("生", "性", "星", "声")):
            add_row(surface, 20000 + index, "接尾辞", "名詞的")

        with tempfile.TemporaryDirectory() as temporary_directory:
            source = Path(temporary_directory) / "lex.csv"
            with source.open("w", encoding="utf-8", newline="") as output:
                csv.writer(output).writerows(rows)
            groups, _, _ = generator.read_entries(source)

        reachable = groups["せい"][: generator.MAX_CANDIDATES_PER_READING]
        suffixes = {entry[1] for entry in reachable if entry[2] & generator.FLAG_SUFFIX}
        self.assertEqual({"生", "性", "星", "声"}, suffixes)

    def test_corpus_frequency_keeps_common_words_above_rare_homophones(self) -> None:
        rows: list[list[str]] = []

        def add_row(surface: str, cost: int, pos2: str = "一般") -> None:
            row = ["*"] * 25
            row[0] = surface
            row[1] = "0"
            row[2] = "0"
            row[3] = str(cost)
            row[4] = "名詞"
            row[5] = "普通名詞"
            row[6] = pos2
            row[11] = surface
            row[24] = "キタイ"
            rows.append(row)

        for index in range(18):
            add_row(f"稀{chr(0x4E20 + index)}", 9000 + index)
        add_row("期待", 9573, "サ変可能")
        add_row("機体", 10769, "一般")

        with tempfile.TemporaryDirectory() as temporary_directory:
            temp = Path(temporary_directory)
            source = temp / "lex.csv"
            with source.open("w", encoding="utf-8", newline="") as output:
                csv.writer(output).writerows(rows)
            counts = temp / "1gram.tsv.gz"
            with gzip.open(counts, "wt", encoding="utf-8", newline="\n") as output:
                output.write("期待\t40000\n機体\t38000\n")
            bonuses, _ = generator.load_corpus_frequency_bonuses([f"{counts}:1"])
            groups, _, _ = generator.read_entries(source, bonuses)

        reachable = groups["きたい"][: generator.MAX_CANDIDATES_PER_READING]
        surfaces = [entry[1] for entry in reachable]
        self.assertEqual(surfaces[0], "期待")
        self.assertEqual(surfaces[1], "機体")
        # Stored UniDic ranking_cost must remain unmodified by corpus bonuses.
        self.assertEqual(reachable[0][0], generator.ranking_cost(rows[-2], "期待", 9573))
        self.assertEqual(reachable[1][0], generator.ranking_cost(rows[-1], "機体", 10769))

    def test_precision_filter_collision_and_reachable_limit(self) -> None:
        ordinary = [candidate(chr(0x4E20 + index), cost=1000 + index) for index in range(15)]
        protected_ndlsh = candidate(
            "既存件名", flags=generator.FLAG_NDLSH, cost=generator.NDLSH_SYNONYM_COST
        )
        groups = {
            "しょうとつよみ": [candidate("既存衝突名")],
            "きそんいっち": [candidate("既存一致名")],
            "きょうつう": ordinary + [protected_ndlsh],
        }
        rows = [
            ("Q1", "徳川家康", "トクガワイエヤス"),
            ("Q2", "曖昧名称", "あいまいめいしょう"),
            ("Q3", "曖昧名称", "あいまいなまえ"),
            ("Q4", "第一回", "だいいっかい"),
            ("Q5", "既存衝突名", "べつのよみかた"),
            ("Q6", "既存一致名", "きそんいっち"),
            ("Q7", "甲乙", "きょうつう"),
            ("Q8", "甲丙", "きょうつう"),
            ("Q9", "甲丁", "きょうつう"),
        ]

        with tempfile.TemporaryDirectory() as temporary_directory:
            source = Path(temporary_directory) / "wikidata.tsv.gz"
            with gzip.open(source, "wt", encoding="utf-8", newline="") as output:
                writer = csv.writer(output, delimiter="\t", lineterminator="\n")
                writer.writerow(("qid", "surface", "reading"))
                writer.writerows(rows)
            metadata = generator.merge_wikidata_entries(
                groups,
                source,
                [generator.PROPER_NOUN_CONTEXT_SIGNATURE],
                [generator.PROPER_NOUN_CONTEXT_SIGNATURE],
            )

        self.assertEqual(metadata["added_entries"], 3)
        self.assertEqual(metadata["new_reading_groups"], 1)
        self.assertEqual(metadata["skipped"]["multiple_readings"], 1)
        self.assertEqual(metadata["skipped"]["uncertain_numeric"], 1)
        self.assertEqual(metadata["skipped"]["conflicts_with_dictionary"], 1)
        self.assertEqual(metadata["skipped"]["already_in_dictionary"], 1)
        self.assertEqual(metadata["skipped"]["candidate_limit"], 1)
        self.assertEqual(groups["とくがわいえやす"][0][1], "徳川家康")

        reachable = groups["きょうつう"][:generator.MAX_CANDIDATES_PER_READING]
        self.assertEqual(sum(bool(item[2] & generator.FLAG_WIKIDATA) for item in reachable), 2)
        self.assertEqual(sum(bool(item[2] & generator.FLAG_NDLSH) for item in reachable), 1)
        self.assertEqual(len(groups["きょうつう"]), 18)


if __name__ == "__main__":
    unittest.main()
