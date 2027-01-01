$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $windowsPowerShell -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath
    if ($LASTEXITCODE -ne 0) {
        throw "Windows PowerShellでのCommonIME検証に失敗しました: $LASTEXITCODE"
    }
    return
}

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'
if (-not (Test-Path -LiteralPath $thumbprintPath -PathType Leaf)) {
    throw "CommonIME証明書の記録がありません: $thumbprintPath"
}
$expectedThumbprint = (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
$clsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$supersededClsid = '{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}'

function Test-RegistrySubKey {
    param(
        [Microsoft.Win32.RegistryHive]$Hive,
        [Microsoft.Win32.RegistryView]$View,
        [string]$SubKey
    )

    $baseKey = [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, $View)
    try {
        $key = $baseKey.OpenSubKey($SubKey, $false)
        if ($null -eq $key) {
            return $false
        }
        $key.Dispose()
        return $true
    }
    finally {
        $baseKey.Dispose()
    }
}

$supersededTipPath = "SOFTWARE\Microsoft\CTF\TIP\$supersededClsid"
$supersededClsidPath = "CLSID\$supersededClsid"
$supersededUserProfilePendingSignOut = $false
foreach ($registryView in @(
    [Microsoft.Win32.RegistryView]::Registry32,
    [Microsoft.Win32.RegistryView]::Registry64
)) {
    if (Test-RegistrySubKey -Hive LocalMachine -View $registryView -SubKey $supersededTipPath) {
        throw "廃止したCommonIME TSF登録が残っています: $registryView $supersededTipPath"
    }
    if (Test-RegistrySubKey -Hive ClassesRoot -View $registryView -SubKey $supersededClsidPath) {
        throw "廃止したCommonIME COM登録が残っています: $registryView $supersededClsidPath"
    }
    if (Test-RegistrySubKey -Hive CurrentUser -View $registryView -SubKey $supersededTipPath) {
        $supersededUserProfilePendingSignOut = $true
    }
}
if ($supersededUserProfilePendingSignOut) {
    Write-Warning 'The superseded CommonIME user profile is cached for this sign-in. Sign out before testing.'
}

$registeredDlls = @(
    (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)',
    (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
) | Where-Object { $_ }
if ($registeredDlls.Count -ne 2) {
    throw "CommonIMEの登録DLL数が2ではありません: $($registeredDlls.Count)"
}

$installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME')).TrimEnd('\') + '\'
foreach ($registeredDll in $registeredDlls) {
    $fullPath = [IO.Path]::GetFullPath($registeredDll)
    if (-not $fullPath.StartsWith($installRoot, [StringComparison]::OrdinalIgnoreCase) -or
        (Split-Path -Leaf $fullPath) -cne 'CommonIme.dll') {
        throw "CommonIMEの登録先が想定外です: $fullPath"
    }
    $signature = Get-AuthenticodeSignature -FilePath $fullPath
    if ($signature.Status -ne 'Valid' -or
        $signature.SignerCertificate.Thumbprint -ne $expectedThumbprint) {
        throw "CommonIME DLLの署名を検証できません: $fullPath ($($signature.Status))"
    }
    $settingsPath = Join-Path (Split-Path -Parent $fullPath) 'CommonImeSettings.exe'
    $settingsSignature = Get-AuthenticodeSignature -FilePath $settingsPath
    if ($settingsSignature.Status -ne 'Valid' -or $settingsSignature.SignerCertificate.Thumbprint -ne $expectedThumbprint) {
        throw "CommonIME設定アプリの署名を検証できません: $settingsPath"
    }
}

$tip = '0411:{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}{64B4F15D-952C-4B68-A671-E3F9C701867B}'
$languageList = Get-WinUserLanguageList
$japanese = $languageList | Where-Object LanguageTag -EQ 'ja' | Select-Object -First 1
if (-not $japanese -or $japanese.InputMethodTips -notcontains $tip) {
    $actualTips = if ($japanese) { @($japanese.InputMethodTips) -join ', ' } else { '(日本語なし)' }
    throw "CommonIMEが現在のユーザーの日本語入力方式一覧にありません。実際の一覧: $actualTips"
}

$learningPath = Join-Path $env:LOCALAPPDATA 'CommonIME\learning.bin'
if (-not (Test-Path -LiteralPath $learningPath -PathType Leaf)) {
    throw "CommonIME学習データがありません: $learningPath"
}
$learningData = [IO.File]::ReadAllBytes($learningPath)
if ($learningData.Length -lt 8 -or
    [Text.Encoding]::ASCII.GetString($learningData, 0, 8) -ne 'CILRN001') {
    throw "CommonIME学習データの形式を確認できません: $learningPath"
}

Write-Host "CommonIMEのx64/Win32登録、署名、入力方式、学習データを確認しました: $expectedThumbprint"
