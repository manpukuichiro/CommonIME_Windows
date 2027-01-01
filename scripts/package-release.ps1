param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',

    [string]$OutputDirectory = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dist'),

    [switch]$SkipZip
)

$ErrorActionPreference = 'Stop'

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$portableDir = Join-Path $PSScriptRoot 'portable'
$certPath = Join-Path $repositoryRoot 'build\CommonIME-Development.cer'
$thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'

$filesX64 = @(
    (Join-Path $repositoryRoot "artifacts\x64\$Configuration\CommonIme.dll"),
    (Join-Path $repositoryRoot "artifacts\x64\$Configuration\CommonImeSettings.exe"),
    (Join-Path $repositoryRoot "artifacts\x64\$Configuration\RegistrationTool.exe")
)
$filesX86 = @(
    (Join-Path $repositoryRoot "artifacts\Win32\$Configuration\CommonIme.dll"),
    (Join-Path $repositoryRoot "artifacts\Win32\$Configuration\CommonImeSettings.exe"),
    (Join-Path $repositoryRoot "artifacts\Win32\$Configuration\RegistrationTool.exe")
)

foreach ($required in ($filesX64 + $filesX86 + @($certPath, $thumbprintPath))) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "パッケージ化に必要なファイルがありません: $required`n先に scripts\build.ps1 -Configuration $Configuration を実行してください。"
    }
}

$expectedThumbprint = (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
foreach ($bin in ($filesX64 + $filesX86)) {
    $sig = Get-AuthenticodeSignature -FilePath $bin
    $pinnedOk = $sig.SignerCertificate -and
        $sig.SignerCertificate.Thumbprint -eq $expectedThumbprint -and
        $sig.Status -ne 'NotSigned' -and
        $sig.Status -ne 'HashMismatch'
    if ($sig.Status -ne 'Valid' -and -not $pinnedOk) {
        throw "署名が有効でないバイナリがあります: $bin ($($sig.Status))"
    }
}

$fingerprintInput = (Get-FileHash -LiteralPath $filesX64[0] -Algorithm SHA256).Hash +
    (Get-FileHash -LiteralPath $filesX64[1] -Algorithm SHA256).Hash
$hasher = [Security.Cryptography.SHA256]::Create()
try {
    $fingerprint = ([BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($fingerprintInput)))).Replace('-', '').Substring(0, 16)
} finally {
    $hasher.Dispose()
}

$packageName = "CommonIME-Windows-$fingerprint"
$stageDir = Join-Path $OutputDirectory $packageName
$zipPath = Join-Path $OutputDirectory "$packageName.zip"

if (Test-Path -LiteralPath $stageDir) {
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path `
    (Join-Path $stageDir 'x64'),
    (Join-Path $stageDir 'x86'),
    (Join-Path $stageDir 'cert'),
    (Join-Path $stageDir 'scripts') | Out-Null

foreach ($f in $filesX64) { Copy-Item -LiteralPath $f -Destination (Join-Path $stageDir 'x64') -Force }
foreach ($f in $filesX86) { Copy-Item -LiteralPath $f -Destination (Join-Path $stageDir 'x86') -Force }
Copy-Item -LiteralPath $certPath -Destination (Join-Path $stageDir 'cert\CommonIME-Development.cer') -Force
[IO.File]::WriteAllText((Join-Path $stageDir 'cert\thumbprint.txt'), "$expectedThumbprint`r`n", [Text.Encoding]::ASCII)

Copy-Item -LiteralPath (Join-Path $portableDir 'install.cmd') -Destination (Join-Path $stageDir 'install.cmd') -Force
Copy-Item -LiteralPath (Join-Path $portableDir 'uninstall.cmd') -Destination (Join-Path $stageDir 'uninstall.cmd') -Force

# Ensure single UTF-8 BOM for Windows PowerShell 5.1 compatibility
$utf8Bom = New-Object Text.UTF8Encoding($true)
foreach ($psName in @('install-portable.ps1', 'uninstall-portable.ps1')) {
    $content = [IO.File]::ReadAllText((Join-Path $portableDir $psName), [Text.Encoding]::UTF8).TrimStart([char]0xFEFF)
    [IO.File]::WriteAllText((Join-Path $stageDir "scripts\$psName"), $content, $utf8Bom)
}

$readme = @"
CommonIME for Windows 配布パッケージ ($packageName)
=====================================================

Visual Studio・Windows SDK・PowerShell 7 などの開発環境なしで、
Windows 10 / Windows 11 (x64) へそのままインストールできます。

■ インストール手順
1. この ZIP ファイルを任意のフォルダーへすべて展開してください。
   （※ ZIP を開いたまま実行せず、必ず展開してから実行してください）
2. 展開したフォルダー内の「install.cmd」をダブルクリックします。
3. Windows のユーザーアカウント制御（UAC）が表示されたら「はい」を押します。
4. 完了メッセージが出たら何かキーを押して閉じます。
5. 起動中のアプリを再起動し、Win + Space で「CommonIME」を選んでください。
   設定画面はスタートメニューの「CommonIME の設定」から開けます。

■ アンインストール手順
「uninstall.cmd」をダブルクリックし、UAC の確認で「はい」を押してください。

■ 補足
- 実行ファイルは開発用証明書（公開証明書のみ同梱・秘密鍵は非同梱）で署名済みです。
- インストール時にローカルマシンの信頼済みストアへ公開証明書を登録し、
  アンインストール時に自動で削除します。
"@
[IO.File]::WriteAllText((Join-Path $stageDir 'README.txt'), $readme, $utf8Bom)

Write-Host "配布フォルダーを作成しました: $stageDir"

if (-not $SkipZip) {
    if (Test-Path -LiteralPath $zipPath) {
        Remove-Item -LiteralPath $zipPath -Force
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory(
        $stageDir,
        $zipPath,
        [IO.Compression.CompressionLevel]::Optimal,
        $true
    )
    $sizeMb = [Math]::Round((Get-Item -LiteralPath $zipPath).Length / 1MB, 2)
    Write-Host "配布 ZIP を作成しました: $zipPath ($sizeMb MB)"
}
