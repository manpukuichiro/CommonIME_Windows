﻿param(
    [string]$DumpPath = (Join-Path $env:USERPROFILE 'Downloads\jawiki-20261001'),
    [string]$CorpusPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\jpn_sentences_detailed.tsv.bz2'),
    [string]$UniDicPath = (Join-Path $env:USERPROFILE 'Downloads\unidic-cwj-202512_full'),
    [double]$Mix = 0.5,
    [double]$UnigramMix = 0.2,
    [ValidateRange(100000, 8000000)]
    [int]$Budget = 3000000,
    [ValidateRange(50000, 1000000)]
    [int]$UnigramLimit = 350000,
    [ValidateRange(0, 200)]
    [int]$BowScalePercent = 85,
    [switch]$Legacy,
    [string]$PythonExecutable = 'python'
)

# Rebuilds assets\commonime-language-model.bin. The default is the Wikipedia +
# Tatoeba Kneser-Ney model described in docs\WIKIPEDIA_LANGUAGE_MODEL.md:
#   1. extract the pinned jawiki dump (skipped when build\wikipedia-corpus exists)
#   2. count Wikipedia, Tatoeba and Tatoeba + government training prose
#   3. estimate (word pairs: Wikipedia $Mix; word prior: Wikipedia $UnigramMix vs Tatoeba only)
# -Legacy runs the previous Tatoeba-only generator (generate-language-model-legacy.ps1).

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
if ($Legacy) {
    & (Join-Path $PSScriptRoot 'generate-language-model-legacy.ps1') -CorpusPath $CorpusPath -UniDicPath $UniDicPath -PythonExecutable $PythonExecutable
    return
}

$packagePath = Join-Path $repositoryRoot 'build\python-packages'
$tools = Join-Path $repositoryRoot 'tools'
$corpus = Join-Path $repositoryRoot 'build\wikipedia-corpus'
$counts = Join-Path $repositoryRoot 'build\lm-counts'
$output = Join-Path $repositoryRoot 'assets\commonime-language-model.bin'

foreach ($required in @($CorpusPath, (Join-Path $UniDicPath 'sys.dic'))) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "生成に必要なファイルがありません: $required"
    }
}
if (-not (Test-Path -LiteralPath (Join-Path $packagePath 'fugashi') -PathType Container)) {
    throw '生成用fugashiがありません。python -m pip install --target build\python-packages fugashi を実行してください。'
}

$oldPythonPath = $env:PYTHONPATH
try {
    $env:PYTHONPATH = "$packagePath;$tools"
    if (-not (Test-Path -LiteralPath (Join-Path $corpus 'manifest.json'))) {
        if (-not (Test-Path -LiteralPath (Join-Path $DumpPath 'dumpstatus.json'))) {
            throw "Wikipediaダンプがありません: $DumpPath（docs\WIKIPEDIA_LANGUAGE_MODEL.md の段階1を参照）"
        }
        & $PythonExecutable (Join-Path $tools 'prepare_wikipedia_corpus.py') --dump $DumpPath --output $corpus
        if ($LASTEXITCODE -ne 0) { throw 'Wikipediaコーパスの抽出に失敗しました。' }
    }
    $countJobs = @(
        @('wikipedia', $corpus, 'wikipedia'),
        @('tatoeba', $CorpusPath, 'tatoeba'),
        @('tatoeba-supplemental', $CorpusPath, 'tatoeba-supplemental')
    )
    foreach ($job in $countJobs) {
        $target = Join-Path $counts $job[2]
        if (-not (Test-Path -LiteralPath (Join-Path $target 'manifest.json'))) {
            & $PythonExecutable (Join-Path $tools 'count_language_model_ngrams.py') $job[0] $job[1] $target --unidic $UniDicPath
            if ($LASTEXITCODE -ne 0) { throw "$($job[0]) の集計に失敗しました。" }
        }
    }
    & $PythonExecutable (Join-Path $tools 'estimate_language_model.py') `
        (Join-Path $counts 'wikipedia') (Join-Path $counts 'tatoeba-supplemental') $output `
        --mix $Mix --unigram-mix $UnigramMix --unigram-second (Join-Path $counts 'tatoeba') `
        --budget $Budget --unigram-limit $UnigramLimit --backoff --bow-scale-percent $BowScalePercent
    if ($LASTEXITCODE -ne 0) { throw '言語モデルの推定に失敗しました。' }
} finally {
    $env:PYTHONPATH = $oldPythonPath
}
Write-Host "言語モデルを生成しました: $output"
