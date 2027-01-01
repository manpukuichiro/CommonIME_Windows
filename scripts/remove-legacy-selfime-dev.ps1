[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High')]
param()

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop') {
    $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath)
    if ($WhatIfPreference) {
        $arguments += '-WhatIf'
    }
    & $windowsPowerShell @arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Windows PowerShellでの旧SelfIME削除に失敗しました: $LASTEXITCODE"
    }
    return
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -and
    -not $WhatIfPreference) {
    throw 'このスクリプトは管理者として実行してください。'
}

# CommonIME retains the verified SelfIME TSF identity. The input-method and COM
# registrations therefore belong to CommonIME and must not be removed here.
# Only the superseded files under Program Files\SelfIME are cleanup targets.

$installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'SelfIME'))
$expectedRoot = [IO.Path]::GetFullPath($env:ProgramFiles).TrimEnd('\') + '\'
if (-not $installRoot.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase) -or
    (Split-Path -Leaf $installRoot) -cne 'SelfIME') {
    throw "旧SelfIMEの削除先を検証できません: $installRoot"
}
if ((Test-Path -LiteralPath $installRoot -PathType Container) -and
    $PSCmdlet.ShouldProcess($installRoot, '旧SelfIME開発版を削除')) {
    try {
        Remove-Item -LiteralPath $installRoot -Recurse -Force
    } catch {
        Write-Warning "使用中の旧SelfIME DLLがあるため完全には削除できませんでした: $installRoot"
    }
}

if ($WhatIfPreference) {
    Write-Host '旧SelfIMEの削除対象確認が完了しました。変更は行っていません。'
} else {
    Write-Host '旧SelfIMEの開発用ファイルを整理しました。CommonIMEの入力方式登録と学習データは保持しています。'
}
