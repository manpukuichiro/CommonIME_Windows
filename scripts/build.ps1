param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug'
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$solutionPath = Join-Path $repositoryRoot 'CommonIme.sln'
$dictionaryPath = Join-Path $repositoryRoot 'assets\commonime-unidic.bin'
$languageModelPath = Join-Path $repositoryRoot 'assets\commonime-language-model.bin'
$rerankerPath = Join-Path $repositoryRoot 'assets\commonime-reranker.bin'
$neuralRerankerPath = Join-Path $repositoryRoot 'assets\commonime-neural-reranker.bin'
$vswherePath = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'

if (-not (Test-Path -LiteralPath $dictionaryPath -PathType Leaf)) {
    throw '軽量辞書がありません。先に scripts\generate-dictionary.ps1 を実行してください。'
}
if (-not (Test-Path -LiteralPath $languageModelPath -PathType Leaf)) {
    throw '言語モデルがありません。先に scripts\generate-language-model.ps1 を実行してください。'
}
if (-not (Test-Path -LiteralPath $rerankerPath -PathType Leaf)) {
    throw '線形リランカーがありません。先に scripts\train-reranker.ps1 -Neutral を実行してください。'
}
if (-not (Test-Path -LiteralPath $neuralRerankerPath -PathType Leaf)) {
    throw 'ニューラルリランカーがありません。先に scripts\train-neural-reranker-prototype.ps1 を実行してください。'
}

if (-not (Test-Path -LiteralPath $vswherePath)) {
    throw "Visual Studio Installer の vswhere.exe が見つかりません: $vswherePath"
}

$visualStudioPath = & $vswherePath -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $visualStudioPath) {
    throw 'C++ビルドツールを含むVisual Studioが見つかりません。'
}

$msbuildPath = Join-Path $visualStudioPath 'MSBuild\Current\Bin\MSBuild.exe'
if (-not (Test-Path -LiteralPath $msbuildPath)) {
    throw "MSBuildが見つかりません: $msbuildPath"
}

foreach ($platform in @('x64', 'Win32')) {
    & $msbuildPath $solutionPath /m /t:Build /p:Configuration=$Configuration /p:Platform=$platform /v:minimal
    if ($LASTEXITCODE -ne 0) {
        throw "$platform $Configuration のビルドに失敗しました。"
    }
}

foreach ($platform in @('x64', 'Win32')) {
    $testPath = Join-Path $repositoryRoot "artifacts\$platform\$Configuration\CoreTests.exe"
    & $testPath $dictionaryPath $languageModelPath $rerankerPath $neuralRerankerPath
    if ($LASTEXITCODE -ne 0) {
        throw "$platform の単体テストに失敗しました。"
    }
}

$thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'
if (Test-Path -LiteralPath $thumbprintPath) {
    & (Join-Path $PSScriptRoot 'sign-dev.ps1') -Configuration $Configuration
    if ($LASTEXITCODE -ne 0) {
        throw '開発用コード署名に失敗しました。'
    }
}

Write-Host "CommonIME $Configuration のx64/Win32ビルドとテストが完了しました。"
