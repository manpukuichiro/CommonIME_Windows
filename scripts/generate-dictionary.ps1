param(
    [string]$UniDicDirectory = (Join-Path $env:USERPROFILE 'Downloads\unidic-cwj-202512_full'),
    [string]$NdLshDictionary = (Join-Path $env:USERPROFILE 'OneDrive\固有名詞辞書\dist\ndlsh_readings.tsv.gz'),
    [string]$WikidataDictionary = ''
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$source = Join-Path $UniDicDirectory 'lex.csv'
$output = Join-Path $repositoryRoot 'assets\commonime-unidic.bin'
$generator = Join-Path $repositoryRoot 'tools\generate_unidic_dictionary.py'
if ([string]::IsNullOrWhiteSpace($WikidataDictionary)) {
    $WikidataDictionary = Join-Path $repositoryRoot 'third_party\wikidata\wikidata_proper_names.tsv.gz'
}

if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
    throw "UniDicのlex.csvが見つかりません: $source"
}
if (-not (Test-Path -LiteralPath $NdLshDictionary -PathType Leaf)) {
    throw "NDLSH軽量読み辞書が見つかりません: $NdLshDictionary"
}
if (-not (Test-Path -LiteralPath $WikidataDictionary -PathType Leaf)) {
    throw "Wikidata固有名詞読み辞書が見つかりません: $WikidataDictionary"
}

$extraArgs = @()
$tatoebaUnigrams = Join-Path $repositoryRoot 'build\lm-counts\tatoeba\1gram.tsv.gz'
$wikipediaUnigrams = Join-Path $repositoryRoot 'build\lm-counts\wikipedia\1gram.tsv.gz'
if (Test-Path -LiteralPath $tatoebaUnigrams -PathType Leaf) {
    $extraArgs += @('--corpus-counts', "${tatoebaUnigrams}:100")
}
if (Test-Path -LiteralPath $wikipediaUnigrams -PathType Leaf) {
    $extraArgs += @('--corpus-counts', "${wikipediaUnigrams}:1")
}

python $generator $source $output --ndlsh $NdLshDictionary --wikidata $WikidataDictionary @extraArgs
if ($LASTEXITCODE -ne 0) {
    throw "軽量辞書の生成に失敗しました。終了コード: $LASTEXITCODE"
}

Write-Host "CommonIME軽量辞書を生成しました: $output"
