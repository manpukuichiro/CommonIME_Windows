param(
    [string]$Output = '',
    [ValidateSet('dev', 'test', 'all')]
    [string]$Split = 'all',
    [string]$Label = '',
    [int]$Workers = 4,
    [string]$Compare = ''
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$evaluator = Join-Path $repositoryRoot 'tools\evaluate_conversion_benchmark.py'
$server = Join-Path $repositoryRoot 'artifacts\x64\Release\CoreTests.exe'

if (-not (Test-Path -LiteralPath $server -PathType Leaf)) {
    throw '評価用サーバーがありません。先に scripts\build.ps1 -Configuration Release を実行してください。'
}
if (-not $Output) {
    $Output = Join-Path $repositoryRoot ('build\benchmark\' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
}

$cases = @(
    (Join-Path $repositoryRoot 'third_party\ajimee-bench\cases.jsonl'),
    (Join-Path $repositoryRoot 'third_party\wikipedia-benchmark\cases.jsonl')
)
$arguments = @($evaluator, 'run', '--output', $Output, '--split', $Split, '--label', $Label,
    '--workers', $Workers, '--server', $server)
foreach ($path in $cases) {
    $arguments += @('--cases', $path)
}
python @arguments
if ($LASTEXITCODE -ne 0) {
    throw 'ベンチマーク評価に失敗しました。'
}

if ($Compare) {
    python $evaluator compare (Join-Path $Compare 'results.jsonl') (Join-Path $Output 'results.jsonl') `
        --output (Join-Path $Output 'comparison.json')
    if ($LASTEXITCODE -ne 0) {
        throw 'ベンチマーク比較に失敗しました。'
    }
}

Write-Host "ベンチマーク評価が完了しました: $Output"
