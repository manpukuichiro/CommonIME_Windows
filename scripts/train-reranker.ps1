param(
    [string]$CorpusPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\jpn_sentences_detailed.tsv.bz2'),
    [string]$UniDicPath = (Join-Path $env:USERPROFILE 'Downloads\unidic-cwj-202512_full'),
    [ValidateRange(100, 20000)]
    [int]$MaxSamples = 4000,
    [switch]$Neutral
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$packagePath = Join-Path $repositoryRoot 'build\python-packages'
$trainer = Join-Path $repositoryRoot 'tools\train_reranker.py'
$dictionary = Join-Path $repositoryRoot 'assets\commonime-unidic.bin'
$languageModel = Join-Path $repositoryRoot 'assets\commonime-language-model.bin'
$server = Join-Path $repositoryRoot 'artifacts\x64\Debug\CoreTests.exe'
$output = Join-Path $repositoryRoot 'assets\commonime-reranker.bin'
$metadata = Join-Path $repositoryRoot 'assets\commonime-reranker.json'

$arguments = @($trainer)
if ($Neutral) {
    $arguments += @($output, '--metadata', $metadata, '--neutral')
} else {
    foreach ($required in @($CorpusPath, (Join-Path $UniDicPath 'sys.dic'), $dictionary, $languageModel, $server)) {
        if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
            throw "学習に必要なファイルがありません: $required"
        }
    }
    if (-not (Test-Path -LiteralPath (Join-Path $packagePath 'fugashi') -PathType Container)) {
        throw '生成用fugashiがありません。python -m pip install --target build\python-packages fugashi を実行してください。'
    }
    $arguments += @(
        $CorpusPath, $UniDicPath, $dictionary, $languageModel, $server, $output,
        '--metadata', $metadata, '--max-samples', $MaxSamples
    )
}

$oldPythonPath = $env:PYTHONPATH
try {
    $env:PYTHONPATH = $packagePath
    python @arguments
    if ($LASTEXITCODE -ne 0) {
        throw '線形リランカーの学習に失敗しました。'
    }
} finally {
    $env:PYTHONPATH = $oldPythonPath
}
