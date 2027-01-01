param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',

    [switch]$CleanupOldVersions,

    [ValidateRange(1, 20)]
    [int]$KeepNewestVersions = 2
)

$ErrorActionPreference = 'Stop'
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'このスクリプトは管理者として実行してください。'
}

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$sourceX64 = Join-Path $repositoryRoot "artifacts\x64\$Configuration\CommonIme.dll"
$sourceX86 = Join-Path $repositoryRoot "artifacts\Win32\$Configuration\CommonIme.dll"
$toolX64 = Join-Path $repositoryRoot "artifacts\x64\$Configuration\RegistrationTool.exe"
$toolX86 = Join-Path $repositoryRoot "artifacts\Win32\$Configuration\RegistrationTool.exe"
$settingsX64 = Join-Path $repositoryRoot "artifacts\x64\$Configuration\CommonImeSettings.exe"
$settingsX86 = Join-Path $repositoryRoot "artifacts\Win32\$Configuration\CommonImeSettings.exe"
if (-not (Test-Path -LiteralPath $sourceX64) -or -not (Test-Path -LiteralPath $sourceX86) -or
    -not (Test-Path -LiteralPath $toolX64) -or -not (Test-Path -LiteralPath $toolX86) -or
    -not (Test-Path -LiteralPath $settingsX64) -or -not (Test-Path -LiteralPath $settingsX86)) {
    throw 'x64/Win32のCommonIme.dllまたはRegistrationTool.exeがありません。先に scripts\build.ps1 を実行してください。'
}

foreach ($signedDll in @($sourceX64, $sourceX86, $settingsX64, $settingsX86)) {
    $signature = Get-AuthenticodeSignature -FilePath $signedDll
    $thumbprintPath = Join-Path $repositoryRoot 'build\commonime-dev-cert-thumbprint.txt'
    $expectedThumbprint = if (Test-Path -LiteralPath $thumbprintPath) {
        (Get-Content -LiteralPath $thumbprintPath -Raw).Trim()
    } else {
        ''
    }
    $hasPinnedDevelopmentSignature =
        $signature.SignerCertificate -and
        $signature.SignerCertificate.Thumbprint -eq $expectedThumbprint -and
        $signature.Status -ne 'NotSigned' -and
        $signature.Status -ne 'HashMismatch'
    if ($signature.Status -ne 'Valid' -and -not $hasPinnedDevelopmentSignature) {
        throw "CommonIME DLLの署名が有効ではありません: $signedDll ($($signature.Status))"
    }
}

$resultDirectory = Join-Path $repositoryRoot 'build'
New-Item -ItemType Directory -Force -Path $resultDirectory | Out-Null
$resultPath = Join-Path $resultDirectory 'install-dev-result.txt'
$resultLog = New-Object Text.StringBuilder

