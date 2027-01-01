param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug'
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $windowsPowerShell -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -Configuration $Configuration
    if ($LASTEXITCODE -ne 0) {
        throw "Windows PowerShell failed to add the CommonIME input method: $LASTEXITCODE"
    }
    return
}

$commonImeTip = '0411:{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}{64B4F15D-952C-4B68-A671-E3F9C701867B}'
$supersededCommonImeTip = '0411:{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}{A89F182C-DA3E-4757-9CE8-6173BA0C580A}'
$microsoftImeTip = '0411:{03B5835F-F03C-411B-9CE2-AA23E1171E36}{A76C93D9-5523-4E90-AAFA-4DB112F9AC76}'
$repositoryRoot = Split-Path -Parent $PSScriptRoot
$profileTool = Join-Path $repositoryRoot "artifacts\x64\$Configuration\RegistrationTool.exe"
$profileToolX86 = Join-Path $repositoryRoot "artifacts\Win32\$Configuration\RegistrationTool.exe"
foreach ($requiredTool in @($profileTool, $profileToolX86)) {
    if (-not (Test-Path -LiteralPath $requiredTool -PathType Leaf)) {
        throw "The CommonIME profile tool is missing: $requiredTool"
    }
}

# The machine installer removes the obsolete registration first. Repeating
# the cleanup here removes the actual non-elevated user's stale Enable state
# and also verifies that no machine residue remains in either registry view.
foreach ($cleanupTool in @($profileToolX86, $profileTool)) {
    & $cleanupTool remove-superseded-registration
    if ($LASTEXITCODE -ne 0) {
        throw 'The superseded CommonIME machine registration remains. Rerun install.ps1 before enabling the current user.'
    }
}

$languageList = Get-WinUserLanguageList
$japanese = $languageList | Where-Object LanguageTag -EQ 'ja' | Select-Object -First 1

if (-not $japanese) {
    throw 'Japanese is not present in the current Windows user language list.'
}

# Windows immediately disables the verified profile while the superseded
# profile is still present. Remove the superseded profile in a separate update.
if ($japanese.InputMethodTips -contains $supersededCommonImeTip) {
    Set-WinDefaultInputMethodOverride -InputTip $microsoftImeTip
    [void]$japanese.InputMethodTips.Remove($supersededCommonImeTip)
    Set-WinUserLanguageList -LanguageList $languageList -Force
}

& $profileTool enable-profile
if ($LASTEXITCODE -ne 0) {
    throw "The TSF API failed to enable the CommonIME profile: $LASTEXITCODE"
}

$languageList = Get-WinUserLanguageList
$japanese = $languageList | Where-Object LanguageTag -EQ 'ja' | Select-Object -First 1
if (-not $japanese) {
    throw 'Japanese disappeared from the current Windows user language list.'
}
if ($japanese.InputMethodTips -notcontains $commonImeTip) {
    [void]$japanese.InputMethodTips.Add($commonImeTip)
    Set-WinUserLanguageList -LanguageList $languageList -Force
}
Set-WinDefaultInputMethodOverride -InputTip $commonImeTip

$updatedJapanese = $null
for ($attempt = 0; $attempt -lt 20; $attempt++) {
    $updatedJapanese = Get-WinUserLanguageList | Where-Object LanguageTag -EQ 'ja' | Select-Object -First 1
    if ($updatedJapanese -and
        $updatedJapanese.InputMethodTips -contains $commonImeTip -and
        $updatedJapanese.InputMethodTips -notcontains $supersededCommonImeTip) {
        break
    }
    Start-Sleep -Milliseconds 500
}
if (-not $updatedJapanese -or
    $updatedJapanese.InputMethodTips -notcontains $commonImeTip -or
    $updatedJapanese.InputMethodTips -contains $supersededCommonImeTip) {
    Write-Warning 'Windows has not refreshed the language-list view in this process. Sign out to finalize it.'
}
Write-Host 'CommonIME is enabled with the verified TSF identity.'
$registeredDll = (Get-ItemProperty -LiteralPath 'Registry::HKEY_CLASSES_ROOT\CLSID\{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}\InprocServer32').'(default)'
$settingsExecutable = Join-Path (Split-Path -Parent $registeredDll) 'CommonImeSettings.exe'
if (Test-Path -LiteralPath $settingsExecutable) {
    $shortcutPath = Join-Path ([Environment]::GetFolderPath('Programs')) 'CommonIME の設定.lnk'
    $shortcutShell = New-Object -ComObject WScript.Shell
    $shortcut = $shortcutShell.CreateShortcut($shortcutPath)
    $shortcut.TargetPath = $settingsExecutable
    $shortcut.WorkingDirectory = Split-Path -Parent $settingsExecutable
    $shortcut.Description = 'CommonIME の入力・候補表示・学習を設定'
    $shortcut.Save()
}
