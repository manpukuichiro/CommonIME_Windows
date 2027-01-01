param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug'
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'
if (-not (Test-Path -LiteralPath $thumbprintPath)) {
    throw '開発用証明書がありません。先に scripts\create-dev-certificate.ps1 を実行してください。'
}

$thumbprint = (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
$certificate = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert |
    Where-Object Thumbprint -EQ $thumbprint |
    Select-Object -First 1
if (-not $certificate -or -not $certificate.HasPrivateKey) {
    throw "秘密鍵を持つ開発用証明書が見つかりません: $thumbprint"
}

$signTool = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe'
if (-not (Test-Path -LiteralPath $signTool)) {
    throw "SignToolが見つかりません: $signTool"
}

$targets = @(
    (Join-Path $repositoryRoot "artifacts\x64\$Configuration\CommonImeSettings.exe"),
    (Join-Path $repositoryRoot "artifacts\Win32\$Configuration\CommonImeSettings.exe"),
    (Join-Path $repositoryRoot "artifacts\x64\$Configuration\CommonIme.dll"),
    (Join-Path $repositoryRoot "artifacts\Win32\$Configuration\CommonIme.dll"),
    (Join-Path $repositoryRoot "artifacts\x64\$Configuration\RegistrationTool.exe"),
    (Join-Path $repositoryRoot "artifacts\Win32\$Configuration\RegistrationTool.exe")
)

foreach ($target in $targets) {
    if (-not (Test-Path -LiteralPath $target)) {
        throw "署名対象がありません: $target"
    }
    & $signTool sign /fd SHA256 /sha1 $thumbprint /s My $target
    if ($LASTEXITCODE -ne 0) {
        throw "署名に失敗しました: $target"
    }
}

Write-Host "CommonIME $Configuration の開発用署名が完了しました。"
