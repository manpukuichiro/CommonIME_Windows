# 追加用例による初回全文変換の改善

2026-10-18。推奨した「コーパスの拡充と複合語・短い句の評価」の第一段階として、説明文の用例を取り込み、既存の頻度評価を保護する方式を同梱モデルに採用した。追加分野の別文書で改善したが、以前調べた複合漢字154例の順位は変わらなかった。広い分野の複合語問題を解決したという結果ではない。

## 採用した処理

- デジタル庁デザインシステムと2025年版中小企業白書の説明文を抽出。出典とPDL 1.0の条件は [追加コーパス](SUPPLEMENTAL_CORPUS.md) に記録。
- 固定スナップショットは1,938文。文書単位で学習55文書・1,668文と評価15文書・270文に分け、学習側のうち長さ条件を満たす1,665文、43,270語を利用した。評価側はモデルの統計に含めない。
- 従来の単語25,775件のスコアをすべて維持する。追加資料の頻度で「昨日」等の日常語の事前評価を計算し直さない。新しく観測された353単語は追加する。
- 従来の2-gram、3-gramを削除・弱化しない。追加資料の異なる正規化済み2文以上で直接観測した組み合わせのうち、従来より強い関係だけを各次数最大2,048件追加・強化する。
- 新規3-gramは、実行時に置き換える末尾2語のバックオフ評価より強い場合だけ追加する。弱い3-gramが既存の強い2-gramを隠すことを防ぐ。
- 追加する関係のスコアは従来と同じ条件付き確率・平滑化・上限で計算する。特定の誤変換を直す置換表や、人手の語句加点は今回追加していない。

最終モデルは形式2、5,839,536バイト。従来より86,824バイト増えた。単語26,128件、2-gram 121,685件、3-gram 121,715件を収録する。2-gramは458件強化＋1,590件追加、3-gramは408件強化＋1,640件追加。実バイナリの保持条件を [model-invariants.json](supplemental-lm-2026-10-18/model-invariants.json) で監査した。この保持条件だけで最終順位の後退がなくなるわけではない。

IME実行時のネット接続、Python、外部プロセスは不要。辞書・線形リランカー・ニューラルリランカーは変更していない。

## 初回変換での比較

同じ4,523例を、学習ファイルを使わず、各条件で比較した。`--initial-server`はコアの `Convert → Suggest → 先頭8件のpreview → BeginFromPreview → ActiveCandidates` を通す。ユーザー学習、ローマ字のタイプミス補正、設定によるカタカナ昇格は含めない。初回Space候補を調べるためのコア監査であり、Windows TSFを経由した実入力や、入力文字ごとの全更新を再現した試験ではない。特にTop 3等は既定UIの表示順そのものを表す値ではない。

| 評価対象 | 件数 | 従来Top 1 | 採用版Top 1 | 従来Top 3 | 採用版Top 3 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 一般文の回帰確認 | 2,000 | 1,573 (78.65%) | 1,573 (78.65%) | 1,839 | 1,840 |
| 以前の複合語調査例 | 154 | 130 | 130 | 145 | 145 |
| 追加分野の短い句 | 1,706 | 1,317 (77.20%) | 1,411 (82.71%) | 1,512 | 1,568 |
| 追加分野の文断片 | 663 | 255 (38.46%) | 313 (47.21%) | 334 | 387 |

短い句はTop 1へ98例改善、4例後退。文断片は62例改善、4例後退。最初の24件への正解到達は、句1,621→1,634、文断片372→420だった。最初の24件とは返却リストの先頭24位置であり、内部の候補構造枠の数とは異なる。

改善例（追加分野の別文書由来）：

| 読みから期待する表記 | 従来の1位 | 正解順位の変化 |
| --- | --- | ---: |
| 適度な注意喚起 | 適度な注意歓喜 | 5→1 |
| ユーザーが選択 | ユーザーが洗濯 | 2→1 |
| ページの冒頭に | ページの暴騰に | 2→1 |
| コントラスト比 | コントラスト日 | 6→1 |

一般2,000例はTop 1合計が同じでも、内容は全件維持ではない。「反映して」が2→1となった一方、断片「して昨日」は1→2になり、1位が「して機能」に変わった。全順位では2例改善・4例後退。「意思表示」「原因究明」「再発防止」「学習効果」などを含む従来の154例には、採用版で順位改善がなかった。

`Convert`単独のTop 1は、一般1,577→1,577、対象154例131→131、追加句1,320→1,413、文断片256→313。初回候補の経路とは結果が少し違うため、両者を分けて記録した。

## 比較して採用しなかった設定

| 設定 | 一般Top 1 / 2,000 | 追加句Top 1 / 1,706 | 文断片Top 1 / 663 |
| --- | ---: | ---: | ---: |
| 従来 | 1,573 | 1,317 | 255 |
| 4〜5語の句評価のみ | 1,573 | 1,317 | 255 |
| 追加用例を全体へ混ぜて再計算 | 1,570 | 1,436 | 325 |
| 上記＋4〜5語の句評価 | 1,570 | 1,436 | 325 |
| 単語頻度だけ従来値を保持 | 1,569 | 1,418 | 315 |
| **単語頻度と既存関係を保持（採用版）** | **1,573** | **1,411** | **313** |

