param(
    [string]$LegacyPath = (Join-Path $env:LOCALAPPDATA 'SelfIME\learning.bin'),
    [string]$DestinationPath = (Join-Path $env:LOCALAPPDATA 'CommonIME\learning.bin')
)

$ErrorActionPreference = 'Stop'

$currentDirectory = Split-Path -Parent $DestinationPath

if (Test-Path -LiteralPath $DestinationPath -PathType Leaf) {
    Write-Host "CommonIMEの学習データが既にあるため移行をスキップしました: $DestinationPath"
    return
}
if (-not (Test-Path -LiteralPath $LegacyPath -PathType Leaf)) {
    Write-Host '移行対象の旧SelfIME学習データはありません。'
    return
}

$data = [IO.File]::ReadAllBytes($LegacyPath)
$legacyMagic = [Text.Encoding]::ASCII.GetBytes('SILRN001')
$currentMagic = [Text.Encoding]::ASCII.GetBytes('CILRN001')
if ($data.Length -lt $legacyMagic.Length) {
    Write-Warning "旧SelfIME学習データが短すぎるため移行しません: $LegacyPath"
    return
}
for ($index = 0; $index -lt $legacyMagic.Length; $index++) {
    if ($data[$index] -ne $legacyMagic[$index]) {
        Write-Warning "旧SelfIME学習データの形式を確認できないため移行しません: $LegacyPath"
        return
    }
}

[Array]::Copy($currentMagic, 0, $data, 0, $currentMagic.Length)
New-Item -ItemType Directory -Force -Path $currentDirectory | Out-Null
$temporaryPath = "$DestinationPath.tmp.$PID"
try {
    [IO.File]::WriteAllBytes($temporaryPath, $data)
    Move-Item -LiteralPath $temporaryPath -Destination $DestinationPath
} finally {
    if (Test-Path -LiteralPath $temporaryPath -PathType Leaf) {
        Remove-Item -LiteralPath $temporaryPath -Force
    }
}

Write-Host "旧SelfIME学習データをCommonIMEへコピーしました: $DestinationPath"
