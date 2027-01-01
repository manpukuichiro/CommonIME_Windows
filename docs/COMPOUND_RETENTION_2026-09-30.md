# 用例に基づく複合語の保持と分離評価

2026-09-30。前回の人手補助データに続く変更。今回は既存Tatoeba内の実際の用例から、全体の頻度順上限で脱落した普通名詞同士の関係を拾い直した。外部コーパスの新規取得や、遠距離の目的語・動詞、活用形の統合はまだ行っていない。

## 方法

`generate_language_model.py` は従来のモデル生成に加え、隣接する「名詞・普通名詞」の組み合わせを集計する。助詞、句読点、固有名詞などを飛ばしてつながない。1文内で何度現れても証拠は1文とし、NFKC正規化後の同一文も重複計上しない。

2種類以上の文で観測され、既存2-gramにない組み合わせだけを対象とする。既存と同じスムージング・条件付き確率のスコアを算出し、負の値（優先する関係）のものを、結び付きの強さ×文数（最大10）の順で保持する。新しい定額ボーナスは加えず、既存の単語頻度・関係スコア・人手補助を変更しない。

追加上限は `--compound-limit`（既定2048、許容0〜4096）。0で無効化できる。`--compound-report` で語の組み合わせ、観測回数、異なる文数、採用スコアを出力する。モデル形式・実行時コード・探索幅・1位保護ゲートは変更しない。

全248,830文では74組を追加。2-gramは120,021→120,095件、容量は5,751,146→5,752,712バイト（+1,566バイト）。既存レコードの変更・削除はない。

## 同梱モデルの比較

先行確定文脈・ユーザー学習なし、同じ辞書と線形/ニューラルモデルを使用し、言語モデルだけを変更した。

| 評価 | 変更前 | 変更後 |
|---|---:|---:|
| 追加対象74語の目標表記1位 | 50 | 63 |
| 同3位以内 | 62 | 69 |
| 同候補内に存在 | 71 | 72 |
| 一般2,000フレーズの目標表記1位 | 1577 | 1577 |
| 同3位以内 | 1842 | 1842 |
| 同候補内に存在 | 1934 | 1934 |

74語では18語の目標順位が改善、悪化0語。一般2,000例は目標順位の改善・悪化とも0件。74語は追加対象から作った確認セットなので、汎用精度の推定には使わない。一般2,000例も生成元と同じコーパスであり、下記の分離評価とは別物。

| 表記 | 変更前 | 変更後 |
|---|---:|---:|
| 雨天決行 | 4位 | 1位 |
| 音信不通 | 4位 | 1位 |
| 馬術競技 | 2位 | 1位 |
| 騒音公害 | 3位 | 1位 |
| 難易度 | 3位 | 1位 |
| 静止画 | 候補なし | 16位 |

「黒ごま」と「黒胡麻」のような許容表記差も完全一致では順位差として数える。「静止画」「風物詩」などは引き続き上位に届かない。

## 生成文と評価文の分離

正規化済み本文に固定ソルト付きSHA-256を適用して、生成用223,528文と評価用25,294文に分割した。同一正規化文の重複は除外した。評価用の文は、比較する両言語モデルの単語・n-gram集計へ入れていない。

通常上限120,000では、生成文数の減少により通常2-gramの全件が収まり、補助保持の対象は0件、前後モデルは同一だった。そこで保持方式を検証する追加条件として、両モデルの2-gram上限を生成文数と同じ約9割の108,000へそろえた。この容量制約条件では334組が追加される。以下はこの条件の結果であり、そのまま同梱モデルの効果とは解釈しない。

| 分離評価 | 変更前 | 変更後 |
|---|---:|---:|
| 評価文から固定抽出した一般5,000フレーズの1位 | 4096 | 4096 |
| 同3位以内 | 4657 | 4657 |
| 同候補到達 | 4861 | 4861 |
| 追加関係を含む評価文から抽出した63例の1位 | 39 | 50 |
| 同3位以内 | 51 | 57 |
| 同候補到達 | 60 | 60 |

63例は、評価文中に追加対象の連続語がある箇所から「その2語」と「直前最大2語を含む範囲」を取り、読み3〜24文字で重複排除したもの。実際の文由来だが文全体ではなく、意図的に追加関係を含めた評価であり、代表的な精度指標ではない。

