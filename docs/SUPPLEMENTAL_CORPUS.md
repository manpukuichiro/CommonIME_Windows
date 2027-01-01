# 業務・技術説明文の小規模追加コーパス

2026-10-18 時点の変換精度比較用データ。既存の Tatoeba に不足する説明文の用例を補う最初の実験として作成した。特定の誤変換語を含む文を選んだり、正解文を手書きしたりしていない。学習用のうち1,665文を言語モデルへ取り込んだ。[採用方法と比較結果](SUPPLEMENTAL_LANGUAGE_MODEL_2026-10-18.md)を参照。

## 出典と利用条件

1. **デジタル庁デザインシステム β 版、2026-10-14 版**
   - 配布ページ: https://design.digital.go.jp/dads/resources/
   - 固定版 Markdown ZIP: https://design.digital.go.jp/dads/dads-markdown-20261014.zip
   - 利用上の注意: https://design.digital.go.jp/dads/introduction/notices/
   - コピーライトポリシー: https://www.digital.go.jp/copyright-policy
   - Markdown 文書が「デザインシステム本体」に含まれることと、本体にコピーライトポリシーを適用することが明記されている。特記のない本文はデジタル庁に帰属し、**公共データ利用規約第 1.0 版（PDL 1.0）**が適用される。
   - `components`、`foundations`、`guidance` 配下の各項目の `index.md` を全て対象とし、抽出可能な説明文のある 61 文書を使用した。画像の説明、図表、引用ブロック、コード、更新履歴、利用規約の文章自体は使用しない。

2. **2025 年版中小企業白書、第 1 部・第 2 部の本文**
   - 目次: https://www.chusho.meti.go.jp/pamflet/hakusyo/2025/chusho/index.html
   - 利用規約: https://www.chusho.meti.go.jp/riyou_kiyaku.html
   - 本文に **PDL 1.0** を適用。図表・出典表示・写真・第三者の権利がある部分は別途扱う必要があるため、直接の本文段落のみを利用し、脚注と企業事例の囲み領域を除外した。
   - 第 1 部・第 2 部の 23 節を事前に取得対象とした。9 節を取得できたが、その後 HTTP 202 と `x-amzn-waf-action: challenge` / 空本文の応答があり、取得を中止した。回避処理は行っていない。取得できなかった 14 節は manifest の `unavailable_documents` に記録し、コーパスに含めていない。

PDL 1.0 原文: https://www.digital.go.jp/resources/open_data/public_data_license_v1.0

PDL 1.0 は出典表示、加工した旨の表示、第三者の権利の尊重を条件として、複製・翻案・商用利用等を許諾している。これは学習や評価のための加工物であり、各府省が作成・推奨した IME や未加工データではない。規約は 2026-10-18 に確認した。

配布時の出典表示案:

> 出典：2025年版中小企業白書（中小企業庁、各文書 URL は `tools/supplemental_corpus_sources.json` を参照）およびデジタル庁デザインシステム（https://design.digital.go.jp/dads/）を加工して CommonIME の開発用コーパス・言語統計を作成。公共データ利用規約第1.0版（https://www.digital.go.jp/resources/open_data/public_data_license_v1.0）に従って利用。本文抽出、正規化、文分割、重複除去、用例の統計処理を実施した。

## データと分割

| 出典 | 学習文 | 評価文 | 合計 |
| --- | ---: | ---: | ---: |
| デジタル庁デザインシステム | 1,526 | 201 | 1,727 |
| 中小企業白書の取得成功部分 | 142 | 69 | 211 |
| 合計 | 1,668 | 270 | 1,938 |

- 文書は 70 件。学習 55 文書、評価 15 文書。
- 文書 ID の SHA-256 から約 20% を評価へ割り当てる。各ページ内の文を分割して混在させない。分割 salt は実装に固定し、モデルの成績によって選び直さない。
- 本文を NFKC 正規化し空白を除去。句点等で終わる 12～300 文字の文のみ抽出し、完全一致重複 48 文を除去。学習文書と評価文書の両方にある同文は学習側だけに残す。
- 同じ分野・同じ出版物内での評価であり、未知分野への汎化を保証するものではない。近い内容を言い換えた文の重複は取り除いていない。
- DADS の UI・アクセシビリティ説明文が大部分を占め、広い業務用語全体を代表するコーパスではない。中小企業白書 211 文だけを主要な効果の根拠としない。

生成物は `build/phrase-evaluation/corpus/` 配下にある。再取得に依存せず生成・評価を再現できるよう、同一内容の全件JSONLとprovenanceを `third_party/supplemental-corpus/sentences.jsonl` / `provenance.json` に固定保存した。通常のIME配布に本文は不要。

- `supplemental.jsonl`: 全件。各行に `text`、`sentence_id`、`document_id`、`document_group`、`source_url`、`license`、`license_url`、`source_sha256`、`split` を保存。
- `train.jsonl` / `heldout.jsonl`: 学習用 / 評価用の分割済みデータ。
- `supplemental.txt` / `train.txt` / `heldout.txt`: 1 行 1 文の確認用テキスト。
- `provenance.json`: 文書一覧、ハッシュ、分割、文数、加工と出典情報。
- `raw/`: 取得原文と ZIP のローカルキャッシュ。IME 実行時には利用しない。

全件 JSONL の SHA-256: `8ac6445e1de47434737e4ab0cf6364ef233caced8e6ee07ce291938b2722b66e`

## 再現

取得先、ZIP 内の文書パス、取得原文と文書ごとの SHA-256 を `tools/supplemental_corpus_sources.json` に固定した。通常の実行はネット接続しない。キャッシュのハッシュが違う場合は停止する。

```powershell
python tools/prepare_supplemental_corpus.py
python -m unittest discover -s tools -p test_prepare_supplemental_corpus.py -v
```

キャッシュがない環境では `--download` で manifest の固定 URL のみを取得できる。HTTP challenge やページ変更がある場合は停止する。取得制限を回避する機能は設けていない。今回の原文取得には PowerShell の `Invoke-WebRequest` を用いた。Python の `urllib` は中小企業庁の一部 URL で HTTP 403 になった。

将来、原文の更新を確認して取り込む場合のみ `--update-lock` を使う。通常の再現や比較でこの指定を行うと、比較条件が変わるため使わない。取得原文は `build/` の一時実験データであり、リポジトリには取得処理・固定manifest・本文抽出済みJSONLとprovenance・この出典文書を保存する。

抽出器の検証では、HTML の企業事例・脚注・画像の除外、Markdown の引用・画像・表・コードの除外、文書単位の分割、学習評価間の同文除去、原文改変時のハッシュ不一致を確認した。実データの抽出文も標本確認し、原文キャッシュからの再生成で同じ JSONL ハッシュを確認した。
