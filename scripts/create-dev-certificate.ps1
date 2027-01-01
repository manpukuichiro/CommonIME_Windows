$ErrorActionPreference = 'Stop'
$subject = 'CN=CommonIME Development'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$buildDirectory = Join-Path $repositoryRoot 'build'
$certificatePath = Join-Path $buildDirectory 'CommonIME-Development.cer'
$thumbprintPath = Join-Path $buildDirectory 'commonime-dev-cert-thumbprint.txt'
New-Item -ItemType Directory -Force -Path $buildDirectory | Out-Null

$certificate = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert |
    Where-Object { $_.Subject -eq $subject -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date).AddDays(30) } |
    Sort-Object NotAfter -Descending |
    Select-Object -First 1

if (-not $certificate) {
    $certificate = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $subject `
        -FriendlyName 'CommonIME Development Code Signing' `
        -CertStoreLocation Cert:\CurrentUser\My `
        -HashAlgorithm SHA256 `
        -KeyAlgorithm RSA `
        -KeyLength 3072 `
        -KeyExportPolicy NonExportable `
        -NotAfter (Get-Date).AddYears(5)
}

Export-Certificate -Cert $certificate -FilePath $certificatePath -Force | Out-Null
[IO.File]::WriteAllText($thumbprintPath, $certificate.Thumbprint, [Text.UTF8Encoding]::new($false))
Write-Host "CommonIME開発用コード署名証明書を作成しました: $($certificate.Thumbprint)"
Write-Host '公開証明書の信頼登録はsetup-current-user.ps1で行います。'