この63例では16例の目標順位が改善、1例が悪化。「本棚に英和辞典」は4位→1位、「ために資格取得」は2位→1位。一方「都道」という短い断片は2位→6位となった。一般5,000例は目標順位の変化なし。改善だけでなく、この副作用も評価資料に残した。評価結果を見た後の係数調整・例外登録はしていない。

分離したのは今回比較する言語モデルの生成文だけ。既存辞書やニューラルモデルまで完全に未見にした実験ではなく、近似文や共有フレーズも排除していない。新しい分野の未知文全般に強くなったという証明ではない。

## 再現

生成用fugashiを `PYTHONPATH=build/python-packages` に設定する。通常の再生成は既存の `scripts/generate-language-model.ps1` でよい。

```powershell
$env:PYTHONPATH='build/python-packages'
python tools/evaluate_compound_retention.py split build/jpn_sentences_detailed.tsv.bz2 build/compound-evaluation
python tools/generate_language_model.py build/compound-evaluation/train.tsv <USERPROFILE>/Downloads/unidic-cwj-202512_full build/compound-evaluation/baseline-scaled.bin --compound-limit 0 --bigram-limit 108000
python tools/generate_language_model.py build/compound-evaluation/train.tsv <USERPROFILE>/Downloads/unidic-cwj-202512_full build/compound-evaluation/retained-scaled.bin --bigram-limit 108000 --compound-report build/compound-evaluation/retained-scaled-pairs.json
python tools/evaluate_compound_retention.py evaluate build/compound-evaluation/heldout.tsv <USERPROFILE>/Downloads/unidic-cwj-202512_full assets/commonime-unidic.bin assets/commonime-reranker.bin assets/commonime-neural-reranker.bin artifacts/x64/Release/CoreTests.exe build/compound-evaluation/baseline-scaled.bin build/compound-evaluation/retained-scaled.bin build/compound-evaluation/heldout-comparison.json --samples 5000
```

保存した入力を測る場合は `--cases docs/compound-retention-2026-09-30/heldout-focused-cases.tsv` を指定する。一般2,000例は全コーパスと変更前後の同梱モデルで、74語は `compound-cases.tsv` を使う。モデルと入力のSHA-256は比較JSONへ記録される。

資料：

- [追加74組の根拠とスコア](compound-retention-2026-09-30/full-pairs.json)
- [74語の比較](compound-retention-2026-09-30/focused-comparison.json)
- [一般2,000例](compound-retention-2026-09-30/full-comparison.json)
- [分割条件と文数](compound-retention-2026-09-30/split.json)
- [分離した一般5,000例](compound-retention-2026-09-30/heldout-comparison.json)
- [分離した対象63例](compound-retention-2026-09-30/heldout-focused-comparison.json)

生成・分割処理の7テスト、x64/Win32 Releaseビルドと全CoreTests、開発用署名が成功した。新しい実辞書回帰には「雨天決行」「音信不通」「難易度」の初回1位を追加。インストールとIME経由の実入力確認はこの変更の検証範囲に含めない。

## インストール後の追加確認

2026-09-30、利用者の依頼によりバージョン `A70B7495254373D0` をインストール。x64/x86の登録・署名を検証し、登録先DLLとビルド済みDLLのSHA-256一致を確認した。

`tools/test_installed_input.cpp ranking` を両アーキテクチャで実行し、専用RichEditへSendInputでローマ字入力、Space変換、Enter確定を行った。ユーザー設定のコピーと分離した学習フォルダを使い、普段の学習データは使っていない。

- 「変換精度を上げる」「新聞の記事を書く」「雨天決行」「音信不通」は最初のSpaceで目標表記となり、確定まで成功。
- **「難易度」は実入力では2位。** `Convert` 単体では1位だが、`Suggest` の既存入力補正が「難易」を先頭へ出す。Spaceをもう一度押して「難易度」を選択・確定できることを確認。この既存補正との競合は未修正であり、コアの1位結果を実入力の1位結果とは扱わない。
- テストプロセスが上記バージョンのx64/x86 DLLを実際に読み込んだことも確認した。

これは自動キー入力によるWindows TSF経由の動作確認であり、各種アプリや物理キーボードでの網羅的な互換性検証ではない。