すべて初回変換。単純に全体を再計算する方式は追加分野で最も改善したが、「昨日→機能」「成功しよう→成功使用」等、一般側の後退が多かった。単語頻度の保持だけでも不十分で、関係統計の保持を加えた方式を採用した。追加分野での最大値を狙うより、一般側の後退を減らす判断である。

4〜5語の句評価は、普通名詞同士または名詞＋名詞的接尾辞を含む文脈から4,096件を保持する試作。形式3の第4テーブルとして保存し、最長一致の句関連スコアで末尾トークンの3-gram/2-gramを置き換える。同じ末尾遷移に二重加点しない。最大16,384件、キー512バイト、旧形式2との互換と破損データの検査を実装した。

しかし今回の4,523例では、句評価の追加による正解順位・先頭表記の変化は両コーパス条件とも0件だった。モデルが無視されているのではなく、既に1位の「誕生日のプレゼント」等のスコアは変化する。学習時の「自転／車」と実行時の「自転車」のような分割差も一致を妨げる。これは完全な句クラス言語モデルではなく、長い表層文脈による最初の試作である。

句評価は処理時間も増えるため、**既定の生成は `PhraseLimit=0`、同梱モデルは形式2**とした。形式3は比較実験用にのみ残す。次に句評価を進めるなら、単純に語数を伸ばす前に学習時と探索時の単位を合わせ、順位を動かせる証拠があるか調べる必要がある。

## 評価の範囲と測定条件

- 一般2,000例は既存Tatoebaから従来と同じsaltで抽出した回帰集合。基準LM自体の学習元なので、未知文に対する精度ではない。154例も既に調査した診断集合。
- 追加分野は15文書・270文を学習から除外。短い句はうち269文から既存抽出器で作った2〜6語・読み24文字以内の1,706件。663文断片は句読点で区切った読み3〜80文字を使い、未知語を黙って削除しない。
- 文書は未学習でも、個別の句や似た説明は学習側にあり得る。短い句同士は同じ原文から重複して切り出すので、1,706件が独立した1,706文を意味するわけではない。
- 一般側の後退を見て方式を変更した開発評価であり、未参照の最終試験ではない。ニューラルリランカー等も据え置きで、IME全体の完全な未学習データ評価とは区別する。
- データの大部分はUI・アクセシビリティ説明。中小企業白書は9節の取得成功部分だけで、業務文章全体への効果は未確認。
- 正解表記との完全一致で採点。「取組／取り組み」など許容できる表記差も誤りに数える。上記の改善数すべてが明白な誤変換の修正ではない。
- x64 Releaseのサーバー呼出し平均は、初回の一般で22.9→23.7 ms、文断片で55.3→55.9 ms。IPC、初回読込、他の処理との競合を含む参考値であり、厳密な速度差やTSFの応答時間を示さない。句評価を有効にした比較では、Convertの一般平均11.2→12.8 ms、文断片28.3→34.1 msだった。

集計と入力ハッシュは [summary.json](supplemental-lm-2026-10-18/summary.json)、全順位変化は [rank-deltas.json](supplemental-lm-2026-10-18/rank-deltas.json) に保存。`case_index`は共通評価TSVをgeneral→targeted→heldout-phrases→heldout-sentencesの順に連結した0始まりの位置。各ケースの表記・順位・時間を含む全出力はローカルの `build/phrase-evaluation/*comparison.json` に保存した。

## 検証と再現

最終モデルを生成スクリプトから再生成し、比較した候補のSHA-256と一致した。x64・Win32のReleaseビルド、両アーキテクチャのCoreTests、既存の開発用署名を完了。生成・抽出・評価ツールのPythonテスト23件も成功した。形式3の試作モデルでも両CoreTestsが通ることを別途確認した。

最終ビルドの長文性能回帰テスト（3回のwarm変換合計）はx64 60 ms、Win32 68 ms。これはテスト中の固定入力の値で、任意の長文や全UI操作の速度を保証しない。以下のインストール確認は、この比較を終えた後、利用者の追加依頼で実施した。

### インストールとIME経由の実入力確認

2026-10-18、検証済みReleaseを `install.ps1 -Configuration Release -SkipBuild` で更新した。登録先は `C:\Program Files\CommonIME\versions\ACBFB5B19F26F2A4\x64|x86\CommonIme.dll`。両DLLの署名、現在ユーザーの入力方式、学習データ形式、ビルド済みDLLとのSHA-256一致を検証した。インストール中の言語一覧の更新待ち警告は、新しい検証プロセスで入力方式一覧を確認したところ解消していた。

`tools/test_installed_input.cpp supplemental` をx64・x86それぞれ新規プロセスで実行。専用RichEditへWindowsの `SendInput` でローマ字を送り、インストール済みTSFプロファイルで未確定の読み→最初のSpace変換→Enter確定を確認した。300 ms待って遅延候補更新も通し、実際に読み込んだDLLが上記登録先であることを検証した。

