$ErrorActionPreference = 'Stop'
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'このスクリプトは管理者として実行してください。'
}

& (Join-Path $PSScriptRoot 'disable-current-user.ps1')

$installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME'))
$expectedRoot = [IO.Path]::GetFullPath($env:ProgramFiles).TrimEnd('\') + '\'
if (-not $installRoot.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "削除先がProgram Files配下ではありません: $installRoot"
}

$clsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$dllX64 = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
$dllX86 = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
$regsvr32X86 = Join-Path $env:WINDIR 'SysWOW64\regsvr32.exe'
$regsvr32X64 = Join-Path $env:WINDIR 'System32\regsvr32.exe'

if ($dllX86 -and (Test-Path -LiteralPath $dllX86)) {
    & $regsvr32X86 /u /s $dllX86
}
if ($dllX64 -and (Test-Path -LiteralPath $dllX64)) {
    & $regsvr32X64 /u /s $dllX64
}

if (Test-Path -LiteralPath $installRoot) {
    try {
        Remove-Item -LiteralPath $installRoot -Recurse -Force
    } catch {
        Write-Warning '一部のCommonIME DLLは実行中プロセスに読み込まれています。次回サインイン後にC:\Program Files\CommonIMEを削除してください。'
    }
}

Write-Host 'CommonIMEの登録と開発用ファイルを削除しました。'
