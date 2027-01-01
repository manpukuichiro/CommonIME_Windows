# 初回全文変換の組み合わせ評価補強

2026-09-30。先行する順位調査に基づき、言語モデルの補助データだけを小さく追加した。ニューラルモデル、1位保護ゲート、探索幅、表示候補数は変更しない。

## 実装

`tools/language_model_collocations.json` に6種類の意味グループを定義し、生成時にスロットの直積を2-gram/3-gramへ展開する。

- 処理と精度：変換・認識・測定など＋精度
- 品質の改善：精度・品質・効率など＋を＋上げる・高めるなど
- 出版物の内容：新聞・雑誌など＋の＋記事・社説など
- 文書の執筆：記事・論文・手紙など＋を＋書く・書き・書い
- 通信設備などの問題：通信・回線など＋障害・不具合
- 不具合の修復：障害・不具合・故障＋を＋直すなど

これは人手で作った限定的な意味関係であり、自動学習した統計や未知語全般を扱える意味モデルではない。全文の置換や読み固有の順位固定ではなく、完全一致した表層トークンの関係にだけ作用する。グループ外や未収録の活用形に自動一般化はしない。

各補助コストは-3500。既存値との小さい方を採用し、既存の強い関係を弱めない。単語頻度は変更しない。既存レコードの観測数は保持し、新規の補助レコードの観測数を0とする。展開総数は最大4096、コストは-4500〜0、2〜3スロットに制限する。モデル形式は2のままで、実行時の新しいコードや外部処理は不要。

今回の定義は106組。モデルの差分は新規94件、既存8件の補強、削除0件。残り4件は既存評価を維持した。容量は5,748,683→5,751,146バイト（+2,463バイト）。再生成は既存の `scripts/generate-language-model.ps1` を使用する。補助ファイルのSHA-256と人手由来である旨をモデルメタデータに記録する。

## 検証結果

ユーザー学習と先行確定文脈なし。同じ現行辞書・線形/ニューラルモデルで、言語モデルだけを交換して比較。

| 目標表記 | 変更前 | 変更後 |
|---|---:|---:|
| 変換精度 | 2位 | 1位 |
| 変換精度を上げる | 7位 | 1位 |
| 日本語の変換精度を上げる | 6位 | 1位 |
| 新聞の記事を書く | 2位 | 1位 |
| 通信障害を直す | 4位 | 1位 |
| 測定精度を上げる | 8位 | 1位 |
| 制度を変える | 1位 | 1位 |
| 生地を縫う | 1位 | 1位 |
| 生地を焼く | 1位 | 1位 |

前回の調査48例では、目標表記1位が28→41例、3位以内が37→45例。追加の16例では1位9→14例、3位以内14→16例。どちらも改善対象を含む人手の確認セットであり、独立した汎用精度の推定には使わない。64例内で目標順位の悪化はなかった。

既存の固定2,000フレーズ監査（`reachability-audit-v1`、通常候補24、ビーム32）では、Top 1は1583→1584例（79.15%→79.20%）、候補到達は1937例（96.85%）を維持。平均クエリ時間は10.06→9.92msだったが、各1回の測定なので高速化とは判断しない。この監査も言語モデルと同じTatoebaを出典とするため、外部ドメインへの汎化性能の証明ではない。

「精度が高い」は2位のまま、「不具合を直す」はひらがなの「不具合をなおす」が1位で漢字表記は2位のまま。未対応の関係や表記選択の限界は残る。

検証済み：生成器の4テスト、x64/Win32 Release全ビルド・CoreTests、両アーキテクチャの開発用署名。Windows SDKのアクセス制限による通常環境のビルド失敗後、許可された環境で再実行して成功した。インストールとIME経由の実入力確認は未実施。

## 再現資料

- [64例の前後順位と1位](initial-ranking-2026-09-30/collocations-comparison.tsv)
- [2,000例監査・変更前](initial-ranking-2026-09-30/collocations-before-audit.json)
- [2,000例監査・変更後](initial-ranking-2026-09-30/collocations-after-audit.json)
- 生成器テスト：`python tools/test_generate_language_model.py`
- ビルド・実辞書回帰：`powershell -File scripts/build.ps1 -Configuration Release`

監査コマンド（生成用fugashiをPYTHONPATHへ設定する）：

```powershell
$env:PYTHONPATH='build/python-packages'
python tools/evaluate_reachability.py build/jpn_sentences_detailed.tsv.bz2 <USERPROFILE>/Downloads/unidic-cwj-202512_full assets/commonime-unidic.bin assets/commonime-language-model.bin assets/commonime-reranker.bin artifacts/x64/Release/CoreTests.exe build/collocations-after-audit.json --candidate-limits 24 --neural-reranker assets/commonime-neural-reranker.bin
```

変更前バイナリはローカルの `build/lm-before-collocations.bin` に保存した。両監査JSONに使用モデルのSHA-256がある。
