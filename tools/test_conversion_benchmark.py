import json
import tempfile
import unittest
from pathlib import Path

from conversion_benchmark import (edit_distance, is_plain_phrase, katakana_to_hiragana, min_cer,
                                  read_cases, split_bucket, write_cases)
from evaluate_conversion_benchmark import group_results, summarize
from prepare_ajimee_benchmark import to_cases
from prepare_wikipedia_benchmark import clauses, eligible_text, split_sentences, wikitext_paragraphs


def case(identifier, context="", tags=(), kind="sentence", reading="かな"):
    return {"id": identifier, "benchmark": "ajimee", "split": "test", "kind": kind, "reading": reading,
            "context": context, "references": ["仮名"], "tags": list(tags)}


def result(identifier, with_context, full, space, rank=None):
    value = {"id": identifier, "with_context": with_context,
             "full": {"correct": full, "min_cer": 0.0 if full else 1.0},
             "space": {"correct": space, "min_cer": 0.0 if space else 0.5}}
    if rank is not False:
        value["convert"] = {"rank": rank}
    return value


class ScoringTests(unittest.TestCase):
    def test_min_cer_uses_the_closest_reference(self):
        self.assertEqual(edit_distance("家計を助ける", "花茎を助ける"), 2)
        self.assertAlmostEqual(min_cer(["家計を助ける", "かけいを助ける"], "家計を助ける"), 0.0)
        self.assertAlmostEqual(min_cer(["家計"], "花茎"), 1.0)

    def test_reading_normalization_keeps_punctuation(self):
        self.assertEqual(katakana_to_hiragana("ヴァイオリン、「キミ」ー"), "ゔぁいおりん、「きみ」ー")
        self.assertTrue(is_plain_phrase("かけいをたすける"))
        self.assertFalse(is_plain_phrase("かけい、たすける"))

    def test_split_is_stable_and_roughly_balanced(self):
        splits = [split_bucket(str(page), "salt:") for page in range(2000)]
        self.assertEqual(splits, [split_bucket(str(page), "salt:") for page in range(2000)])
        self.assertTrue(900 < splits.count("test") < 1100)

    def test_cases_round_trip_and_reject_duplicates(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "cases.jsonl"
            write_cases(path, [case("a"), case("b")])
            self.assertEqual([item["id"] for item in read_cases(path)], ["a", "b"])
            path.write_text("\n".join(json.dumps(case("a")) for _ in range(2)), encoding="utf-8")
            with self.assertRaises(ValueError):
                read_cases(path)

    def test_summary_counts_convert_only_for_ranked_cases(self):
        summary = summarize([result("a", False, True, True, 1), result("b", False, False, True, 3),
                             result("c", False, False, False, False)])
        self.assertEqual(summary["full_acc1"], 0.3333)
        self.assertEqual(summary["space_acc1"], 0.6667)
        self.assertEqual(summary["convert_cases"], 2)
        self.assertEqual(summary["convert_top1"], 0.5)
        self.assertEqual(summary["convert_top3"], 1.0)

    def test_context_ablation_pairs_identical_cases(self):
        cases = [case("a", context="辞書を", tags=["context"]), case("b", tags=["no_context"])]
        results = [result("a", True, True, True), result("b", False, False, False),
                   result("a", False, False, False)]
        groups = group_results(cases, results)
        self.assertEqual(groups["ajimee/sentence/test"]["cases"], 2)
        self.assertEqual(groups["ajimee/sentence/test"]["full_acc1"], 0.5)
        ablation = groups["ajimee/sentence/test#context_ablation"]
        self.assertEqual(ablation["with_context"]["full_acc1"], 1.0)
        self.assertEqual(ablation["without_context"]["full_acc1"], 0.0)


class SourceTests(unittest.TestCase):
    def test_ajimee_items_become_hiragana_cases_with_all_references(self):
        cases = to_cases([{"index": "1890", "context_text": "", "input": "カケイヲタスケルタメ、",
                           "expected_output": ["家計を助けるため、", "家計を助ける為、", "家計を助けるため、"],
                           "original_text": "家計を助けるため、"}])
        self.assertEqual(cases[0]["reading"], "かけいをたすけるため、")
        self.assertEqual(cases[0]["references"], ["家計を助けるため、", "家計を助ける為、"])
        self.assertEqual(cases[0]["tags"], ["no_context"])

    def test_wikipedia_prose_stops_at_reference_sections(self):
        wikitext = "導入文です。\n\n== 歴史 ==\n本文です。\n== 脚注 ==\n出典の文です。"
        self.assertEqual(wikitext_paragraphs(wikitext), ["導入文です。", "本文です。"])

    def test_wikitext_markup_is_rendered_or_marks_the_sentence_unusable(self):
        wikitext = ("{{Infobox 人物\n| 名前 = 某\n| 画像 = {{画像|a.jpg}}\n}}\n"
                    "'''某'''は[[東京都|東京]]の[[作家]]である<ref name=\"a\">出典</ref>。{{要出典|date=2020}}\n"
                    "[[ファイル:A.jpg|thumb|説明]]\n* 箇条書きの文。\n{|\n| 表の文。\n|}\n"
                    "彼は{{lang|en|Foo}}を書いた。\n[[Category:作家]]")
        paragraphs = wikitext_paragraphs(wikitext)
        self.assertEqual(split_sentences(paragraphs[0]), ["某は東京の作家である。"])
        self.assertEqual(len(paragraphs), 2)
        self.assertFalse(eligible_text(split_sentences(paragraphs[1])[0]))

    def test_lines_join_and_text_after_a_block_never_starts_mid_sentence(self):
        wikitext = "第一の行は\n続きの行である。\n\n: 引用された句\nと評された作品である。後の文は普通に使える。"
        paragraphs = wikitext_paragraphs(wikitext)
        self.assertEqual(paragraphs[0], "第一の行は続きの行である。")
        self.assertEqual([sentence for sentence in split_sentences(paragraphs[1]) if eligible_text(sentence)],
                         ["後の文は普通に使える。"])

    def test_template_starting_a_sentence_never_leaves_a_truncated_reference(self):
        paragraph = wikitext_paragraphs("前の文は短くない文である。{{by|2010年}}にタイガースに入団。")[0]
        self.assertEqual([sentence for sentence in split_sentences(paragraph) if eligible_text(sentence)],
                         ["前の文は短くない文である。"])

    def test_wikipedia_sentences_ignore_inner_full_stops_and_bad_brackets(self):
        self.assertEqual(split_sentences("彼は「行く。」と言った。次の文。"), ["彼は「行く。」と言った。", "次の文。"])
        self.assertEqual(split_sentences("壊れた）文。"), [])

    def test_wikipedia_text_excludes_digits_and_latin(self):
        self.assertTrue(eligible_text("東京都の人口は多いとされる。"))
        self.assertFalse(eligible_text("二〇二六年に2回開催された。"))
        self.assertFalse(eligible_text("Wikiという仕組みである。"))

    def test_clauses_keep_offsets_after_punctuation(self):
        tokens = [("今日", "きょう", False), ("、", "、", False), ("東京", "とうきょう", True), ("へ", "へ", False)]
        self.assertEqual(clauses(tokens), [(0, tokens[:1]), (3, tokens[2:])])


if __name__ == "__main__":
    unittest.main()