両アーキテクチャで次の8例がすべて初回1位・確定に成功した。

- 適度な注意喚起
- ユーザーが選択
- ページの冒頭に
- コントラスト比
- 変換精度を上げる
- 新聞の記事を書く
- 雨天決行
- 音信不通

かな単位のBackspaceとEscapeによる取消も成功。実際のユーザー設定をコピーし、学習ファイルは空の専用 `LOCALAPPDATA` に分離した。普段の `settings.bin` と `learning.bin` のハッシュが試験前後で一致した。キー送信は確認用ウィンドウと入力欄のフォーカスを毎回検査し、外れた場合は停止する。試験後は元の入力プロファイルを復元して確認用ウィンドウを閉じた。

これは登録済みIMEとWindows入力欄を通る自動キー入力確認であり、物理キーボードの手操作や全アプリの互換性確認ではない。記録：[x64ログ](supplemental-lm-2026-10-18/installed-input-x64.log)、[x86ログ](supplemental-lm-2026-10-18/installed-input-x86.log)、[登録・成果物の照合](supplemental-lm-2026-10-18/install-verification.json)。

同じ試験を再実行する際は、各アーキテクチャのNative Tools環境で `tools/test_installed_input.cpp` と `src/ConversionCore/UserSettings.cpp` をリンクする。`LOCALAPPDATA`を新しいテスト用ディレクトリに向け、その直下に `test-profile.marker` を作る。必要なら実設定だけを `CommonIME/settings.bin` へコピーし、普段の学習データはコピーしない。`supplemental` モードはマーカーがない場合に停止する。

```powershell
# fugashiとUniDicは生成時だけ必要。追加用例は同梱JSONLを読み、ネット接続しない。
.\scripts\generate-language-model.ps1
.\scripts\build.ps1 -Configuration Release

# Pythonのテスト用一時ディレクトリも作業領域に置く。
New-Item -ItemType Directory -Force build\phrase-evaluation\tmp | Out-Null
$env:TMP = (Resolve-Path build\phrase-evaluation\tmp).Path
$env:TEMP = $env:TMP
python -m unittest discover -s tools -p 'test_*language_model.py'
python -m unittest discover -s tools -p 'test_prepare_supplemental_corpus.py'
python -m unittest discover -s tools -p 'test_evaluate_phrase_models.py'
```

任意のPython配置では生成スクリプトの `-PythonExecutable` を指定する。`PYTHONPATH`には `build/python-packages` のfugashiを使用。比較集合の再作成と測定例：

```powershell
$env:PYTHONPATH = 'build/python-packages'
$unidicPath = '<USERPROFILE>\Downloads\unidic-cwj-202512_full'
python tools/evaluate_phrase_models.py prepare build/phrase-evaluation `
  --unidic $unidicPath --corpus build/jpn_sentences_detailed.tsv.bz2 `
  --targets docs/unidic-comparison-2026-10-10/summary.tsv `
  --supplemental third_party/supplemental-corpus/sentences.jsonl

# baseline.binは変更前のassetを保存するか、追加資料なしで別のパスへ再生成する。
python tools/evaluate_phrase_models.py evaluate `
  --server artifacts/x64/Release/CoreTests.exe `
  --dictionary assets/commonime-unidic.bin `
  --linear assets/commonime-reranker.bin --neural assets/commonime-neural-reranker.bin `
  --model baseline=build/phrase-evaluation/baseline.bin `
  --model adopted=assets/commonime-language-model.bin `
  --cases general=build/phrase-evaluation/general.tsv `
  --cases targeted=build/phrase-evaluation/targeted.tsv `
  --cases heldout-phrases=build/phrase-evaluation/heldout-phrases.tsv `
  --cases heldout-sentences=build/phrase-evaluation/heldout-sentences.tsv `
  --mode convert --mode initial --output build/phrase-evaluation/recheck.json
```

採用版のPython直接指定は `--supplemental-corpus third_party/supplemental-corpus/sentences.jsonl --preserve-primary-unigrams --supplemental-association-limit 2048 --phrase-limit 0`。追加資料・句評価のどちらも指定しない従来のCLIは、元モデルとバイナリが一致することを確認した。

| 対象 | SHA-256 |
| --- | --- |
| 変更前モデル | `49B856562DF152D934D5BCCB613D2CA970992B373803F3C00A48A845213CAA02` |
| 採用モデル | `72F4B854666B6F9C7B2FD2C02A851026A3F1580786850312FD8CF77293A4AB9B` |
| 追加用例JSONL | `8AC6445E1DE47434737E4AB0CF6364EF233CACED8E6EE07CE291938B2722B66E` |

固定Tatoebaコーパスのハッシュは[モデルの生成情報](../assets/commonime-language-model.json)の `primary_corpus_sha256`、辞書、リランカー、比較サーバー、各評価TSVのハッシュは集計JSONを参照。
