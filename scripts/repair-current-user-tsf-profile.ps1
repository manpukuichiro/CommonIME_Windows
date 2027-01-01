param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug'
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $windowsPowerShell -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Configuration $Configuration
    if ($LASTEXITCODE -ne 0) {
        throw "Windows PowerShell failed to repair the CommonIME user profile: $LASTEXITCODE"
    }
    return
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this script from a non-elevated PowerShell window.'
}

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$profileTool = Join-Path $repositoryRoot "artifacts\x64\$Configuration\RegistrationTool.exe"
if (-not (Test-Path -LiteralPath $profileTool -PathType Leaf)) {
    throw "The CommonIME profile tool is missing: $profileTool"
}

$verifiedClsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$verifiedProfile = '{64B4F15D-952C-4B68-A671-E3F9C701867B}'
$verifiedTip = "0411:$verifiedClsid$verifiedProfile"
$supersededClsid = '{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}'
$supersededProfile = '{A89F182C-DA3E-4757-9CE8-6173BA0C580A}'
$supersededTip = "0411:$supersededClsid$supersededProfile"
$microsoftImeTip = '0411:{03B5835F-F03C-411B-9CE2-AA23E1171E36}{A76C93D9-5523-4E90-AAFA-4DB112F9AC76}'

$machineProfilePath = "Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\CTF\TIP\$verifiedClsid\LanguageProfile\0x00000411\$verifiedProfile"
if (-not (Test-Path -LiteralPath $machineProfilePath)) {
    throw 'The verified CommonIME machine profile is not registered.'
}

function Get-JapaneseLanguageEntry {
    param($LanguageList)

    return $LanguageList | Where-Object LanguageTag -EQ 'ja' | Select-Object -First 1
}

function Get-DefaultInputTip {
    $inputMethodOverride = Get-WinDefaultInputMethodOverride
    if ($null -eq $inputMethodOverride) {
        return $null
    }

    $inputTipProperty = $inputMethodOverride.PSObject.Properties['InputMethodTip']
    if ($null -ne $inputTipProperty) {
        return [string]$inputTipProperty.Value
    }
    return [string]$inputMethodOverride
}

function Get-FirstJapaneseSortOrderTips {
    $sortOrderRoot = 'Registry::HKEY_CURRENT_USER\Software\Microsoft\CTF\SortOrder\AssemblyItem\0x00000411'
    if (-not (Test-Path -LiteralPath $sortOrderRoot)) {
        return @()
    }

    $firstTips = @()
    foreach ($assemblyItem in @(Get-ChildItem -LiteralPath $sortOrderRoot)) {
        $firstItemPath = Join-Path $assemblyItem.PSPath '00000000'
        if (-not (Test-Path -LiteralPath $firstItemPath)) {
            return @()
        }

        $firstItem = Get-ItemProperty -LiteralPath $firstItemPath
        if ([int]$firstItem.KeyboardLayout -ne 0x0411 -or
            [string]::IsNullOrWhiteSpace([string]$firstItem.CLSID) -or
            [string]::IsNullOrWhiteSpace([string]$firstItem.Profile)) {
            return @()
        }
        $firstTips += "0411:$($firstItem.CLSID)$($firstItem.Profile)"
    }
    return $firstTips
}

function Test-EffectiveDefaultInputTip {
    param([string]$ExpectedTip)

    $explicitDefault = Get-DefaultInputTip
    if (-not [string]::IsNullOrWhiteSpace($explicitDefault)) {
        return $explicitDefault -eq $ExpectedTip
    }

    # Windows may remove a redundant override and return $null. In that case,
    # require both the language list and TSF sort order to select the same TIP.
    $languageList = Get-WinUserLanguageList
    if (@($languageList).Count -eq 0 -or @($languageList)[0].LanguageTag -ne 'ja') {
        return $false
    }
    $japanese = Get-JapaneseLanguageEntry -LanguageList $languageList
    if ($null -eq $japanese -or @($japanese.InputMethodTips).Count -eq 0 -or
        @($japanese.InputMethodTips)[0] -ne $ExpectedTip) {
        return $false
    }

    $firstSortOrderTips = @(Get-FirstJapaneseSortOrderTips)
    if ($firstSortOrderTips.Count -eq 0) {
        return $false
    }
    return @($firstSortOrderTips | Where-Object { $_ -ne $ExpectedTip }).Count -eq 0
}

