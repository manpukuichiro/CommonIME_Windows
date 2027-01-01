[CmdletBinding()]
param(
    [ValidateSet('All', 'Machine', 'User')]
    [string]$Mode = 'All',

    [int]$KeepNewestVersions = 2
)

$ErrorActionPreference = 'Stop'

# Ensure Windows PowerShell 5.1 is used for Get-WinUserLanguageList / Set-WinUserLanguageList
if ($PSVersionTable.PSEdition -ne 'Desktop' -and $Mode -eq 'User') {
    $winPs = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $winPs -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Mode User -KeepNewestVersions $KeepNewestVersions
    exit $LASTEXITCODE
}

$packageRoot = Split-Path -Parent $PSScriptRoot
$certPath = Join-Path $packageRoot 'cert\CommonIME-Development.cer'
$thumbprintPath = Join-Path $packageRoot 'cert\thumbprint.txt'
$sourceX64 = Join-Path $packageRoot 'x64\CommonIme.dll'
$sourceX86 = Join-Path $packageRoot 'x86\CommonIme.dll'
$toolX64 = Join-Path $packageRoot 'x64\RegistrationTool.exe'
$toolX86 = Join-Path $packageRoot 'x86\RegistrationTool.exe'
$settingsX64 = Join-Path $packageRoot 'x64\CommonImeSettings.exe'
$settingsX86 = Join-Path $packageRoot 'x86\CommonImeSettings.exe'

$verifiedClsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$supersededClsid = '{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}'
$commonImeTip = '0411:{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}{64B4F15D-952C-4B68-A671-E3F9C701867B}'
$supersededCommonImeTip = '0411:{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}{A89F182C-DA3E-4757-9CE8-6173BA0C580A}'
$microsoftImeTip = '0411:{03B5835F-411B-9CE2-AA23E1171E36}{A76C93D9-5523-4E90-AAFA-4DB112F9AC76}'

foreach ($required in @($certPath, $thumbprintPath, $sourceX64, $sourceX86, $toolX64, $toolX86, $settingsX64, $settingsX86)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "配布パッケージに必要なファイルが不足しています: $required`nZIPファイルを展開してから install.cmd を実行してください。"
    }
}