# CommonIME briefly used a replacement TSF identity. Remove that registration
# before restoring the previously verified identity so Windows has only one
# CommonIME profile to route keyboard events to.
$supersededClsid = '{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}'
$verifiedClsid = '{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}'
$commonImeInstallRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME')).TrimEnd('\') + '\'
$selfImeInstallRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'SelfIME')).TrimEnd('\') + '\'
$obsoleteRegistrations = @(
    @{
        Name = 'Win32 superseded ID'
        Tool = $toolX86
        Dll = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$supersededClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
        AllowedRoot = $commonImeInstallRoot
        ExpectedLeaf = 'CommonIme.dll'
    },
    @{
        Name = 'x64 superseded ID'
        Tool = $toolX64
        Dll = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$supersededClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
        AllowedRoot = $commonImeInstallRoot
        ExpectedLeaf = 'CommonIme.dll'
    },
    @{
        Name = 'Win32 legacy SelfIME files'
        Tool = $toolX86
        Dll = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\Wow6432Node\CLSID\$verifiedClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
        AllowedRoot = $selfImeInstallRoot
        ExpectedLeaf = 'SelfIme.dll'
        IgnoreOutsideRoot = $true
    },
    @{
        Name = 'x64 legacy SelfIME files'
        Tool = $toolX64
        Dll = (Get-ItemProperty -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$verifiedClsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
        AllowedRoot = $selfImeInstallRoot
        ExpectedLeaf = 'SelfIme.dll'
        IgnoreOutsideRoot = $true
    }
)
foreach ($obsoleteRegistration in $obsoleteRegistrations) {
    $obsoleteDll = $obsoleteRegistration.Dll
    if (-not $obsoleteDll -or -not (Test-Path -LiteralPath $obsoleteDll -PathType Leaf)) {
        continue
    }
    $obsoleteDll = [IO.Path]::GetFullPath($obsoleteDll)
    if (-not $obsoleteDll.StartsWith($obsoleteRegistration.AllowedRoot, [StringComparison]::OrdinalIgnoreCase) -or
        (Split-Path -Leaf $obsoleteDll) -cne $obsoleteRegistration.ExpectedLeaf) {
        if ($obsoleteRegistration.IgnoreOutsideRoot) {
            continue
        }
        throw "$($obsoleteRegistration.Name) の登録DLLが想定外です: $obsoleteDll"
    }
    $unregisterOutput = & $obsoleteRegistration.Tool $obsoleteDll unregister 2>&1 | Out-String
    $unregisterExitCode = $LASTEXITCODE
    [void]$resultLog.AppendLine("$($obsoleteRegistration.Name): $unregisterOutput")
    [IO.File]::WriteAllText($resultPath, $resultLog.ToString(), [Text.UTF8Encoding]::new($false))
    if ($unregisterExitCode -ne 0) {
        throw "$($obsoleteRegistration.Name) の登録解除に失敗しました。詳細: $resultPath"
    }
}

# DllUnregisterServer cannot run after an obsolete COM registration has
# already disappeared. Always remove the superseded TSF identity directly so
# empty category/profile registry skeletons cannot keep its user state alive.
foreach ($supersededCleanup in @(
    @{ Name = 'Win32 superseded TSF cleanup'; Tool = $toolX86 },
    @{ Name = 'x64 superseded TSF cleanup'; Tool = $toolX64 }
)) {
    $cleanupOutput = & $supersededCleanup.Tool remove-superseded-registration 2>&1 | Out-String
    $cleanupExitCode = $LASTEXITCODE
    [void]$resultLog.AppendLine("$($supersededCleanup.Name): $cleanupOutput")
    [IO.File]::WriteAllText($resultPath, $resultLog.ToString(), [Text.UTF8Encoding]::new($false))
    if ($cleanupExitCode -ne 0) {
        throw "$($supersededCleanup.Name) に失敗しました。詳細: $resultPath"
    }
}

$installRoot = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'CommonIME'))
$expectedRoot = [IO.Path]::GetFullPath($env:ProgramFiles).TrimEnd('\') + '\'
if (-not $installRoot.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "インストール先がProgram Files配下ではありません: $installRoot"
}

$fingerprintInput = (Get-FileHash -LiteralPath $sourceX64 -Algorithm SHA256).Hash + (Get-FileHash -LiteralPath $settingsX64 -Algorithm SHA256).Hash
$hasher = [Security.Cryptography.SHA256]::Create()
try { $buildFingerprint = ([BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($fingerprintInput)))).Replace('-', '').Substring(0, 16) } finally { $hasher.Dispose() }
$versionRoot = Join-Path $installRoot "versions\$buildFingerprint"
$targetX64 = Join-Path $versionRoot 'x64'
$targetX86 = Join-Path $versionRoot 'x86'
New-Item -ItemType Directory -Force -Path $targetX64, $targetX86 | Out-Null

function Copy-VersionFile {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Source,
        [Parameter(Mandatory = $true)]
        [string]$Destination
    )

    if (Test-Path -LiteralPath $Destination -PathType Leaf) {
        $sourceHash = (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
        $destinationHash = (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash
        if ($sourceHash -eq $destinationHash) {
            return
        }
    }
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

Copy-VersionFile -Source $sourceX64 -Destination (Join-Path $targetX64 'CommonIme.dll')
Copy-VersionFile -Source $sourceX86 -Destination (Join-Path $targetX86 'CommonIme.dll')
Copy-VersionFile -Source $settingsX64 -Destination (Join-Path $targetX64 'CommonImeSettings.exe')
Copy-VersionFile -Source $settingsX86 -Destination (Join-Path $targetX86 'CommonImeSettings.exe')

foreach ($registration in @(
    @{ Name = 'Win32'; Tool = $toolX86; Dll = (Join-Path $targetX86 'CommonIme.dll') },
    @{ Name = 'x64'; Tool = $toolX64; Dll = (Join-Path $targetX64 'CommonIme.dll') }
)) {
    $registrationTool = $registration.Tool
    $registrationDll = $registration.Dll
    $registrationOutput = & $registrationTool $registrationDll 2>&1 | Out-String
    $registrationExitCode = $LASTEXITCODE
    [void]$resultLog.AppendLine("$($registration.Name): $registrationOutput")
    [IO.File]::WriteAllText($resultPath, $resultLog.ToString(), [Text.UTF8Encoding]::new($false))
    if ($registrationExitCode -ne 0) {
        throw "$($registration.Name) DLLの登録に失敗しました。詳細: $resultPath"
    }
}

$enableProfileOutput = & $toolX64 enable-profile 2>&1 | Out-String
$enableProfileExitCode = $LASTEXITCODE
[void]$resultLog.AppendLine("Current user profile: $enableProfileOutput")
[IO.File]::WriteAllText($resultPath, $resultLog.ToString(), [Text.UTF8Encoding]::new($false))
if ($enableProfileExitCode -ne 0) {
    throw "CommonIMEのユーザープロファイル有効化に失敗しました。詳細: $resultPath"
}

Write-Host "CommonIMEをマシンへ登録しました: $versionRoot"
Write-Host '初回のみ、通常権限のPowerShellから scripts\setup-current-user.ps1 を実行してください。登録済みなら再実行は不要です。'

if ($CleanupOldVersions) {
    & (Join-Path $PSScriptRoot 'cleanup-old-versions.ps1') -KeepNewest $KeepNewestVersions -Confirm:$false
} else {
    Write-Host '旧版を整理する場合は、管理者PowerShellで scripts\cleanup-old-versions.ps1 を実行してください。'
}
