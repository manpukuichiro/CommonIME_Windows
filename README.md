# CommonIME（日本語共通ライブ入力）for Windows

完全オフライン・単体 C++20 DLL（Windows Text Services Framework）で動作する、Windows 10 / 11 向け日本語 IME です。  
外部クラウド API や Python ランタイムは実行時に一切使わず、辞書・Kneser-Ney 言語モデル・小型ニューラル／Transformer リランカーをすべてローカル C++20 で推論します。

- **Android 版（Google Play）**: https://play.google.com/store/apps/details?id=com.manpukuichiro.commonime

---

## 主な特徴

- **完全オフライン・プライバシー重視**  
  入力内容は一切外部へ送信されません。ユーザー学習データ（`%LOCALAPPDATA%\CommonIME\learning.bin`）およびユーザー辞書はローカルのみに保存されます。
- **直前文脈変換**  
  同一行の確定済みテキストを参照して候補を評価します（例：「ギターを」の後は「弾く」、「辞書を」の後は「引く」を優先）。
- **2 段階ニューラル＋小型 Transformer リランカー**  
  - 辞書：UniDic + NDLSH + Wikidata（約 40.9 MB）
  - 言語モデル：Kneser-Ney 3-gram（約 82.0 MB、Wikipedia・Tatoeba・官公庁オープンデータ）
  - 第 1 段リランカー：線形（28 B）＋ 量子化ニューラルリランカー（約 101 KB）
  - 第 2 段リランカー：`llm-jp/llm-jp-3-1.8b`（Apache 2.0）からハードネガティブ再蒸留した 4 層 int8 小型 Transformer（約 3.16 MB）。AVX2+FMA SIMD・4 トークンバッチ推論・推論キャッシュで高速動作します。
- **快適な日常入力 UX**  
  ライブ変換、前方一致予測（固有名詞含む）、かな／ローマ字タイプミス補正、明示的選択のみのユーザー学習、F6〜F10 後変換、ATOK 基準のキー操作（[docs/ATOK_KEY_BINDINGS.md](docs/ATOK_KEY_BINDINGS.md)）に対応。
- **Fluent デザイン UI**  
  Direct2D / DirectWrite 製の候補ウィンドウ・モード表示・設定アプリ（[docs/SETTINGS.md](docs/SETTINGS.md)）。Windows のライト／ダーク／高コントラスト・Per-Monitor DPI に追従します。

---

## 変換精度（学習・調整に未使用のベンチマーク）

| ベンチマーク | Full Acc@1 | Space Acc@1 |
|---|---:|---:|
| **AJIMEE-Bench test（200件・長文完全一致）** | **60.00%** | 59.00% |
| **Tatoeba 日常文（先頭 200件）** | **85.00%** | **85.50%** |

---

## インストール

### 配布用 ZIP から入れる場合（開発環境不要）
1. Releases から `CommonIME-Windows-*.zip` をダウンロードし、任意のフォルダーへすべて展開します。
2. 展開したフォルダー内の **`install.cmd`** をダブルクリックし、UAC の確認で「はい」を押します。
3. 使用するアプリを再起動し、`Win + Space` で **日本語共通ライブ入力（CommonIME）** を選びます。  
   設定はスタートメニューの「CommonIME の設定」から開けます。

アンインストールは展開フォルダー内の **`uninstall.cmd`** をダブルクリックしてください。

### ソースからビルドして入れる場合
必要環境：Windows 10 / 11 (x64)、Visual Studio 2022 以降（C++ デスクトップ開発 + Windows 11 SDK）、PowerShell 7

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\install.ps1
```

ビルドと単体テストのみ実行する場合（辞書・モデルは `assets/` に同梱済み）：

```powershell
.\scripts\create-dev-certificate.ps1  # 初回のみ
.\scripts\build.ps1 -Configuration Release
```

配布用 ZIP の作成・アンインストール：

```powershell
.\scripts\package-release.ps1 -Configuration Release
.\scripts\uninstall-dev.ps1  # 管理者 PowerShell
```

---

## 構成

| コンポーネント | 役割 |
|---|---|
| `src/ConversionCore/` | OS 非依存の変換コア（`RomajiComposer` / `KanaKanjiConverter` / `ConversionSession` / `CandidateLearning` / `TransformerReranker` / `UserDictionary`） |
| `src/ImeTsf/` | Windows TSF 接続層・Direct2D 候補ウィンドウ・モード表示（x64 / Win32 DLL） |
| `src/SettingsApp/` | Fluent 設定アプリ（設定・ユーザー辞書・学習管理・ライセンス表示） |
| `src/CoreTests/` | 変換コア単体テストおよび評価サーバー |
| `assets/` | ビルド済み辞書・言語モデル・リランカーバイナリ |

---

## 開発者の他のアプリ

- **最近アプリ**: https://play.google.com/store/apps/details?id=com.manpukuichiro.recentapp  
  MRU アルゴリズムによる端末内アプリの並び替えを行うランチャーアプリです。
- **横書き青空文庫**:
  - Android 版（Google Play）: https://play.google.com/store/apps/details?id=com.manpukuichiro.aozorabunkoreader  
    CommonIME とほぼ共通の変換コアを使って、自動ルビ振り機能を実装しています。
  - ブラウザ版: https://manpukuichiro.github.io/aozora-yokogaki/  
    ※ 自動ルビ機能は本体には内蔵しておらず、下記のブラウザ拡張「日本語自動ルビ95」経由での対応となります。
- **日本語自動ルビ95（Firefox アドオン）**: https://addons.mozilla.org/ja/firefox/addon/%E6%97%A5%E6%9C%AC%E8%AA%9E%E8%87%AA%E5%8B%95%E3%83%AB%E3%83%9395/  
  Web ページ上の日本語に自動でルビを振る Firefox 拡張機能です（横書き青空文庫ブラウザ版でも利用できます）。

---

## ライセンス

ソースコードは **Apache License 2.0**（[LICENSE](LICENSE)）のもとで公開しています。  
同梱している辞書・言語モデル・蒸留モデルの出典とライセンスの詳細は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) および [NOTICE](NOTICE) をご覧ください。