$expectedThumbprint = (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()

function Test-IsAdministrator {
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Copy-VersionFile {
    param([string]$Source, [string]$Destination)
    if (Test-Path -LiteralPath $Destination -PathType Leaf) {
        $srcHash = (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
        $dstHash = (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash
        if ($srcHash -eq $dstHash) { return }
    }
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

function Install-MachineComponents {
    if (-not (Test-IsAdministrator)) {
        throw 'マシン登録には管理者権限が必要です。'
    }

    # Clear Mark-of-the-Web from downloaded ZIP files if present
    Get-ChildItem -LiteralPath $packageRoot -Recurse -File -ErrorAction SilentlyContinue |
        ForEach-Object { Unblock-File -LiteralPath $_.FullName -ErrorAction SilentlyContinue }

    # Verify embedded signatures match the packaged certificate thumbprint
    foreach ($signedFile in @($sourceX64, $sourceX86, $settingsX64, $settingsX86, $toolX64, $toolX86)) {
        $sig = Get-AuthenticodeSignature -FilePath $signedFile
        $pinnedOk = $sig.SignerCertificate -and
            $sig.SignerCertificate.Thumbprint -eq $expectedThumbprint -and
            $sig.Status -ne 'NotSigned' -and
            $sig.Status -ne 'HashMismatch'
        if ($sig.Status -ne 'Valid' -and -not $pinnedOk) {
            throw "バイナリの署名が検証できません: $signedFile ($($sig.Status))"
        }
    }

    # Trust the public development certificate machine-wide (public cert only; no private key)
    foreach ($store in @('Cert:\LocalMachine\Root', 'Cert:\LocalMachine\TrustedPublisher')) {
        $existing = Get-ChildItem $store | Where-Object { $_.Thumbprint -eq $expectedThumbprint } | Select-Object -First 1
        if (-not $existing) {
            Import-Certificate -FilePath $certPath -CertStoreLocation $store | Out-Null
        }
    }

    # Clean up superseded TSF identity if present
    $commonImeInstallRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME')).TrimEnd('\') + '\'
    foreach ($obsolete in @(
        @{ Tool = $toolX86; Reg = "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$supersededClsid\InprocServer32" },
        @{ Tool = $toolX64; Reg = "Registry::HKEY_CLASSES_ROOT\CLSID\$supersededClsid\InprocServer32" }
    )) {
        $dll = (Get-ItemProperty -LiteralPath $obsolete.Reg -ErrorAction SilentlyContinue).'(default)'
        if ($dll -and (Test-Path -LiteralPath $dll -PathType Leaf)) {
            $fullDll = [IO.Path]::GetFullPath($dll)
            if ($fullDll.StartsWith($commonImeInstallRoot, [StringComparison]::OrdinalIgnoreCase)) {
                & $obsolete.Tool $fullDll unregister | Out-Null
            }
        }
        & $obsolete.Tool remove-superseded-registration | Out-Null
    }

    # Compute deterministic version folder under Program Files\CommonIME\versions\<hash>
    $installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME'))
    $fingerprintInput = (Get-FileHash -LiteralPath $sourceX64 -Algorithm SHA256).Hash +
        (Get-FileHash -LiteralPath $settingsX64 -Algorithm SHA256).Hash
    $hasher = [Security.Cryptography.SHA256]::Create()
    try {
        $buildFingerprint = ([BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($fingerprintInput)))).Replace('-', '').Substring(0, 16)
    } finally {
        $hasher.Dispose()
    }

    $versionRoot = Join-Path $installRoot "versions\$buildFingerprint"
    $targetX64 = Join-Path $versionRoot 'x64'
    $targetX86 = Join-Path $versionRoot 'x86'
    New-Item -ItemType Directory -Force -Path $targetX64, $targetX86 | Out-Null

    Copy-VersionFile -Source $sourceX64 -Destination (Join-Path $targetX64 'CommonIme.dll')
    Copy-VersionFile -Source $sourceX86 -Destination (Join-Path $targetX86 'CommonIme.dll')
    Copy-VersionFile -Source $settingsX64 -Destination (Join-Path $targetX64 'CommonImeSettings.exe')
    Copy-VersionFile -Source $settingsX86 -Destination (Join-Path $targetX86 'CommonImeSettings.exe')
    Copy-VersionFile -Source $toolX64 -Destination (Join-Path $targetX64 'RegistrationTool.exe')
    Copy-VersionFile -Source $toolX86 -Destination (Join-Path $targetX86 'RegistrationTool.exe')

    foreach ($reg in @(
        @{ Name = 'Win32'; Tool = (Join-Path $targetX86 'RegistrationTool.exe'); Dll = (Join-Path $targetX86 'CommonIme.dll') },
        @{ Name = 'x64'; Tool = (Join-Path $targetX64 'RegistrationTool.exe'); Dll = (Join-Path $targetX64 'CommonIme.dll') }
    )) {
        $out = & $reg.Tool $reg.Dll 2>&1 | Out-String
        if ($LASTEXITCODE -ne 0) {
            throw "$($reg.Name) DLLの登録に失敗しました: $out"
        }
    }

    & (Join-Path $targetX64 'RegistrationTool.exe') enable-profile | Out-Null

    # Clean up older versions beyond KeepNewestVersions (skip locked in-use DLLs)
    $versionsDir = Join-Path $installRoot 'versions'
    if (Test-Path -LiteralPath $versionsDir -PathType Container) {
        $dirs = Get-ChildItem -LiteralPath $versionsDir -Directory |
            Sort-Object LastWriteTimeUtc -Descending
        $keep = [Math]::Max(1, $KeepNewestVersions)
        $index = 0
        foreach ($d in $dirs) {
            $index++
            if ($d.FullName -ieq $versionRoot -or $index -le $keep) { continue }
            Remove-Item -LiteralPath $d.FullName -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    Write-Host "マシン登録が完了しました: $versionRoot"
}

function Enable-CurrentUserProfile {
    $registeredX64 = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$verifiedClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
    $registeredX86 = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$verifiedClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
    if (-not $registeredX64 -or -not $registeredX86) {
        throw 'CommonIME の DLL がマシンへ登録されていません。'
    }
    foreach ($dll in @($registeredX64, $registeredX86)) {
        $sig = Get-AuthenticodeSignature -FilePath $dll
        if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $expectedThumbprint) {
            throw "CommonIME DLL の署名検証に失敗しました: $dll ($($sig.Status))"
        }
    }

    & $toolX86 remove-superseded-registration | Out-Null
    & $toolX64 remove-superseded-registration | Out-Null

    $languageList = Get-WinUserLanguageList
    $japanese = $languageList | Where-Object { $_.LanguageTag -eq 'ja' } | Select-Object -First 1
    if (-not $japanese) {
        throw 'この Windows ユーザーの言語一覧に日本語 (ja) が見つかりません。Windows の設定で日本語を追加してから再実行してください。'
    }

    if ($japanese.InputMethodTips -contains $supersededCommonImeTip) {
        Set-WinDefaultInputMethodOverride -InputTip $microsoftImeTip
        [void]$japanese.InputMethodTips.Remove($supersededCommonImeTip)
        Set-WinUserLanguageList -LanguageList $languageList -Force
    }

    & $toolX64 enable-profile | Out-Null
    if ($LASTEXITCODE -ne 0) {
        throw "TSF プロファイルの有効化に失敗しました (終了コード: $LASTEXITCODE)"
    }

    $languageList = Get-WinUserLanguageList
    $japanese = $languageList | Where-Object { $_.LanguageTag -eq 'ja' } | Select-Object -First 1
    if ($japanese -and ($japanese.InputMethodTips -notcontains $commonImeTip)) {
        [void]$japanese.InputMethodTips.Add($commonImeTip)
        Set-WinUserLanguageList -LanguageList $languageList -Force
    }
    Set-WinDefaultInputMethodOverride -InputTip $commonImeTip

    # Create Start Menu shortcut for SettingsApp
    $settingsExe = Join-Path (Split-Path -Parent $registeredX64) 'CommonImeSettings.exe'
    if (Test-Path -LiteralPath $settingsExe -PathType Leaf) {
        $shortcutPath = Join-Path ([Environment]::GetFolderPath('Programs')) 'CommonIME の設定.lnk'
        $shell = New-Object -ComObject WScript.Shell
        $shortcut = $shell.CreateShortcut($shortcutPath)
        $shortcut.TargetPath = $settingsExe
        $shortcut.WorkingDirectory = Split-Path -Parent $settingsExe
        $shortcut.Description = 'CommonIME の入力・候補表示・学習を設定'
        $shortcut.Save()
    }

    Write-Host '現在のユーザーの入力方式へ CommonIME を追加しました。'
}

if ($Mode -eq 'Machine') {
    Install-MachineComponents
    exit 0
}

if ($Mode -eq 'User') {
    Enable-CurrentUserProfile
    exit 0
}

# Mode -eq 'All'
Write-Host '=== CommonIME インストーラー（開発環境不要） ==='
Write-Host '[1/2] CommonIME を Windows へ登録します（UAC の確認が表示されたら「はい」を押してください）...'

if (Test-IsAdministrator) {
    Install-MachineComponents
} else {
    $winPs = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $argsList = @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', ('"{0}"' -f $PSCommandPath),
        '-Mode', 'Machine',
        '-KeepNewestVersions', $KeepNewestVersions
    )
    $proc = Start-Process -FilePath $winPs -Verb RunAs -ArgumentList ($argsList -join ' ') -Wait -PassThru
    if ($proc.ExitCode -ne 0) {
        throw "マシン登録に失敗しました（終了コード: $($proc.ExitCode)）。"
    }
}

Write-Host '[2/2] 現在のユーザーの入力方式へ CommonIME を登録します...'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $winPs = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $winPs -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Mode User -KeepNewestVersions $KeepNewestVersions
    if ($LASTEXITCODE -ne 0) {
        throw "ユーザー設定に失敗しました（終了コード: $LASTEXITCODE）。"
    }
} else {
    Enable-CurrentUserProfile
}

Write-Host ''
Write-Host 'CommonIME のインストールが完了しました！'
Write-Host '起動中のアプリを再起動（または Win + Space で CommonIME を選択）してご利用ください。'
Write-Host '設定画面はスタートメニューの「CommonIME の設定」から開けます。'
