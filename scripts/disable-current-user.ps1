$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    & $windowsPowerShell -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath
    if ($LASTEXITCODE -ne 0) {
        throw "Windows PowerShellでの入力方式削除に失敗しました: $LASTEXITCODE"
    }
    return
}

$commonImeTips = @(
    '0411:{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}{64B4F15D-952C-4B68-A671-E3F9C701867B}',
    '0411:{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}{A89F182C-DA3E-4757-9CE8-6173BA0C580A}'
)
$languageList = Get-WinUserLanguageList
$changed = $false

foreach ($language in $languageList) {
    foreach ($commonImeTip in $commonImeTips) {
        if ($language.InputMethodTips -contains $commonImeTip) {
            [void]$language.InputMethodTips.Remove($commonImeTip)
            $changed = $true
        }
    }
}

if ($changed) {
    Set-WinUserLanguageList -LanguageList $languageList -Force
    Write-Host '現在のユーザーの入力方式一覧からCommonIMEを削除しました。'
} else {
    Write-Host '現在のユーザーの入力方式一覧にCommonIMEはありません。'
}
