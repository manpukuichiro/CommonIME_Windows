# Third-party notices

## Microsoft Windows classic samples

TSFの登録、キーイベント、Composition edit sessionの実装にあたり、Microsoftの `Windows-classic-samples/Samples/IME` を参照しています。

Copyright (c) Microsoft Corporation

Licensed under the MIT License. The full license is available at:

https://github.com/microsoft/Windows-classic-samples/blob/main/LICENSE

本リポジトリには、参照用に取得したMicrosoftリポジトリ自体は含めません。

## Unihan（常用漢字の判定）

単漢字候補の並べ替えに使う常用漢字の一覧は、Unicode Character Database の Unihan（Unicode 18.0.0、`Unihan_OtherMappings.txt` の kJoyoKanji）から生成しています。
Copyright © 1991-2026 Unicode, Inc. Unicode License V3。
https://www.unicode.org/Public/UCD/latest/ucd/Unihan.zip

## UniDic

かな漢字変換辞書は、国立国語研究所の「現代書き言葉UniDic ver.2025.12」から、読み・表記・語コストだけを抽出して生成しています。MeCab本体、接続行列、元のシステム辞書は同梱しません。

Copyright (c) 2023 National Institute for Japanese Language and Linguistics

修正BSDライセンスの全文は [third_party/unidic/BSD.txt](third_party/unidic/BSD.txt) を参照してください。

## Wikipedia日本語版（同梱言語モデル）

同梱の言語モデル（`assets/commonime-language-model.bin`）は、Wikipedia日本語版の2026-10-01版ダンプの本文から語の出現回数を数え、Tatoeba等の統計と組み合わせて推定しています。Wikipediaの本文はCreative Commons Attribution-ShareAlike 4.0で公開されており、著作者は各記事の履歴に記載されたウィキペディアの執筆者です。この言語モデルも同じ条件（CC BY-SA 4.0）で提供します。

https://dumps.wikimedia.org/jawiki/

https://creativecommons.org/licenses/by-sa/4.0/

本文の整形（wikitextの除去・文分割）、評価用の記事と文の除外、UniDicによる語の区切り、出現回数の集計、確率の推定と件数の絞り込みを行いました。元の本文と集計結果はIMEに同梱しません。手順は [docs/WIKIPEDIA_LANGUAGE_MODEL.md](docs/WIKIPEDIA_LANGUAGE_MODEL.md) を参照してください。

## Tatoeba

軽量言語モデルとリランカー学習用データは、Tatoeba contributorsの日本語文詳細エクスポートから統計値または候補順位の教師例を抽出して生成しています。元の文データと中間教師データは同梱しません。

https://tatoeba.org/en/downloads

Tatoebaのデータセットは原則としてCreative Commons Attribution 2.0 Franceで公開され、個別の文に別ライセンスが指定される場合があります。

https://creativecommons.org/licenses/by/2.0/fr/

## デジタル庁・中小企業庁の説明文コーパス

出典：デジタル庁デザインシステム（https://design.digital.go.jp/dads/）および2025年版中小企業白書（中小企業庁）を加工して、CommonIMEの追加用例・言語統計を作成しています。各文書のURLは [固定出典一覧](tools/supplemental_corpus_sources.json) と [用例スナップショット](third_party/supplemental-corpus/sentences.jsonl) に記録しています。

公共データ利用規約第1.0版（PDL 1.0）に従って利用しています。

https://www.digital.go.jp/resources/open_data/public_data_license_v1.0

本文抽出、正規化、文分割、重複除去、文書単位の学習・評価分割、統計処理を実施しました。図表、画像、引用ブロック、企業事例の囲み等は除外しています。加工内容と対象範囲は [追加コーパスの説明](docs/SUPPLEMENTAL_CORPUS.md) を参照してください。各府省の未加工の情報や、各府省が作成・推奨したIMEではありません。用例スナップショットは生成・評価用で、IMEの通常動作には不要です。

## 農林水産省・厚生労働省・気象庁の説明文コーパス

出典：農林水産省の食生活に関する解説、厚生労働省の労働条件に関するQ&A、気象庁の気象に関するQ&A（各URLは [固定出典一覧](tools/daily_corpus_sources.json)）を加工して、CommonIMEの追加用例・同梱言語モデルの統計を作成しています。

公共データ利用規約第1.0版（PDL 1.0、https://www.digital.go.jp/resources/open_data/public_data_license_v1.0）に従って利用しています。各提供元の利用条件は [農林水産省](https://www.maff.go.jp/j/use/link.html)、[厚生労働省](https://www.mhlw.go.jp/chosakuken/index.html)、[気象庁](https://www.jma.go.jp/jma/kishou/info/coment.html) を参照してください。

