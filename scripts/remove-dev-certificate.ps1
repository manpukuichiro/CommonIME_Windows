$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'
if (-not (Test-Path -LiteralPath $thumbprintPath)) {
    Write-Host 'CommonIME開発用証明書の記録はありません。'
    return
}

$thumbprint = (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
foreach ($store in @('Cert:\CurrentUser\My', 'Cert:\CurrentUser\Root', 'Cert:\CurrentUser\TrustedPublisher')) {
    Get-ChildItem $store | Where-Object Thumbprint -EQ $thumbprint | Remove-Item -Force
}
Write-Host "CommonIME開発用証明書を現在のユーザーから削除しました: $thumbprint"
