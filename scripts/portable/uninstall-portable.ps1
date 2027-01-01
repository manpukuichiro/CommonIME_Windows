[CmdletBinding()]
param(
    [ValidateSet('All', 'Machine', 'User')]
    [string]$Mode = 'All'
)

$ErrorActionPreference = 'Stop'

if ($PSVersionTable.PSEdition -ne 'Desktop' -and $Mode -eq 'User') {
    $winPs = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $winPs -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Mode User
    exit $LASTEXITCODE
}

$packageRoot = Split-Path -Parent $PSScriptRoot
$thumbprintPath = Join-Path $packageRoot 'cert\thumbprint.txt'
$expectedThumbprint = if (Test-Path -LiteralPath $thumbprintPath -PathType Leaf) {
    (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
} else {
    ''
}

$verifiedClsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$commonImeTips = @(
    '0411:{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}{64B4F15D-952C-4B68-A671-E3F9C701867B}',
    '0411:{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}{A89F182C-DA3E-4757-9CE8-6173BA0C580A}'
)

function Test-IsAdministrator {
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Remove-CurrentUserRegistration {
    $languageList = Get-WinUserLanguageList
    $changed = $false
    foreach ($language in $languageList) {
        foreach ($tip in $commonImeTips) {
            if ($language.InputMethodTips -contains $tip) {
                [void]$language.InputMethodTips.Remove($tip)
                $changed = $true
            }
        }
    }
    if ($changed) {
        Set-WinUserLanguageList -LanguageList $languageList -Force
        Write-Host '入力方式一覧から CommonIME を削除しました。'
    }

    $shortcutPath = Join-Path ([Environment]::GetFolderPath('Programs')) 'CommonIME の設定.lnk'
    if (Test-Path -LiteralPath $shortcutPath -PathType Leaf) {
        Remove-Item -LiteralPath $shortcutPath -Force -ErrorAction SilentlyContinue
    }

    if ($expectedThumbprint) {
        foreach ($store in @('Cert:\CurrentUser\Root', 'Cert:\CurrentUser\TrustedPublisher')) {
            Get-ChildItem $store -ErrorAction SilentlyContinue |
                Where-Object { $_.Thumbprint -eq $expectedThumbprint } |
                Remove-Item -Force -ErrorAction SilentlyContinue
        }
    }
}

function Uninstall-MachineComponents {
    if (-not (Test-IsAdministrator)) {
        throw 'アンインストールには管理者権限が必要です。'
    }

    $dllX64 = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$verifiedClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
    $dllX86 = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$verifiedClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
    $regsvr32X86 = Join-Path $env:WINDIR 'SysWOW64\regsvr32.exe'
    $regsvr32X64 = Join-Path $env:WINDIR 'System32\regsvr32.exe'

    if ($dllX86 -and (Test-Path -LiteralPath $dllX86 -PathType Leaf)) {
        & $regsvr32X86 /u /s $dllX86
    }
    if ($dllX64 -and (Test-Path -LiteralPath $dllX64 -PathType Leaf)) {
        & $regsvr32X64 /u /s $dllX64
    }

    if ($expectedThumbprint) {
        foreach ($store in @('Cert:\LocalMachine\Root', 'Cert:\LocalMachine\TrustedPublisher')) {
            Get-ChildItem $store -ErrorAction SilentlyContinue |
                Where-Object { $_.Thumbprint -eq $expectedThumbprint } |
                Remove-Item -Force -ErrorAction SilentlyContinue
        }
    }

    $installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME'))
    $expectedRoot = [IO.Path]::GetFullPath($env:ProgramFiles).TrimEnd('\') + '\'
    if ($installRoot.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase) -and
        (Test-Path -LiteralPath $installRoot)) {
        try {
            Remove-Item -LiteralPath $installRoot -Recurse -Force
        } catch {
            Write-Warning '一部の CommonIME DLL は実行中アプリに読み込まれています。次回サインイン後に C:\Program Files\CommonIME を削除してください。'
        }
    }

    Write-Host 'CommonIME のマシン登録とプログラムファイルを削除しました。'
}

if ($Mode -eq 'User') {
    Remove-CurrentUserRegistration
    exit 0
}
if ($Mode -eq 'Machine') {
    Uninstall-MachineComponents
    exit 0
}

Write-Host '=== CommonIME アンインストーラー ==='
Write-Host '[1/2] 現在のユーザーの入力方式から CommonIME を削除します...'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $winPs = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $winPs -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Mode User
} else {
    Remove-CurrentUserRegistration
}

Write-Host '[2/2] Windows から CommonIME を登録解除します（UAC の確認が表示されたら「はい」を押してください）...'
if (Test-IsAdministrator) {
    Uninstall-MachineComponents
} else {
    $winPs = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $argsList = @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', ('"{0}"' -f $PSCommandPath),
        '-Mode', 'Machine'
    )
    $proc = Start-Process -FilePath $winPs -Verb RunAs -ArgumentList ($argsList -join ' ') -Wait -PassThru
    if ($proc.ExitCode -ne 0) {
        throw "マシン登録解除に失敗しました（終了コード: $($proc.ExitCode)）。"
    }
}

Write-Host ''
Write-Host 'CommonIME のアンインストールが完了しました。'
