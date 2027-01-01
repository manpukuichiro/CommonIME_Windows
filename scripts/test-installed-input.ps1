param(
    [ValidateSet('punctuation', 'assembled', 'ranking', 'daily', 'supplemental')]
    [string[]]$Modes = @('punctuation', 'assembled', 'ranking', 'daily', 'supplemental'),
    [ValidateSet('x64', 'x86')]
    [string[]]$Architectures = @('x64', 'x86'),
    [switch]$SkipCompile
)

# インストール済みのCommonIMEへ実際のキー入力を送って確認します。
# 各モードは隔離した LOCALAPPDATA で実行し、実際の学習・設定ファイルが
# 変わっていないことを最後に検証します。実行中はキーボードとマウスに触れないでください。

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$outputRoot = Join-Path $repositoryRoot 'build\installed-input'
$source = Join-Path $repositoryRoot 'tools\test_installed_input.cpp'
$settingsSource = Join-Path $repositoryRoot 'src\ConversionCore\UserSettings.cpp'

function Get-TestPath([string]$architecture) {
    Join-Path $outputRoot "test_installed_input_$architecture.exe"
}

if (-not $SkipCompile) {
    $vswherePath = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $visualStudioPath = & $vswherePath -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $visualStudioPath) {
        throw 'C++ビルドツールを含むVisual Studioが見つかりません。'
    }
    foreach ($architecture in $Architectures) {
        $objectDirectory = Join-Path $outputRoot "obj-$architecture"
        New-Item -ItemType Directory -Path $objectDirectory -Force | Out-Null
        $vcvars = Join-Path $visualStudioPath ("VC\Auxiliary\Build\vcvars{0}.bat" -f ($architecture -eq 'x64' ? '64' : '32'))
        $compile = "`"$vcvars`" >nul && cl /nologo /O2 /MT /EHsc /std:c++20 /utf-8 /DUNICODE /D_UNICODE " +
            "`"$source`" `"$settingsSource`" /Fe`"$(Get-TestPath $architecture)`" /Fo`"$objectDirectory\\`" " +
            "/link /MANIFEST:EMBED /MANIFESTUAC:`"level='asInvoker' uiAccess='false'`" user32.lib ole32.lib uuid.lib"
        # vcvars prints harmless vswhere noise; show the output only on failure.
        $compileOutput = cmd /c $compile 2>&1
        if ($LASTEXITCODE -ne 0) {
            $compileOutput | Write-Host
            throw "$architecture のテストプログラムのビルドに失敗しました。"
        }
    }
}

$originalLocalAppData = $env:LOCALAPPDATA
$originalFiles = @('learning.bin', 'settings.bin') | ForEach-Object {
    $path = Join-Path $originalLocalAppData "CommonIME\$_"
    if (Test-Path -LiteralPath $path) {
        [pscustomobject]@{ Path = $path; SHA256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
    }
}
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$failed = @()
try {
    foreach ($architecture in $Architectures) {
        foreach ($mode in $Modes) {
            $testProfile = Join-Path $outputRoot "$stamp-$architecture-$mode"
            New-Item -ItemType Directory -Path (Join-Path $testProfile 'CommonIME') -Force | Out-Null
            Set-Content -LiteralPath (Join-Path $testProfile 'test-profile.marker') -Value 'CommonIME isolated input test'
            $log = "$testProfile.log"
            $env:LOCALAPPDATA = $testProfile
            try {
                & (Get-TestPath $architecture) $mode *> $log
                $exitCode = $LASTEXITCODE
            } finally {
                $env:LOCALAPPDATA = $originalLocalAppData
            }
            $text = Get-Content -LiteralPath $log -Raw
            $loaded = [regex]::Match($text, 'loaded=(.+)').Groups[1].Value.Trim()
            if ($exitCode -eq 0) {
                Write-Host "PASS $architecture $mode ($loaded)"
            } else {
                Write-Host "FAIL $architecture $mode（ログ: $log）"
                Get-Content -LiteralPath $log | Select-Object -Last 5 | ForEach-Object { Write-Host "  $_" }
                $failed += "$architecture $mode"
            }
        }
    }
} finally {
    $env:LOCALAPPDATA = $originalLocalAppData
    foreach ($file in $originalFiles) {
        if ((Get-FileHash -LiteralPath $file.Path -Algorithm SHA256).Hash -ne $file.SHA256) {
            throw "実際のユーザーデータがテスト中に変更されました: $($file.Path)"
        }
    }
}

if ($failed) {
    throw "実入力テストに失敗しました: $($failed -join ', ')"
}
Write-Host "インストール済みCommonIMEの実入力テストが完了しました。実際の学習・設定ファイルは変更されていません。ログ: $outputRoot"