function Assert-JapaneseInputMethods {
    param(
        [bool]$ExpectVerified,
        [bool]$ExpectSuperseded
    )

    $actualLanguageList = Get-WinUserLanguageList
    $actualJapanese = Get-JapaneseLanguageEntry -LanguageList $actualLanguageList
    if ($null -eq $actualJapanese) {
        throw 'The Japanese user language profile is missing.'
    }
    if ($actualJapanese.InputMethodTips -notcontains $microsoftImeTip) {
        throw 'Microsoft IME disappeared from the Japanese input method list.'
    }

    $hasVerified = $actualJapanese.InputMethodTips -contains $verifiedTip
    $hasSuperseded = $actualJapanese.InputMethodTips -contains $supersededTip
    if ($hasVerified -ne $ExpectVerified -or $hasSuperseded -ne $ExpectSuperseded) {
        $actualTips = @($actualJapanese.InputMethodTips) -join ', '
        throw "The expected CommonIME input method state did not persist. Actual: $actualTips"
    }
}

function Get-CurrentLogonId {
    $whoamiPath = Join-Path $env:WINDIR 'System32\whoami.exe'
    $logonId = (& $whoamiPath /logonid | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or $logonId -notmatch '^S-1-5-5-\d+-\d+$') {
        throw 'Could not determine the current Windows logon ID.'
    }
    return $logonId
}

function Write-RepairState {
    param(
        $State,
        [string]$Path
    )

    $stateWriteId = [Guid]::NewGuid().ToString('N')
    $temporaryPath = "$Path.$stateWriteId.tmp"
    $replacementBackupPath = "$Path.$stateWriteId.bak"
    $replaceSucceeded = $false
    try {
        $json = $State | ConvertTo-Json
        $utf8 = New-Object Text.UTF8Encoding($false)
        [IO.File]::WriteAllText($temporaryPath, $json, $utf8)
        if (Test-Path -LiteralPath $Path -PathType Leaf) {
            [IO.File]::Replace($temporaryPath, $Path, $replacementBackupPath)
            $replaceSucceeded = $true
        }
        else {
            [IO.File]::Move($temporaryPath, $Path)
        }
    }
    finally {
        if (Test-Path -LiteralPath $temporaryPath -PathType Leaf) {
            try {
                Remove-Item -LiteralPath $temporaryPath -Force -ErrorAction Stop
            }
            catch {
                Write-Warning "Failed to remove the temporary repair state: $temporaryPath"
            }
        }
        if ($replaceSucceeded -and (Test-Path -LiteralPath $replacementBackupPath -PathType Leaf)) {
            try {
                Remove-Item -LiteralPath $replacementBackupPath -Force -ErrorAction Stop
            }
            catch {
                Write-Warning "Failed to remove the previous repair state backup: $replacementBackupPath"
            }
        }
    }
}

