param([string]$Configuration = 'Release', [switch]$Installed)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$testRoot = Join-Path $root ('build\settings\ui-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRoot -Force | Out-Null
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class SettingsUI {
 [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
 public delegate bool EnumProc(IntPtr w, IntPtr p);
 [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr p);
 [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr w, out uint pid);
 public static IntPtr Find(uint pid) {
   IntPtr found=IntPtr.Zero;
   EnumWindows((w,p)=>{uint owner; GetWindowThreadProcessId(w,out owner); if(owner==pid){found=w;return false;}return true;},IntPtr.Zero);
   return found;
 }
 [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr w, int id);
 [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessage(IntPtr w, uint msg, IntPtr wp, IntPtr lp);
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr w, out Rect r);
 [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr w, IntPtr dc, uint flags);
 [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr w, int mode);
 [DllImport("user32.dll")] public static extern bool UpdateWindow(IntPtr w);
 [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left,Top,Right,Bottom; }
}
'@
function Control($id) { [SettingsUI]::GetDlgItem($script:window, $id) }
function Get-Selection($id) { [SettingsUI]::SendMessage((Control $id), 327, 0, 0).ToInt32() }
function Set-Selection($id, $index) { [void][SettingsUI]::SendMessage((Control $id), 334, $index, 0) }
function Click($id) { [void][SettingsUI]::SendMessage((Control $id), 245, 0, 0) }
function Assert($value, $message) { if (-not $value) { throw $message } }
function Capture($name) {
    $oldDpi = [SettingsUI]::SetThreadDpiAwarenessContext([IntPtr](-4))
    $rect = New-Object SettingsUI+Rect
    [void][SettingsUI]::GetWindowRect($script:window, [ref]$rect)
    $bitmap = New-Object Drawing.Bitmap ($rect.Right-$rect.Left), ($rect.Bottom-$rect.Top)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    $dc = $graphics.GetHdc()
    try { Assert ([SettingsUI]::PrintWindow($script:window, $dc, 2)) 'PrintWindow failed' }
    finally { $graphics.ReleaseHdc($dc) }
    $bitmap.Save((Join-Path $testRoot $name))
    $graphics.Dispose(); $bitmap.Dispose()
    [void][SettingsUI]::SetThreadDpiAwarenessContext($oldDpi)
}
$previousLocal = $env:LOCALAPPDATA
try {
    $env:LOCALAPPDATA = $testRoot
    foreach ($arch in @('x64', 'Win32')) {
        $executable = Join-Path $root "artifacts\$arch\$Configuration\CommonImeSettings.exe"
        if ($Installed) {
            $view = if ($arch -eq 'x64') { [Microsoft.Win32.RegistryView]::Registry64 } else { [Microsoft.Win32.RegistryView]::Registry32 }
            $registry = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::ClassesRoot, $view)
            $key = $registry.OpenSubKey('CLSID\{FA78F6AB-26A8-4AC3-AD80-F9ED2B60C7C9}\InprocServer32')
            try { $executable = Join-Path (Split-Path -Parent $key.GetValue('')) 'CommonImeSettings.exe' }
            finally { if ($key) { $key.Dispose() }; $registry.Dispose() }
        }
        $process = Start-Process -FilePath $executable -WindowStyle Hidden -PassThru
        try {
            [void]$process.WaitForInputIdle(10000)
            for ($i=0; $i -lt 40; $i++) {
                $process.Refresh(); $script:window = [SettingsUI]::Find($process.Id)
                if ($script:window -ne 0) { break }
                Start-Sleep -Milliseconds 100
            }
            Assert ($script:window -ne 0) 'Settings window missing'
            [void][SettingsUI]::ShowWindow($script:window, 4)
            [void][SettingsUI]::UpdateWindow($script:window)
            Start-Sleep -Milliseconds 200
            if ($arch -eq 'x64') {
                Assert ((Get-Selection 1004) -eq 1) 'Default katakana rank'
                Assert ((Get-Selection 1005) -eq 1) 'Default size'
                Capture 'defaults.png'
                foreach($id in @(1001,1002,1003,1007,1016)) { Click $id }
                Set-Selection 1004 0; Set-Selection 1005 2; Set-Selection 1006 2
                [void][SettingsUI]::SendMessage($script:window, 273, (1005 -bor (1 -shl 16)), (Control 1005))
                Click 1014
                $bytes = [IO.File]::ReadAllBytes((Join-Path $testRoot 'CommonIME\settings.bin'))
                $values = 0..8 | ForEach-Object { [BitConverter]::ToUInt32($bytes, $_*4) }
                Assert (($values -join ',') -eq '2,0,0,0,2,19,2,0,1') 'Saved settings mismatch'
                Capture 'custom.png'
            } else {
                Assert ((Get-Selection 1004) -eq 0 -and (Get-Selection 1005) -eq 2 -and (Get-Selection 1006) -eq 2) 'Cross-process settings persistence'
                foreach($id in @(1001,1002,1003,1007)) { Assert ([SettingsUI]::SendMessage((Control $id),240,0,0).ToInt32() -eq 0) 'Checkbox persistence' }
                Assert ([SettingsUI]::SendMessage((Control 1016),240,0,0).ToInt32() -eq 1) 'Live conversion checkbox persistence'
                Click 1013; Click 1014
                $bytes = [IO.File]::ReadAllBytes((Join-Path $testRoot 'CommonIME\settings.bin'))
                $values = 0..8 | ForEach-Object { [BitConverter]::ToUInt32($bytes, $_*4) }
                Assert (($values -join ',') -eq '2,1,1,1,3,15,0,1,0') 'Reset defaults mismatch'
            }
            Click 2
            Assert ($process.WaitForExit(5000)) 'Settings window did not close'
            Write-Host "PASS $arch settings controls, save, and close"
        } finally { if (-not $process.HasExited) { $process.Kill(); $process.WaitForExit() } }
    }
    Write-Host "Screenshots and isolated profile: $testRoot"
} finally { $env:LOCALAPPDATA = $previousLocal }
