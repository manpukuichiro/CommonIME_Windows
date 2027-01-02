# CommonIME（日本語共通ライブ入力）for Windows

[日本語](#日本語) | [English](#english)

---

## 日本語

完全オフライン・単体 C++20 DLL（Windows Text Services Framework）で動作する、Windows 10 / 11 向け日本語 IME です。  
外部クラウド API や Python ランタイムは一切使わず、辞書・Kneser-Ney 言語モデル・小型ニューラル／蒸留 Transformer リランカーをすべてローカルで推論します。

- **Android 版（Google Play）**: https://play.google.com/store/apps/details?id=com.manpukuichiro.commonime

### 主な特徴

- **完全オフライン・プライバシー重視**: 入力内容や学習データを外部へ一切送信しません（テレメトリ・広告なし）。
- **直前文脈＋トピック埋め込み＋2 段階リランカー**: 同一行の確定済み文脈や文内トピックを参照し、UniDic + NDLSH + Wikidata 辞書、Kneser-Ney 3-gram 言語モデル、32 次元 int8 トピック埋め込み（2 パス補正）、量子化ニューラルおよび 4 層 int8 小型 Transformer（`llm-jp/llm-jp-3-1.8b` から蒸留・AVX2+FMA 対応）で高精度かつ高速に変換します。
- **快適な入力 UX**: ライブ変換、前方一致予測・次語予測、かな／ローマ字タイプミス補正、ユーザー辞書・学習データ管理、ATOK 基準のキー操作（[docs/ATOK_KEY_BINDINGS.md](docs/ATOK_KEY_BINDINGS.md)）に対応。
- **Fluent UI・英語 UI 対応**: Direct2D / DirectWrite 製の候補ウィンドウ・設定アプリ（[docs/SETTINGS.md](docs/SETTINGS.md)）。Windows のライト／ダーク／高コントラストに追従し、**UI 言語は Windows の表示言語に自動追従するほか、設定画面の「表示言語」から日本語／English へいつでも手動切替できます**。

### 変換精度（評価外ベンチマーク）

| ベンチマーク | Full Acc@1 | Space Acc@1 |
|---|---:|---:|
| **AJIMEE-Bench test（200件・長文完全一致）** | **60.50%** | **61.00%** |
| **Tatoeba 日常文（先頭 200件）** | **85.50%** | **85.50%** |

- 実機ライブ変換（学習オフ）での [IME精度測定（ime-benchmark-system）](https://capitata-dev.github.io/ime-benchmark-system/) 計測結果（2027年1月）：**AJIMEE `61.5%`**（MinCER `0.051`）、**JA-CTX `46.0%`**（[結果に関する注意事項](https://capitata-dev.github.io/ime-benchmark-system/#note)）。

### インストール

- **配布用 ZIP（開発環境不要）**: Releases から `CommonIME-Windows-*.zip` を展開し、`install.cmd` を実行後、`Win + Space` で **日本語共通ライブ入力（CommonIME）** を選択します（アンインストールは `uninstall.cmd`）。
- **ソースからビルド**: Windows 10 / 11 (x64)、Visual Studio 2022 以降（C++ デスクトップ開発 + Windows 11 SDK）、PowerShell 7 が必要です。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
```

### 開発者の他のアプリ

- **最近アプリ**: https://play.google.com/store/apps/details?id=com.manpukuichiro.recentapp  
  MRU アルゴリズムによる端末内アプリの並び替えを行うランチャーアプリです。
- **横書き青空文庫**:
  - Android 版: https://play.google.com/store/apps/details?id=com.manpukuichiro.aozorabunkoreader （CommonIME とほぼ共通のコアで自動ルビを実装）
  - ブラウザ版: https://manpukuichiro.github.io/aozora-yokogaki/ （自動ルビは下記の拡張経由で対応）
- **日本語自動ルビ95（Chrome / Firefox 拡張機能）**:
  - Chrome ウェブストア: https://chromewebstore.google.com/detail/%E6%97%A5%E6%9C%AC%E8%AA%9E%E8%87%AA%E5%8B%95%E3%83%AB%E3%83%9395/ambclhhhoboaikfdeieaaefookahhmkh
  - Firefox Add-ons: https://addons.mozilla.org/ja/firefox/addon/%E6%97%A5%E6%9C%AC%E8%AA%9E%E8%87%AA%E5%8B%95%E3%83%AB%E3%83%9395/  
  Web ページ上の日本語に自動でルビを振る拡張機能です（JLPT レベル別フィルタ対応）。

### ライセンス

ソースコードは **Apache License 2.0**（[LICENSE](LICENSE)）です。同梱データ・モデルの出典とライセンスは [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) および [NOTICE](NOTICE) をご覧ください。

---

## English

A 100% offline Japanese IME for Windows 10 / 11 built as a standalone C++20 Windows Text Services Framework (TSF) DLL.  
No cloud APIs or Python runtime are used at runtime — the dictionary, Kneser-Ney language model, neural reranker, and distilled Transformer reranker all run locally in C++20.

- **Android version (Google Play)**: https://play.google.com/store/apps/details?id=com.manpukuichiro.commonime

### Key Features

- **100% Offline & Private**: Typed text, conversion history, and learning data are never sent over the network (zero telemetry, zero ads).
- **Context-Aware Topic & 2-Stage Reranking**: Uses preceding committed text and sentence-level topics together with UniDic + NDLSH + Wikidata dictionaries, a Kneser-Ney 3-gram LM, 32-dim int8 2-pass topic embeddings, a quantized neural reranker, and an AVX2+FMA accelerated 4-layer int8 Transformer distilled from `llm-jp/llm-jp-3-1.8b`.
- **Smooth Input Experience**: Supports live conversion, prefix & next-word prediction, kana/romaji typo correction, user dictionary & learning backup/restore, and ATOK-style key bindings ([docs/ATOK_KEY_BINDINGS.md](docs/ATOK_KEY_BINDINGS.md)).
- **Fluent UI & English UI Support**: Direct2D / DirectWrite candidate window and Settings app ([docs/SETTINGS.md](docs/SETTINGS.md)) following Windows Light / Dark / High Contrast themes. **The UI (Settings, User Dictionary, taskbar menu, and candidate badges/hints) automatically follows your Windows display language and can also be manually switched between Auto / Japanese / English in Settings.**

### Benchmarks (Held-Out Evaluation)

| Benchmark | Full Acc@1 | Space Acc@1 |
|---|---:|---:|
| **AJIMEE-Bench test (200 long sentences, exact match)** | **60.50%** | **61.00%** |
| **Tatoeba Japanese (first 200 sentences)** | **85.50%** | **85.50%** |

- Live conversion (learning off) measured via [IME Benchmark system](https://capitata-dev.github.io/ime-benchmark-system/) (Jan 2027): **AJIMEE `61.5%`** (MinCER `0.051`), **JA-CTX `46.0%`** ([Notes on results](https://capitata-dev.github.io/ime-benchmark-system/#note)).

### Installation

- **Prebuilt ZIP (no build tools required)**: Download and extract `CommonIME-Windows-*.zip` from Releases, run `install.cmd`, then press `Win + Space` to select **CommonIME** (run `uninstall.cmd` to remove).
- **Build from source**: Requires Windows 10 / 11 (x64), Visual Studio 2022+ (Desktop development with C++ & Windows 11 SDK), and PowerShell 7.

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
```

### Other Apps by the Developer

- **Recent Apps**: https://play.google.com/store/apps/details?id=com.manpukuichiro.recentapp  
  An Android launcher that orders installed apps using an MRU (Most Recently Used) algorithm.
- **Horizontal Aozora Bunko Reader**:
  - Android: https://play.google.com/store/apps/details?id=com.manpukuichiro.aozorabunkoreader (implements automatic furigana/ruby using nearly the same core engine as CommonIME)
  - Web version: https://manpukuichiro.github.io/aozora-yokogaki/ (automatic ruby is supported via the browser add-on below)
- **Japanese Auto Ruby 95 (Chrome / Firefox Extension)**:
  - Chrome Web Store: https://chromewebstore.google.com/detail/%E6%97%A5%E6%9C%AC%E8%AA%9E%E8%87%AA%E5%8B%95%E3%83%AB%E3%83%9395/ambclhhhoboaikfdeieaaefookahhmkh
  - Firefox Add-ons: https://addons.mozilla.org/ja/firefox/addon/%E6%97%A5%E6%9C%AC%E8%AA%9E%E8%87%AA%E5%8B%95%E3%83%AB%E3%83%9395/  
  A browser extension that automatically adds furigana/ruby to Japanese text on web pages (with JLPT level filtering).

### License

Source code is licensed under **Apache License 2.0** ([LICENSE](LICENSE)).  
See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [NOTICE](NOTICE) for bundled dictionary, language model, and distilled model attributions.