function New-RepairBackup {
    param([string]$StateDirectory)

    $backupRoot = Join-Path $StateDirectory 'tsf-profile-backups'
    $backupName = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'), ([Guid]::NewGuid().ToString('N').Substring(0, 8))
    $backupDirectory = Join-Path $backupRoot $backupName
    New-Item -ItemType Directory -Force -Path $backupDirectory | Out-Null
    $backupTargets = @(
        @{
            Key = 'HKCU\Control Panel\International\User Profile'
            RegistryPath = 'Registry::HKEY_CURRENT_USER\Control Panel\International\User Profile'
            File = 'user-profile.reg'
        },
        @{
            Key = "HKCU\Software\Microsoft\CTF\TIP\$verifiedClsid"
            RegistryPath = "Registry::HKEY_CURRENT_USER\Software\Microsoft\CTF\TIP\$verifiedClsid"
            File = 'verified-tip.reg'
        },
        @{
            Key = "HKCU\Software\Microsoft\CTF\TIP\$supersededClsid"
            RegistryPath = "Registry::HKEY_CURRENT_USER\Software\Microsoft\CTF\TIP\$supersededClsid"
            File = 'superseded-tip.reg'
        },
        @{
            Key = 'HKCU\Software\Microsoft\CTF\SortOrder\AssemblyItem\0x00000411'
            RegistryPath = 'Registry::HKEY_CURRENT_USER\Software\Microsoft\CTF\SortOrder\AssemblyItem\0x00000411'
            File = 'sort-order.reg'
        }
    )
    foreach ($backupTarget in $backupTargets) {
        if (Test-Path -LiteralPath $backupTarget.RegistryPath) {
            $backupPath = Join-Path $backupDirectory $backupTarget.File
            & reg.exe export $backupTarget.Key $backupPath /y *> $null
            if ($LASTEXITCODE -ne 0) {
                throw "Failed to back up $($backupTarget.Key)"
            }
        }
    }
    return $backupDirectory
}

$stateDirectory = Join-Path $env:LOCALAPPDATA 'CommonIME'
$statePath = Join-Path $stateDirectory 'tsf-profile-repair-state.json'
$currentLogonId = Get-CurrentLogonId

if (-not (Test-Path -LiteralPath $statePath -PathType Leaf)) {
    $existingLanguageList = Get-WinUserLanguageList
    $existingJapanese = Get-JapaneseLanguageEntry -LanguageList $existingLanguageList
    $alreadyConfigured = $null -ne $existingJapanese -and
        $existingJapanese.InputMethodTips -contains $microsoftImeTip -and
        $existingJapanese.InputMethodTips -contains $verifiedTip -and
        $existingJapanese.InputMethodTips -notcontains $supersededTip -and
        (Test-EffectiveDefaultInputTip -ExpectedTip $verifiedTip)
    if ($alreadyConfigured) {
        $profileVerificationOutput = @(& $profileTool verify-profile 2>&1)
        $profileVerificationExitCode = $LASTEXITCODE
        if ($profileVerificationExitCode -eq 0) {
            $supersededVerificationOutput = @(& $profileTool verify-superseded-profile-disabled 2>&1)
            $supersededVerificationExitCode = $LASTEXITCODE
            if ($supersededVerificationExitCode -eq 0) {
                $profileVerificationOutput | ForEach-Object { Write-Host $_ }
                $supersededVerificationOutput | ForEach-Object { Write-Host $_ }
                Write-Host 'CommonIME is already configured and the superseded profile is disabled.'
                Write-Host 'Restart target apps and test the physical IME keys.'
                return
            }

            $backupDirectory = New-RepairBackup -StateDirectory $stateDirectory
            & $profileTool disable-superseded-profile
            if ($LASTEXITCODE -ne 0) {
                throw "The TSF API failed to disable the superseded CommonIME profile. Backup: $backupDirectory"
            }
            & $profileTool verify-superseded-profile-disabled
            if ($LASTEXITCODE -ne 0) {
                throw "The superseded CommonIME profile is still enabled. Backup: $backupDirectory"
            }

            New-Item -ItemType Directory -Force -Path $stateDirectory | Out-Null
            $repairState = [PSCustomObject]@{
                Version = 1
                Stage = 'AwaitingSupersededDisableVerification'
                LogonId = $currentLogonId
                Configuration = $Configuration
                BackupDirectory = $backupDirectory
            }
            Write-RepairState -State $repairState -Path $statePath
            Write-Host "The superseded CommonIME profile was disabled. Backup: $backupDirectory"
            Write-Host 'Sign out of Windows immediately, sign in again, then run the same command once more.'
            return
        }
    }

    $backupDirectory = New-RepairBackup -StateDirectory $stateDirectory

    $languageList = Get-WinUserLanguageList
    $japanese = Get-JapaneseLanguageEntry -LanguageList $languageList
    if ($null -eq $japanese) {
        throw 'The Japanese user language profile is missing.'
    }
    if ($japanese.InputMethodTips -notcontains $microsoftImeTip) {
        throw 'Microsoft IME must be present before repairing CommonIME.'
    }

    & $profileTool disable-superseded-profile
    if ($LASTEXITCODE -ne 0) {
        throw "The TSF API failed to disable the superseded CommonIME profile. Backup: $backupDirectory"
    }

    Set-WinDefaultInputMethodOverride -InputTip $microsoftImeTip
    foreach ($inputMethodTip in @($japanese.InputMethodTips)) {
        if ($inputMethodTip -ieq $verifiedTip -or $inputMethodTip -ieq $supersededTip) {
            [void]$japanese.InputMethodTips.Remove($inputMethodTip)
        }
    }
    Set-WinUserLanguageList -LanguageList $languageList -Force

    Start-Sleep -Milliseconds 1000
    Assert-JapaneseInputMethods -ExpectVerified $false -ExpectSuperseded $false
    if (-not (Test-EffectiveDefaultInputTip -ExpectedTip $microsoftImeTip)) {
        throw 'Microsoft IME was not retained as the temporary default input method.'
    }

    New-Item -ItemType Directory -Force -Path $stateDirectory | Out-Null
    $repairState = [PSCustomObject]@{
        Version = 1
        Stage = 'AwaitingCleanSignIn'
        LogonId = $currentLogonId
        Configuration = $Configuration
        BackupDirectory = $backupDirectory
    }
    Write-RepairState -State $repairState -Path $statePath

    Write-Host "CommonIME repair phase 1 completed. Backup: $backupDirectory"
    Write-Host 'Both CommonIME profiles were removed for this sign-in boundary.'
    Write-Host 'Sign out of Windows immediately, sign in again, then run the same command once more.'
    return
}

