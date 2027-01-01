[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',

    [switch]$SkipBuild,

    [switch]$CleanupOldVersions,

    [ValidateRange(1, 20)]
    [int]$KeepNewestVersions = 2
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = $PSScriptRoot
$scriptsDirectory = Join-Path $repositoryRoot 'scripts'
$createCertificateScript = Join-Path $scriptsDirectory 'create-dev-certificate.ps1'
$buildScript = Join-Path $scriptsDirectory 'build.ps1'
$machineInstallScript = Join-Path $scriptsDirectory 'install-dev.ps1'
$currentUserSetupScript = Join-Path $scriptsDirectory 'setup-current-user.ps1'

foreach ($requiredScript in @(
    $createCertificateScript,
    $buildScript,
    $machineInstallScript,
    $currentUserSetupScript
)) {
    if (-not (Test-Path -LiteralPath $requiredScript -PathType Leaf)) {
        throw "必要なスクリプトがありません: $requiredScript"
    }
}

if ($SkipBuild) {
    Write-Host '[1/3] ビルド済み成果物を使用します。'
} else {
    Write-Host '[1/3] CommonIMEをビルドして署名します。'
    & $createCertificateScript
    & $buildScript -Configuration $Configuration
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
$isAdministrator = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)

Write-Host '[2/3] CommonIMEをWindowsへ登録します。UACの確認が表示されたら許可してください。'
if ($isAdministrator) {
    & $machineInstallScript `
        -Configuration $Configuration `
        -CleanupOldVersions:$CleanupOldVersions `
        -KeepNewestVersions $KeepNewestVersions
} else {
    $powerShellSeven = Join-Path $env:ProgramFiles 'PowerShell\7\pwsh.exe'
    if (-not (Test-Path -LiteralPath $powerShellSeven -PathType Leaf)) {
        throw "PowerShell 7が見つかりません: $powerShellSeven"
    }

    $elevatedArguments = @(
        '-NoProfile',
        '-ExecutionPolicy',
        'Bypass',
        '-File',
        ('"{0}"' -f $machineInstallScript),
        '-Configuration',
        $Configuration,
        '-KeepNewestVersions',
        $KeepNewestVersions
    )
    if ($CleanupOldVersions) {
        $elevatedArguments += '-CleanupOldVersions'
    }

    $elevatedProcess = Start-Process `
        -FilePath $powerShellSeven `
        -Verb RunAs `
        -WindowStyle Hidden `
        -ArgumentList ($elevatedArguments -join ' ') `
        -Wait `
        -PassThru
    if ($elevatedProcess.ExitCode -ne 0) {
        throw "CommonIMEのマシン登録に失敗しました。終了コード: $($elevatedProcess.ExitCode)"
    }
}

Write-Host '[3/3] 現在のユーザーの入力方式へCommonIMEを追加します。'
& $currentUserSetupScript

Write-Host ''
Write-Host 'CommonIMEのインストールが完了しました。'
Write-Host '使用するアプリを完全に再起動し、Win + SpaceでCommonIMEを選択してください。'
