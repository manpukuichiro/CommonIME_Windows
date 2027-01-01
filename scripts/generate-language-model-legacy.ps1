param(
    [string]$CorpusPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\jpn_sentences_detailed.tsv.bz2'),
    [string]$UniDicPath = (Join-Path $env:USERPROFILE 'Downloads\unidic-cwj-202512_full'),
    [string[]]$SupplementalCorpusPath = @(
        (Join-Path (Split-Path -Parent $PSScriptRoot) 'third_party\supplemental-corpus\sentences.jsonl'),
        (Join-Path (Split-Path -Parent $PSScriptRoot) 'third_party\daily-corpus\sentences.jsonl')
    ),
    [ValidateRange(0, 16384)]
    [int]$PhraseLimit = 0,
    [ValidateRange(0, 8192)]
    [int]$SupplementalAssociationLimit = 2048,
    [switch]$MixSupplementalUnigrams,
    [string]$PythonExecutable = 'python'
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$packagePath = Join-Path $repositoryRoot 'build\python-packages'
$generator = Join-Path $repositoryRoot 'tools\generate_language_model.py'
$output = Join-Path $repositoryRoot 'assets\commonime-language-model.bin'
$metadata = Join-Path $repositoryRoot 'assets\commonime-language-model.json'

if (-not (Test-Path -LiteralPath $CorpusPath -PathType Leaf)) {
    throw "Tatoeba日本語コーパスがありません: $CorpusPath"
}
if (-not (Test-Path -LiteralPath (Join-Path $UniDicPath 'sys.dic') -PathType Leaf)) {
    throw "UniDicが見つかりません: $UniDicPath"
}
$supplementalPaths = @($SupplementalCorpusPath | Where-Object { $_ })
foreach ($path in $supplementalPaths) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "追加用例スナップショットがありません: $path"
    }
}
if (-not (Test-Path -LiteralPath (Join-Path $packagePath 'fugashi') -PathType Container)) {
    throw '生成用fugashiがありません。python -m pip install --target build\python-packages fugashi を実行してください。'
}

$oldPythonPath = $env:PYTHONPATH
try {
    $env:PYTHONPATH = $packagePath
    $generatorArguments = @($generator, $CorpusPath, $UniDicPath, $output, '--metadata', $metadata,
        '--phrase-limit', $PhraseLimit)
    if ($supplementalPaths.Count -gt 0) {
        foreach ($path in $supplementalPaths) {
            $generatorArguments += @('--supplemental-corpus', $path)
        }
        $generatorArguments += @('--supplemental-association-limit', $SupplementalAssociationLimit)
        if (-not $MixSupplementalUnigrams) {
            $generatorArguments += '--preserve-primary-unigrams'
        }
    }
    & $PythonExecutable @generatorArguments
    if ($LASTEXITCODE -ne 0) {
        throw '言語モデルの生成に失敗しました。'
    }
} finally {
    $env:PYTHONPATH = $oldPythonPath
}