try {
    $repairState = Get-Content -LiteralPath $statePath -Raw | ConvertFrom-Json
}
catch {
    throw "The CommonIME repair state file is invalid: $statePath"
}
if ($repairState.Version -ne 1 -or
    $repairState.Stage -notin @(
        'AwaitingCleanSignIn',
        'AwaitingFinalVerification',
        'AwaitingSupersededDisableVerification')) {
    throw "The CommonIME repair state is not recognized: $statePath"
}
if ($repairState.Configuration -ne $Configuration) {
    throw "Rerun phase 2 with -Configuration $($repairState.Configuration)."
}
if ($repairState.LogonId -eq $currentLogonId) {
    if ($repairState.Stage -eq 'AwaitingCleanSignIn') {
        throw 'Phase 1 is complete, but Windows has not been signed out. Sign out, sign in again, and rerun this command.'
    }
    if ($repairState.Stage -eq 'AwaitingSupersededDisableVerification') {
        throw 'The superseded profile was disabled, but Windows has not been signed out. Sign out, sign in again, and rerun this command.'
    }
    throw 'Phase 2 is complete, but Windows has not been signed out. Sign out, sign in again, and rerun this command.'
}

if ($repairState.Stage -eq 'AwaitingSupersededDisableVerification') {
    Assert-JapaneseInputMethods -ExpectVerified $true -ExpectSuperseded $false
    if (-not (Test-EffectiveDefaultInputTip -ExpectedTip $verifiedTip)) {
        throw 'The verified CommonIME profile was not retained as the default input method after sign-in.'
    }
    & $profileTool verify-profile
    if ($LASTEXITCODE -ne 0) {
        throw 'The verified CommonIME TSF profile was not retained as enabled after sign-in.'
    }
    & $profileTool verify-superseded-profile-disabled
    if ($LASTEXITCODE -ne 0) {
        throw 'The superseded CommonIME TSF profile became enabled again after sign-in.'
    }

    Remove-Item -LiteralPath $statePath -Force
    Write-Host "The superseded CommonIME profile remained disabled across sign-in. Backup: $($repairState.BackupDirectory)"
    Write-Host 'Restart target apps and test the physical IME keys.'
    return
}

