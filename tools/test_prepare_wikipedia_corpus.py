import bz2
import tempfile
import unittest
from pathlib import Path

from prepare_wikipedia_benchmark import REMOVED
from prepare_wikipedia_corpus import Exclusions, normalize, pages, usable

DUMP = """<mediawiki xmlns="http://www.mediawiki.org/xml/export-0.11/">
  <page><title>記事</title><ns>0</ns><id>10</id>
    <revision><id>100</id><text>本文の最初の文です。</text></revision></page>
  <page><title>転送</title><ns>0</ns><id>11</id><redirect title="記事" />
    <revision><id>101</id><text>#REDIRECT [[記事]]</text></revision></page>
  <page><title>Wikipedia:方針</title><ns>4</ns><id>12</id>
    <revision><id>102</id><text>方針の文です。</text></revision></page>
  <page><title>空</title><ns>0</ns><id>13</id>
    <revision><id>103</id><text /></revision></page>
</mediawiki>"""


class CorpusTests(unittest.TestCase):
    def test_pages_keep_namespace_zero_articles_only(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "dump.xml.bz2"
            path.write_bytes(bz2.compress(DUMP.encode("utf-8")))
            self.assertEqual(list(pages(path)), [(10, 100, "記事", "本文の最初の文です。"), (13, 103, "空", "")])

    def test_usable_sentences_are_japanese_prose_without_urls(self):
        self.assertTrue(usable("東京都の人口は多い。"))
        self.assertTrue(usable(f"{REMOVED}年に東京へ移った。"))
        self.assertFalse(usable("短い。"))
        self.assertFalse(usable("公式サイト https://example.jp を参照。"))
        self.assertFalse(usable("The quick brown fox は英文。"))

    def test_exclusions_catch_benchmark_pages_exact_and_near_copies(self):
        reference = normalize("家計を助けるため、領主の家に奉公している。")
        exclusions = Exclusions({42}, {normalize("評価記事の文そのものである。")}, [reference])
        self.assertIn(42, exclusions.page_ids)
        self.assertEqual(exclusions.reason("評価記事の文 そのものである。"), "exact")
        self.assertEqual(exclusions.reason("家計を助けるため、領主の家に奉公していた。"), "near_duplicate")
        self.assertIsNone(exclusions.reason("家計を助けるため、彼は町の商家で長く働いた。"))
        self.assertIsNone(exclusions.reason("まったく関係のない文章である。"))


if __name__ == "__main__":
    unittest.main()
