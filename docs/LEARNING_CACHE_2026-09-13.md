# 学習順位の反映と読み込み削減

## 変更

- 入力開始時に学習スナップショットを取得し、候補を8件へ絞る前に学習順位を反映する。
- 変換・予測開始時にも更新し、文節ごとの並べ替えと学習有無の判定はメモリ内で行う。
- 他アプリが保存中なら取得を待たず前回のスナップショットを使う。読み込み失敗でも前回の内容を維持し、次の開始時に再取得する。
- 変更しなかった前文節も後続文節の学習文脈に使う。前文節自体は学習しない。句読点で文脈を区切る。
- 文脈に合う既存の解析結果を、無関係な文脈なし学習で上書きしない。
- 保存形式3と旧形式1・2の読み込み、保存時の他アプリとの学習統合を維持する。

## 検証

x64 / Win32 Release の全CoreTests、IME DLLのビルド、開発用署名が成功。

追加した検証：別インスタンスからの更新、更新までの順位安定、Spaceでのプレビュー維持、ファイルがなくてもキャッシュで順位反映、削除後の更新、破損時のスナップショット維持。

実辞書・モデルで「ぎたーをひく」「じしょをひく」「しゃしんをとる」「びょうきをなおす」「ほんをよむ」「えきにいく」の6例を検証。後続文節の2位候補だけを選択して保存し、新しい学習インスタンスから読み直すと全6例で1位になった。前文節と文脈なしの学習件数は増えない。任意の2位候補を使う動作試験であり、自然文の正解率評価ではない。

## 並べ替え処理の測定

`tools/measure_learning_cache.cpp`で生成した学習1,000件・候補24件を使用。実ユーザーの学習ファイルは使用しない。

ウォームアップ10回後に500回ずつ、実行順を交互に切り替えて測定したx64 Releaseの中央値：

| 処理 | 中央値 |
|---|---:|
| 毎回読み込み＋並べ替え（Reorder） | 490.2 μs |
| キャッシュで並べ替え（ReorderCached） | 14.4 μs |

これは同じビルド内の処理方式の比較であり、旧版と新版のIME全体の比較ではない。キャッシュ方式にも入力・変換開始時の取得コストがある。辞書検索、画面表示、打鍵、確定時の保存は含まない。入力応答全体の高速化率とは解釈できない。

再実行：`scripts/build.ps1 -Configuration Release`を実行後、Visual Studioのx64 Native Tools Command Promptでリポジトリを開き、次を実行する。

```bat
cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /Isrc\ConversionCore tools\measure_learning_cache.cpp artifacts\x64\Release\ConversionCore.lib /Febuild\measure_learning_cache.exe /Fobuild\measure_learning_cache.obj /link /LTCG user32.lib
build\measure_learning_cache.exe
```

## インストールとWindows入力確認（2026-09-13追記）

`install.ps1 -Configuration Release -SkipBuild`で更新版をインストールした。
登録先は`C:\Program Files\CommonIME\versions\B94074BE1E8A0C19\x64|x86\CommonIme.dll`。
両方ともビルド成果物とのSHA-256一致、署名Validを確認し、`verify-dev-install.ps1`で登録・ユーザー入力方式・既存学習データの形式確認が成功した。

`tools/test_installed_input.cpp`の確認用RichEditウィンドウで、インストールされたTSFプロファイルをそのスレッドに適用し、Windowsの`SendInput`で実際のキーイベントを送った。送信前に確認用ウィンドウと入力欄のフォーカスを確認し、外れた場合は中断する。

x64 / Win32それぞれで次が成功した：

- `KYOU` → 未確定の「きょう」
- Space・Enter → 「今日」の確定
- 再入力して2番目の「京」を選択・確定 → 学習
- 再入力して最初のSpace・Enter → 「京」の確定
- 確認用アプリのプロセスを終了し、新規起動後も最初のSpace・Enterで「京」
- `AKA`・Backspace → 「あ」、Escapeで取消 → 空欄
- プロセス内で読み込まれたCommonIme.dllのパスが上記インストール先と一致

成功した学習テストは各プロセスの`LOCALAPPDATA`を専用テストフォルダーへ向けて実施した。物理キーボードの手操作やメモ帳・ブラウザー等の個別アプリの互換性確認ではなく、インストール済みDLLとWindows入力欄を通る自動キー入力試験である。

ログ：`build/installed-input-x64.log`、`build/installed-input-x64-restart.log`、`build/installed-input-x86-first.out`、`build/installed-input-x86-replay.out`。

確認用アプリは、各アーキテクチャのVisual Studio Native Tools Command Promptで以下をビルドする（出力名は適宜変更）。32ビット版はWindowsによるインストーラー誤判定を防ぐため、通常権限の実行マニフェストを埋め込む。

```bat
cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /DUNICODE /D_UNICODE tools\test_installed_input.cpp /Febuild\test_installed_input.exe /Fobuild\test_installed_input.obj /link /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" user32.lib ole32.lib uuid.lib
```

初回は空のテスト専用`LOCALAPPDATA`で起動し、同じフォルダーを指定して`--replay`付きで再起動する。普段の学習先で実行しないこと。試験後はそのプロセスの元の入力プロファイルを復元し、確認用ウィンドウを閉じる。

## リモート既存変更との統合後の再検証

プッシュ時にリモートの先行4コミット（末尾`8f895f1`）を検出したため、最初の変更`34399df`とマージした。既存の入力補正・遅延予測・候補クリック対応と、文脈付き候補の優先ルールを維持した。学習処理の重複箇所は統合し、読み込み失敗時のスナップショット保持と文節処理のキャッシュ利用を残した。

統合後もx64 / Win32 Releaseの全CoreTestsと開発用署名が成功。最終インストール先は`C:\Program Files\CommonIME\versions\FEB18BBFAAC7B46F\x64|x86\CommonIme.dll`で、両方のビルド成果物とのSHA-256一致と署名を確認した。

前記のWindowsキー入力テストも両アーキテクチャで再実行し、入力・変換・学習・プロセス再起動後の順位維持・Backspace・取消がすべて成功した。ログは`build/merge-learning-validation.log`と`build/merged-input-{x64,x86}-{first,replay}.out`。上記490.2 / 14.4 μsは統合前の測定値であり、統合後の性能測定値ではない。
