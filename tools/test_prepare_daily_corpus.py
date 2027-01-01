import bz2
import json
import tempfile
import unittest
from pathlib import Path

from prepare_daily_corpus import (
    ROOT, decode_html, extract_sentences, filter_rows, group_split,
    load_exclusions, normalize, prepare, sha256, split_sentences,
)


def row(text, identifier, split="train", domain="food"):
    return {"text": text, "sentence_id": identifier + ":0", "document_id": identifier,
            "document_group": identifier, "split": split, "domain": domain}


class DailyCorpusTests(unittest.TestCase):
    def test_inner_full_stops_preserve_complete_sentence_and_discard_fragments(self):
        paragraphs = ["全国(梅雨のない北海道を除く。)を12の地域に分けて発表しています。",
                      "法律では「条件を明示しなければならない。」と規定されています。",
                      "(6)退職に関する事項(解雇の事由を含む。)",
                      "(8)臨時に支払われる賃金(退職手当を除く。)"]
        self.assertEqual(split_sentences(paragraphs), paragraphs[:2])

    def test_line_break_does_not_join_unpunctuated_heading_to_prose(self):
        html = '''<div id="main_content"><li><span style="text-decoration:underline">使った後はきれいに洗って乾かしましょう</span><br>
        <span>中に水分や食品が残っていると、そこからカビが生えるおそれがあります。</span><br>
        <span>使った後は中身を全て出し、きれいに洗って乾かして保管しましょう。</span></li></div>'''
        self.assertEqual(extract_sentences(html, {"format": "maff"})[0], [
            "中に水分や食品が残っていると、そこからカビが生えるおそれがあります。",
            "使った後は中身を全て出し、きれいに洗って乾かして保管しましょう。",
        ])

    def test_maff_nested_list_is_once_and_third_party_regions_are_excluded(self):
        html = '''<p>本文ではない案内文章は除外してください。</p>
        <div id="main_content">
        <h2>見出しの文章は抽出しないでください。</h2>
        <ul><li>食品は必要な量だけ購入してください。
          <ul><li>購入した食品は冷蔵庫で保存しましょう。</li></ul>
          保存する容器を清潔にしてください。</li></ul>
        <p>食器を使った後は<sup>1</sup>きれいに洗いましょう。</p>
        <p><img alt="写真に写っている食材を利用しています。">写真の説明を抽出しないでください。</p>
        <figure><p>他者の図版にある説明を抽出しません。</p></figure>
        <table><tr><td><p>外部資料から引用した温度表を除外します。</p></td></tr></table>
        <p class="caption">画像の説明は抽出対象外にしています。</p>
        <p>出典：別の機関が作成した資料を参照しています。</p>
        <blockquote><p>第三者の引用文章をここに掲載しています。</p></blockquote>
        <div class="outline"><p>お問い合わせはこちらへ連絡してください。</p></div>
        </div><footer><p>ページ末尾の案内文は利用しないでください。</p></footer>'''
        result, _ = extract_sentences(html, {"format": "maff"})
        self.assertEqual(result, [
            "食品は必要な量だけ購入してください。", "保存する容器を清潔にしてください。",
            "購入した食品は冷蔵庫で保存しましょう。", "食器を使った後はきれいに洗いましょう。",
        ])

    def test_jma_scope_breadcrumb_and_navigation(self):
        html = '''<p>サイトの外側にある説明を除外してください。</p><div class="jma-cms">
        <ul class="breadcrumb"><li>気象についての詳しい説明をご利用ください。</li></ul>
        <h2>気温の変化はどのように調べるのですか？</h2>
        <p>観測された気温から平均値を計算します。</p>
        <p>説明については関連ページをご覧ください。</p>
        <p>詳しい説明もあわせてご覧ください。</p>
        <p>資料をダウンロードしてご活用ください。</p>
        <li><a href="other.html">食中毒を防ぐために注意してください。</a></li>
        <nav><p>案内文は学習対象に含めないでください。</p></nav></div>'''
        self.assertEqual(extract_sentences(html, {"format": "jma"})[0], ["観測された気温から平均値を計算します。"])

    def test_mhlw_only_answer_and_no_table_or_reader(self):
        html = '''<div class="l-contentMain"><h2>質問</h2>
        <p class="m-txtM">質問した文章を学習に入れないでください。</p>
        <h2>回答</h2><div><p>採用時には労働条件を明示する必要があります。</p>
        <table><tr><td><p class="m-txtM">年数と休暇日数の表は抽出しないでください。</p></td></tr></table>
        <p class="m-txtM">（※1）こちらは補足の注釈を説明しています。</p></div>
        <div class="m-boxReader"><p>ファイル閲覧用のアプリを取得してください。</p></div>
        <h2>関連情報</h2><p class="m-txtM">関連ページの案内を抽出しないでください。</p></div>'''
        self.assertEqual(extract_sentences(html, {"format": "mhlw"})[0], ["採用時には労働条件を明示する必要があります。"])

    def test_mhlw_legacy_encoding_and_answer(self):
        html = '''<meta charset="shift_jis"><div id="naiyou">
        <p><img alt="質問">Ｑ．勤務条件に関する質問をしています。</p>
        <p class="list05">Ａ．賃金は毎月決まった日に支払います。</p>
        <div class="pal05 text"><p>労働条件を事前に確認してください。</p></div></div>'''
        decoded = decode_html(html.encode("cp932"), {"format": "mhlw"})
        self.assertEqual(extract_sentences(decoded, {"format": "mhlw"})[0], [
            "賃金は毎月決まった日に支払います。", "労働条件を事前に確認してください。",
        ])

    def test_mhlw_old_section_template_answer_list(self):
        html = '''<div id="contentsInner"><div class="section"><h2>質問</h2>
        <ul><li>質問に含まれる文章をここに記載しています。</li></ul></div>
        <div class="section"><h2>回答</h2><ul><li>職場における労働条件を確認してください。</li></ul></div></div>'''
        self.assertEqual(extract_sentences(html, {"format": "mhlw"})[0], ["職場における労働条件を確認してください。"])

    def test_mhlw_wrapped_sentence_is_not_dangling_suffix(self):
        html = '''<div class="l-contentMain"><h2>回答</h2><p class="m-txtM">
        労働時間が<br>一定の長さを超える場合は<br>所定の長さ<br>
        の休憩を与えなければならない、と定めています。</p>
        <p class="m-txtM">注意すべきポイントはこちらを参照ください。</p></div>'''
        self.assertEqual(extract_sentences(html, {"format": "mhlw"})[0], [
            "労働時間が一定の長さを超える場合は所定の長さの休憩を与えなければならない、と定めています。",
        ])

    def test_changed_or_ambiguous_layout_fails_closed(self):
        for html, fmt in (("<p>抽出する範囲が存在しない文章です。</p>", "maff"),
                          ('<div class="l-contentMain"><p class="m-txtM">回答の見出しがない文章になります。</p></div>', "mhlw"),
                          ('<div id="main_content"></div><div id="main_content"></div>', "maff")):
            with self.assertRaises(ValueError):
                extract_sentences(html, {"format": fmt})
        with self.assertRaises(ValueError):
            extract_sentences('<div id="main_content"><p>正しい範囲にある説明の文章です。</p></div>',
                              {"format": "maff", "container": "#other"})

    def test_normalized_exact_and_near_duplicates_are_excluded_before_caps(self):
        training = "冷蔵庫に食品を保管するときは、清潔な保存容器を用意して適切に温度を管理しましょう。"
        heldout = training.replace("用意", "準備")
        rows = [row("食品Ａを冷蔵庫に保存してください。", "a"),
                row("食品 A を冷蔵庫に保存してください。", "b", "heldout"),
                row(training, "c"), row(heldout, "d", "heldout"),
                row("働く時間と休みの条件を事前に確認してください。", "e", "heldout", "work"),
                row("既存の文章と重なるものをここで確認します。", "f")]
        selected, audit = filter_rows(rows, {normalize(rows[-1]["text"])})
        self.assertEqual({r["document_id"] for r in selected}, {"a", "c", "e"})
        self.assertEqual({r["reason"] for r in audit}, {"existing_corpus_overlap", "exact_duplicate", "near_training_duplicate"})

    def test_sampling_reproducible_and_capped_separately_per_domain(self):
        rows = [row(f"{domain}で保存する食品の番号は{i}として記録しています。", f"{domain}-{i}", domain=domain)
                for domain in ("food", "weather") for i in range(12)]
        first, _ = filter_rows(rows, set(), train_cap=3)
        second, _ = filter_rows(list(reversed(rows)), set(), train_cap=3)
        self.assertEqual(first, second)
        self.assertEqual(len(first), 6)
        self.assertEqual(len([r for r in first if r["domain"] == "food"]), 3)

    def test_tatoeba_text_column_and_nfkc_overlap(self):
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
            root = Path(directory)
            corpus = root / "primary.tsv.bz2"
            with bz2.open(corpus, "wt", encoding="utf-8") as stream:
                stream.write("1\tjpn\t食品Ａを 保存してください。\tuser\tdate\n")
            older = root / "older.jsonl"
            older.write_text(json.dumps({"text": "休暇 の取得について確認します。"}, ensure_ascii=False) + "\n", encoding="utf-8")
            excluded, metadata = load_exclusions(corpus, [older])
            self.assertEqual(excluded, {"食品Aを保存してください。", "休暇の取得について確認します。"})
            self.assertEqual(len(metadata), 2)
            with self.assertRaises(FileNotFoundError):
                load_exclusions(corpus, [root / "missing.jsonl"])

    def test_prepare_hash_and_group_split_consistency(self):
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
            base = Path(directory)
            raw, output = base / "raw", base / "out"
            raw.mkdir()
            primary = base / "primary.txt"
            primary.write_text("既存資料にある文章は利用しません。\n", encoding="utf-8")
            documents = []
            for docid in ("food-a", "food-b"):
                data = ('<div id="main_content"><p>購入した食品を適切に保存しましょう。</p></div>').encode()
                (raw / (docid + ".html")).write_bytes(data)
                documents.append({"document_id": docid, "document_group": "same-group", "domain": "food",
                                  "url": "https://example.com/" + docid, "sha256": sha256(data), "format": "maff",
                                  "site_terms_url": "https://example.com/terms", "split": "train"})
            manifest = base / "manifest.json"
            manifest.write_text(json.dumps({"version": 1, "documents": documents}), encoding="utf-8")
            stats = prepare(manifest, raw, output, primary, [])
            self.assertEqual(stats["sentence_counts"], {"train": 1})
            self.assertEqual(stats["exclusion_counts"], {"exact_duplicate": 1})
            self.assertEqual(stats["corpus_sha256"], sha256((output / "sentences.jsonl").read_bytes()))
            self.assertEqual(group_split("fixed-group"), group_split("fixed-group"))
            documents[1]["split"] = "heldout"
            manifest.write_text(json.dumps({"version": 1, "documents": documents}), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "Conflicting"):
                prepare(manifest, raw, output, primary, [])
            documents[1]["split"] = "train"
            manifest.write_text(json.dumps({"version": 1, "documents": documents}), encoding="utf-8")
            (raw / "food-a.html").write_bytes(b"modified source")
            with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
                prepare(manifest, raw, output, primary, [])


if __name__ == "__main__":
    unittest.main()
