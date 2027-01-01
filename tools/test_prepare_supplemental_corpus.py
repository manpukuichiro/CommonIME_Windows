import json
import tempfile
import unittest
from pathlib import Path

from prepare_supplemental_corpus import (
    ROOT, document_split, prepare, sentences_from_html, sentences_from_markdown, sha256,
)


class SupplementalCorpusTests(unittest.TestCase):
    def test_html_excludes_insets_footnotes_and_navigation(self):
        html = '''<p>これはページ外の案内文章です。</p>
        <div class="container-xl p-main-container">
          <p>経営資源を適切に<sup>12</sup>活用することが重要です。</p>
          <p style="font-size:10pt">これは第三者による脚注の文章です。</p>
          <div style="border:3px"><p>これは企業事例として引用された文章です。</p></div>
          <p><img alt="画像の説明文は利用しません。"></p>
          <p>出典：この文章は外部資料から引用しています。</p>
          <p>経営計画を適切に運用してください。</p>
        </div>'''
        self.assertEqual(sentences_from_html(html), [
            "経営資源を適切に活用することが重要です。",
            "経営計画を適切に運用してください。",
        ])

    def test_markdown_excludes_code_quotes_images_and_tables(self):
        markdown = '''---
title: "メタデータは抽出しない文章です。"
---
# 見出しは文章でも抽出しません。

入力内容を適切に確認してください。

> 引用された他者の文章は抽出しません。

![画像の説明文は抽出しません。](image.png)

| 表の中の文章は抽出しません。 |

```html
コード内部の文章は抽出しません。
```

- [入力項目](https://example.com/)を明確に説明してください。
'''
        self.assertEqual(sentences_from_markdown(markdown), [
            "入力内容を適切に確認してください。", "入力項目を明確に説明してください。",
        ])

    def test_document_holdout_and_duplicate_sentence_exclusion(self):
        ids = [f"test-document-{i}" for i in range(30)]
        train_id = next(i for i in ids if document_split(i) == "train")
        heldout_id = next(i for i in ids if document_split(i) == "heldout")
        temporary_root = (ROOT / "build").resolve()
        temporary_root.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=temporary_root) as directory:
            base = Path(directory)
            raw = base / "output/raw"
            raw.mkdir(parents=True)
            docs = []
            for docid in (train_id, heldout_id):
                unique = "学習用文章をここで確認してください。" if docid == train_id else "評価用文章をここで確認してください。"
                payload = ('<div class="p-main-container"><p>重複する文章は一度だけ保存してください。</p><p>' + unique + '</p></div>').encode()
                (raw / (docid + ".html")).write_bytes(payload)
                docs.append({"document_id": docid, "document_group": docid,
                             "url": "https://example.com/" + docid, "sha256": sha256(payload)})
            manifest = base / "manifest.json"
            manifest.write_text(json.dumps({"documents": docs, "license": "PDL-1.0", "license_url": "https://example.com/license",
                                            "attribution": "test", "modifications": "test"}), encoding="utf-8")
            prepare(manifest, base / "output")
            load = lambda split: [json.loads(line) for line in (base / f"output/{split}.jsonl").read_text(encoding="utf-8").splitlines()]
            train, heldout = load("train"), load("heldout")
            self.assertFalse({row["text"] for row in train} & {row["text"] for row in heldout})
            self.assertEqual(len(train), 2)
            self.assertEqual(len(heldout), 1)
            self.assertEqual({row["document_id"] for row in heldout}, {heldout_id})
            (raw / (train_id + ".html")).write_bytes(b"changed source")
            with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
                prepare(manifest, base / "output")


if __name__ == "__main__":
    unittest.main()
