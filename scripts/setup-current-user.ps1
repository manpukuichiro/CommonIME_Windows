$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$certificatePath = Join-Path $repositoryRoot 'build\CommonIME-Development.cer'
$thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'
if (-not (Test-Path -LiteralPath $certificatePath) -or -not (Test-Path -LiteralPath $thumbprintPath)) {
    throw 'CommonIME開発用の公開証明書がありません。先にビルド担当者がcreate-dev-certificate.ps1を実行する必要があります。'
}

$expectedThumbprint = (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
foreach ($store in @('Cert:\CurrentUser\Root', 'Cert:\CurrentUser\TrustedPublisher')) {
    $existing = Get-ChildItem $store | Where-Object Thumbprint -EQ $expectedThumbprint | Select-Object -First 1
    if (-not $existing) {
        Import-Certificate -FilePath $certificatePath -CertStoreLocation $store | Out-Null
    }
}

$clsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$registeredDlls = @(
    (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)',
    (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
) | Where-Object { $_ }
if ($registeredDlls.Count -ne 2) {
    throw 'CommonIMEのx64/Win32 DLLがマシンへ登録されていません。先に管理者としてinstall-dev.ps1を実行してください。'
}
foreach ($registeredDll in $registeredDlls) {
    $signature = Get-AuthenticodeSignature -FilePath $registeredDll
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Thumbprint -ne $expectedThumbprint) {
        throw "CommonIME DLLの署名を現在のユーザーで検証できません: $registeredDll ($($signature.Status))"
    }
}

& (Join-Path $PSScriptRoot 'migrate-legacy-user-data.ps1')
& (Join-Path $PSScriptRoot 'enable-current-user.ps1')
Write-Host "CommonIMEの公開証明書を現在のユーザーで信頼し、入力方式へ追加しました: $expectedThumbprint"