if ($repairState.Stage -eq 'AwaitingFinalVerification') {
    Assert-JapaneseInputMethods -ExpectVerified $true -ExpectSuperseded $false
    if (-not (Test-EffectiveDefaultInputTip -ExpectedTip $verifiedTip)) {
        throw 'The verified CommonIME profile was not retained as the default input method after sign-in.'
    }
    & $profileTool verify-profile
    if ($LASTEXITCODE -ne 0) {
        throw 'The verified CommonIME TSF profile was not retained as enabled after sign-in.'
    }
    & $profileTool verify-superseded-profile-disabled
    if ($LASTEXITCODE -ne 0) {
        throw 'The superseded CommonIME TSF profile became enabled again after sign-in.'
    }

    Remove-Item -LiteralPath $statePath -Force
    Write-Host "CommonIME profile persisted across sign-in. Backup: $($repairState.BackupDirectory)"
    Write-Host 'Restart target apps and test the physical IME keys.'
    return
}

$languageList = Get-WinUserLanguageList
$japanese = Get-JapaneseLanguageEntry -LanguageList $languageList
if ($null -eq $japanese) {
    throw 'The Japanese user language profile is missing.'
}
if ($japanese.InputMethodTips -notcontains $microsoftImeTip) {
    throw 'Microsoft IME disappeared from the Japanese input method list.'
}
if ($japanese.InputMethodTips -contains $supersededTip) {
    throw "The superseded CommonIME profile returned after sign-in. Automatic repair stopped. Backup: $($repairState.BackupDirectory)"
}

& $profileTool enable-profile
if ($LASTEXITCODE -ne 0) {
    throw "The TSF API failed to enable the verified CommonIME profile: $LASTEXITCODE"
}
& $profileTool disable-superseded-profile
if ($LASTEXITCODE -ne 0) {
    throw "The TSF API failed to disable the superseded CommonIME profile. Backup: $($repairState.BackupDirectory)"
}

$languageList = Get-WinUserLanguageList
$japanese = Get-JapaneseLanguageEntry -LanguageList $languageList
if ($null -eq $japanese) {
    throw 'The Japanese user language profile is missing.'
}
if ($japanese.InputMethodTips -contains $supersededTip) {
    throw "The superseded CommonIME profile returned during phase 2. Automatic repair stopped. Backup: $($repairState.BackupDirectory)"
}
if ($japanese.InputMethodTips -notcontains $verifiedTip) {
    [void]$japanese.InputMethodTips.Add($verifiedTip)
}
Set-WinUserLanguageList -LanguageList $languageList -Force
Set-WinDefaultInputMethodOverride -InputTip $verifiedTip

Start-Sleep -Milliseconds 1000
Assert-JapaneseInputMethods -ExpectVerified $true -ExpectSuperseded $false
if (-not (Test-EffectiveDefaultInputTip -ExpectedTip $verifiedTip)) {
    throw 'The verified CommonIME profile was not retained as the default input method.'
}

$nextRepairState = [PSCustomObject]@{
    Version = 1
    Stage = 'AwaitingFinalVerification'
    LogonId = $currentLogonId
    Configuration = $Configuration
    BackupDirectory = $repairState.BackupDirectory
}
Write-RepairState -State $nextRepairState -Path $statePath
Write-Host "CommonIME repair phase 2 completed. Backup: $($repairState.BackupDirectory)"
Write-Host 'Sign out of Windows immediately, sign in again, then run the same command once more.'
