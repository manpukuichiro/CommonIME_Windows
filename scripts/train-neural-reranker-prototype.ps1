param(
    [string]$CorpusPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\jpn_sentences_detailed.tsv.bz2'),
    [string]$UniDicPath = (Join-Path $env:USERPROFILE 'Downloads\unidic-cwj-202512_full'),
    [ValidateRange(100, 20000)]
    [int]$MaxSamples = 20000,
    [ValidateRange(1, 8)]
    [int]$Workers = 4,
    [ValidateRange(1, 48)]
    [int]$TrainingBeamWidth = 40,
    [ValidateRange(0, 20000)]
    [int]$HardSamplePool = 0,
    [string]$HardSampleSalt = 'neural-hard-negative-v1',
    [ValidateRange(1, 48)]
    [int]$HardMiningBeamWidth = 32,
    [ValidateRange(0, 20000)]
    [int]$AuditExclusionSamples = 2000,
    [string]$AuditSampleSalt = 'reachability-audit-v1',
    [ValidateRange(1, 256)]
    [int]$Epochs = 40,
    [ValidateRange(4, 256)]
    [int]$HiddenSize = 32,
    [ValidateRange(0, 16)]
    [int]$ContextContrastWeight = 0,
    [ValidateRange(0.00001, 0.1)]
    [double]$LearningRate = 0.003,
    [string]$InitialPrototype = '',
    [string]$TrainingPython = 'python',
    [switch]$ReusePreparedData
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$packagePath = Join-Path $repositoryRoot 'build\python-packages'
$preparer = Join-Path $repositoryRoot 'tools\prepare_neural_reranker_data.py'
$trainer = Join-Path $repositoryRoot 'tools\train_neural_reranker.py'
$exporter = Join-Path $repositoryRoot 'tools\export_neural_reranker.py'
$gateCalibrator = Join-Path $repositoryRoot 'tools\calibrate_neural_reranker_gate.py'
$regressions = Join-Path $repositoryRoot 'tools\neural_reranker_regressions.json'
$dictionary = Join-Path $repositoryRoot 'assets\commonime-unidic.bin'
$languageModel = Join-Path $repositoryRoot 'assets\commonime-language-model.bin'
$server = Join-Path $repositoryRoot 'artifacts\x64\Debug\CoreTests.exe'
$linearModel = Join-Path $repositoryRoot 'assets\commonime-reranker.bin'
$preparedData = Join-Path $repositoryRoot 'build\neural-reranker-examples.jsonl'
$preparedMetadata = Join-Path $repositoryRoot 'build\neural-reranker-examples.json'
$output = Join-Path $repositoryRoot 'assets\commonime-neural-reranker-prototype.npz'
$metadata = Join-Path $repositoryRoot 'assets\commonime-neural-reranker-prototype.json'
$runtimeOutput = Join-Path $repositoryRoot 'assets\commonime-neural-reranker.bin'
$runtimeMetadata = Join-Path $repositoryRoot 'assets\commonime-neural-reranker.json'
$gateConfig = Join-Path $repositoryRoot 'assets\commonime-neural-reranker-gate.json'

foreach ($required in @($CorpusPath, (Join-Path $UniDicPath 'sys.dic'), $dictionary, $languageModel, $server, $linearModel, $regressions)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "試作に必要なファイルがありません: $required"
    }
}
if (-not (Test-Path -LiteralPath (Join-Path $packagePath 'fugashi') -PathType Container)) {
    throw 'データ生成用fugashiがありません。python -m pip install --target build\python-packages fugashi を実行してください。'
}

if (-not $ReusePreparedData) {
    $oldPythonPath = $env:PYTHONPATH
    try {
        $env:PYTHONPATH = $packagePath
        python $preparer $CorpusPath $UniDicPath $dictionary $languageModel $server $preparedData `
            --metadata $preparedMetadata --max-samples $MaxSamples --workers $Workers `
            --beam-width $TrainingBeamWidth --hard-samples $HardSamplePool `
            --hard-sample-salt $HardSampleSalt `
            --runtime-beam-width $HardMiningBeamWidth `
            --audit-exclusion-samples $AuditExclusionSamples `
            --audit-sample-salt $AuditSampleSalt `
            --linear-model $linearModel --neural-model $runtimeOutput
        if ($LASTEXITCODE -ne 0) {
            throw 'ニューラルリランカー用データの生成に失敗しました。'
        }
    } finally {
        $env:PYTHONPATH = $oldPythonPath
    }
} else {
    foreach ($preparedFile in @($preparedData, $preparedMetadata)) {
        if (-not (Test-Path -LiteralPath $preparedFile -PathType Leaf)) {
            throw "再利用する生成済みデータがありません: $preparedFile"
        }
    }
}

& $TrainingPython -c 'import numpy; print("NumPy", numpy.__version__)'
if ($LASTEXITCODE -ne 0) {
    throw '学習用PythonでNumPyを読み込めません。-TrainingPython にNumPy導入済みpython.exeを指定してください。'
}
$trainerArguments = @(
    $preparedData, $output,
    '--metadata', $metadata,
    '--data-metadata', $preparedMetadata,
    '--linear-model', $linearModel,
    '--epochs', $Epochs,
    '--hidden-size', $HiddenSize,
    '--learning-rate', $LearningRate,
    '--context-contrast-weight', $ContextContrastWeight
)
if ($InitialPrototype) {
    $trainerArguments += @('--initial-prototype', $InitialPrototype)
}
& $TrainingPython $trainer @trainerArguments
if ($LASTEXITCODE -ne 0) {
    throw 'ニューラルリランカーの学習に失敗しました。'
}
& $TrainingPython $gateCalibrator $output $preparedData $regressions `
    $dictionary $languageModel $server $gateConfig
if ($LASTEXITCODE -ne 0) {
    throw 'ニューラルリランカーの信頼度ゲート較正に失敗しました。'
}
& $TrainingPython $exporter $output $preparedData $runtimeOutput `
    --metadata $runtimeMetadata --gate-config $gateConfig
if ($LASTEXITCODE -ne 0) {
    throw 'ニューラルリランカー実行形式の量子化に失敗しました。'
}

Write-Host "ニューラルリランカー試作モデルを生成しました: $output"
Write-Host "量子化した実行モデルを生成しました: $runtimeOutput"
