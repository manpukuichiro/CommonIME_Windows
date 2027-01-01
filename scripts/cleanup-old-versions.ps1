[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High')]
param(
    [ValidateRange(1, 20)]
    [int]$KeepNewest = 2
)

$ErrorActionPreference = 'Stop'
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -and
    -not $WhatIfPreference) {
    throw 'このスクリプトは管理者として実行してください。'
}

$installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME'))
$expectedRoot = [IO.Path]::GetFullPath($env:ProgramFiles).TrimEnd('\') + '\'
if (-not $installRoot.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "削除対象がProgram Files配下ではありません: $installRoot"
}

$versionsRoot = [IO.Path]::GetFullPath((Join-Path $installRoot 'versions'))
$expectedVersionsRoot = $installRoot.TrimEnd('\') + '\versions'
if (-not $versionsRoot.Equals($expectedVersionsRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "バージョン格納先を検証できません: $versionsRoot"
}
if (-not (Test-Path -LiteralPath $versionsRoot -PathType Container)) {
    Write-Host '削除対象の旧バージョンはありません。'
    return
}

$clsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
function Get-RegisteredDllPath {
    param(
        [Parameter(Mandatory = $true)]
        [Microsoft.Win32.RegistryView]$View
    )

    $baseKey = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
        [Microsoft.Win32.RegistryHive]::ClassesRoot, $View)
    try {
        $key = $baseKey.OpenSubKey("CLSID\$clsid\InprocServer32")
        if ($null -eq $key) {
            return $null
        }
        try {
            return [string]$key.GetValue(
                $null, $null,
                [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        } finally {
            $key.Dispose()
        }
    } finally {
        $baseKey.Dispose()
    }
}

function Get-VersionDirectoryFromDll {
    param([AllowNull()][string]$DllPath)

    if ([string]::IsNullOrWhiteSpace($DllPath)) {
        return $null
    }
    $fullDllPath = [IO.Path]::GetFullPath($DllPath)
    $architectureDirectory = Split-Path -Parent $fullDllPath
    $versionDirectory = Split-Path -Parent $architectureDirectory
    $parent = Split-Path -Parent $versionDirectory
    if (-not ([IO.Path]::GetFullPath($parent)).Equals(
            $versionsRoot, [StringComparison]::OrdinalIgnoreCase)) {
        return $null
    }
    return [IO.Path]::GetFullPath($versionDirectory)
}

$protected = @{}
foreach ($view in @(
    [Microsoft.Win32.RegistryView]::Registry64,
    [Microsoft.Win32.RegistryView]::Registry32
)) {
    $registeredDll = Get-RegisteredDllPath -View $view
    $registeredVersion = Get-VersionDirectoryFromDll -DllPath $registeredDll
    if ($null -ne $registeredVersion) {
        $protected[$registeredVersion.ToLowerInvariant()] = '現在レジストリに登録中'
    }
}

$versionDirectories = @(
    Get-ChildItem -LiteralPath $versionsRoot -Directory |
        Where-Object { $_.Name -match '^[0-9A-Fa-f]{16}$' } |
        Sort-Object LastWriteTime -Descending
)
foreach ($directory in ($versionDirectories | Select-Object -First $KeepNewest)) {
    $key = ([IO.Path]::GetFullPath($directory.FullName)).ToLowerInvariant()
    if (-not $protected.ContainsKey($key)) {
        $protected[$key] = "新しい$($KeepNewest)版の範囲"
    }
}

$deletedCount = 0
$skippedCount = 0
[long]$freedBytes = 0
$plannedCount = 0
[long]$plannedBytes = 0
foreach ($directory in $versionDirectories) {
    $fullPath = [IO.Path]::GetFullPath($directory.FullName)
    $parent = [IO.Path]::GetFullPath((Split-Path -Parent $fullPath))
    if (-not $parent.Equals($versionsRoot, [StringComparison]::OrdinalIgnoreCase)) {
        Write-Warning "格納先直下ではないためスキップします: $fullPath"
        $skippedCount++
        continue
    }

    $key = $fullPath.ToLowerInvariant()
    if ($protected.ContainsKey($key)) {
        Write-Host "保持: $($directory.Name) ($($protected[$key]))"
        continue
    }

    $reparsePoint = Get-ChildItem -LiteralPath $fullPath -Recurse -Force -ErrorAction SilentlyContinue |
        Where-Object { ($_.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0 } |
        Select-Object -First 1
    if (($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0 -or
        $null -ne $reparsePoint) {
        Write-Warning "再解析ポイントを含むため安全上削除しません: $fullPath"
        $skippedCount++
        continue
    }

    $sizeBefore = [long](
        (Get-ChildItem -LiteralPath $fullPath -Recurse -File -ErrorAction SilentlyContinue |
            Measure-Object Length -Sum).Sum
    )
    if (-not $PSCmdlet.ShouldProcess($fullPath, '旧CommonIMEバージョンを削除')) {
        if ($WhatIfPreference) {
            $plannedCount++
            $plannedBytes += $sizeBefore
        }
        continue
    }

    try {
        Remove-Item -LiteralPath $fullPath -Recurse -Force -ErrorAction Stop
        $freedBytes += $sizeBefore
        $deletedCount++
        Write-Host ("削除: {0} ({1:N2} MiB)" -f $directory.Name, ($sizeBefore / 1MB))
    } catch {
        $sizeAfter = if (Test-Path -LiteralPath $fullPath) {
            [long]((Get-ChildItem -LiteralPath $fullPath -Recurse -File -ErrorAction SilentlyContinue |
                Measure-Object Length -Sum).Sum)
        } else {
            0L
        }
        $freedBytes += [Math]::Max(0L, $sizeBefore - $sizeAfter)
        $skippedCount++
        Write-Warning "使用中または削除不能のため残しました: $fullPath ($($_.Exception.Message))"
    }
}

$unknownDirectories = @(
    Get-ChildItem -LiteralPath $versionsRoot -Directory |
        Where-Object { $_.Name -notmatch '^[0-9A-Fa-f]{16}$' }
)
foreach ($directory in $unknownDirectories) {
    Write-Warning "CommonIMEの版名ではないため削除しません: $($directory.FullName)"
}

if ($WhatIfPreference) {
    Write-Host ("事前確認完了: {0}版を削除予定、解放見込み {1:N2} MiB" -f
        $plannedCount, ($plannedBytes / 1MB))
} else {
    Write-Host ("クリーンアップ完了: {0}版を削除、{1}版をスキップ、解放 {2:N2} MiB" -f
        $deletedCount, $skippedCount, ($freedBytes / 1MB))
}