本文抽出、正規化、文分割、重複除去、文書群単位の学習・評価分割、分野ごとの文数制限、統計処理を実施しました。画像、図表、引用ブロック、第三者の出典付き資料は除外しています。各省庁の未加工の情報や、各省庁が作成・推奨したIMEではありません。固定文例は [third_party/daily-corpus](third_party/daily-corpus) に保存し、IMEの通常動作には使いません。比較実験の結果と対象範囲は [実験記録](docs/DAILY_CORPUS_EXPERIMENT_2026-10-18.md) を参照してください。

## Web NDL Authorities / NDLSH

追加の専門用語・件名候補は、国立国会図書館が作成・提供する国立国会図書館件名標目表（NDLSH）のTAB区切りデータから、明示された表記と読みだけを抽出・加工して生成しています。元のNDLSHデータは同梱しません。

https://id.ndl.go.jp/information/download/

この辞書は国立国会図書館が作成した典拠データを編集・加工したものであり、未加工のNDLデータではありません。利用条件は次を参照してください。

https://www.ndl.go.jp/data/data_service/quickguide

生成元と加工表示の詳細は [third_party/ndlsh/NOTICE.txt](third_party/ndlsh/NOTICE.txt) を参照してください。

## AJIMEE-Bench（評価専用）

かな漢字変換の評価に、azooKeyのAJIMEE-Bench（JWTD_v2/v1、固定コミット `401666c`）を使用します。京都大学の日本語Wikipedia入力誤りデータセット（v2）を元に構築されたデータで、Creative Commons Attribution-ShareAlike 3.0で公開されています。

https://github.com/azooKey/AJIMEE-Bench

https://creativecommons.org/licenses/by-sa/3.0/

入力のカタカナをひらがなへ変換して評価形式へ加工しました。評価にのみ使い、学習や調整には使いません。IME本体には同梱しません。詳細は [third_party/ajimee-bench/NOTICE.txt](third_party/ajimee-bench/NOTICE.txt) を参照してください。

## Wikipedia日本語版（評価専用）

独立評価セットとして、Wikipedia日本語版から無作為に選んだ記事の本文を固定スナップショットにして使用します。各文の記事名と版IDは [third_party/wikipedia-benchmark](third_party/wikipedia-benchmark) に記録しています。

本文はCreative Commons Attribution-ShareAlike 4.0で公開されており、著作者は各版の履歴に記載されたウィキペディアの執筆者です。

https://creativecommons.org/licenses/by-sa/4.0/

プレーンテキスト化、脚注以降の除外、文分割、UniDicによる読みの付与を行いました。評価にのみ使い、IME本体には同梱しません。詳細は [third_party/wikipedia-benchmark/NOTICE.txt](third_party/wikipedia-benchmark/NOTICE.txt) を参照してください。

## Wikidata

追加の日本語固有名詞候補は、Wikidataの日本語ラベルと「日本語での読み仮名」プロパティ（P1814）の両方が明示された項目から抽出した固定スナップショットを、精度優先で再選別して生成しています。生成時にAPIやネットワークへ接続しません。

Wikidataの構造化データは、Creative Commons CC0 1.0 Universal Public Domain Dedicationの下で利用できます。

https://creativecommons.org/publicdomain/zero/1.0/

固定スナップショット、選別条件、SHA-256の詳細は [third_party/wikidata/NOTICE.txt](third_party/wikidata/NOTICE.txt) を参照してください。

## LLM-jp-3-1.8B（第2段小型 Transformer リランカーの蒸留元教師モデル）

同梱の第2段小型 Transformer リランカー（`assets/commonime-transformer-reranker.bin`）は、国立情報学研究所 大規模言語モデル研究開発センター（LLM-jp）が公開している `llm-jp/llm-jp-3-1.8b` を教師モデルとしてオフライン蒸留し、独自の4層 int8 バイナリ形式（`CMTR v1`）へ書き出して生成しています。教師モデル本体はIMEに同梱しません。

https://huggingface.co/llm-jp/llm-jp-3-1.8b

Apache License, Version 2.0（https://www.apache.org/licenses/LICENSE-2.0）のもとで公開されています。

## トピック埋め込みモデル（`assets/commonime-topic-embeddings.bin`）

同梱の軽量トピック埋め込み（32次元 int8、26,000 語、`CMTE v1`）は、以下のオープンコーパスの共起統計（PPMI + SVD）から生成しています。元の本文は同梱しません。

- **Wikipedia 日本語版（2026-10-01）**: Creative Commons Attribution-ShareAlike 4.0（CC BY-SA 4.0）
- **SNOW T15 / T23（やさしい日本語コーパス）**: 長岡技術科学大学自然言語処理研究室、Creative Commons Attribution 4.0（CC BY 4.0）
- **青空文庫（パブリックドメイン作品）**: Public Domain
