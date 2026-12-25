# System-level stress & resource-leak gate for HkrimeServer.exe (Windows)
$ErrorActionPreference = "Continue"

Add-Type @"
using System;
using System.Runtime.InteropServices;
public class GuiRes {
    [DllImport("user32.dll")] public static extern uint GetGuiResources(IntPtr hProcess, uint uiFlags);
}
"@

function Get-ServerMetrics {
    $p = Get-Process HkrimeServer -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return $null }
    $gdi = [GuiRes]::GetGuiResources($p.Handle, 0)
    $usr = [GuiRes]::GetGuiResources($p.Handle, 1)
    return [PSCustomObject]@{
        Pid = $p.Id
        RssMB = [math]::Round($p.WorkingSet64 / 1MB, 2)
        Handles = $p.HandleCount
        Gdi = $gdi
        User = $usr
    }
}

$exe = "C:\dev\hkrime-win\build\hkrime_win_stress.exe"
if (-not (Test-Path $exe)) {
    Write-Host "FAIL: $exe not found. Build target hkrime_win_stress first."
    exit 1
}

$before = Get-ServerMetrics
if (-not $before) {
    Write-Host "FAIL: HkrimeServer.exe is not running in this session."
    exit 1
}
if ($before.RssMB -lt 20.0) {
    Write-Host ("WARMUP: cold server detected (RSS={0}MB), running warmup pass..." -f $before.RssMB)
    & $exe | Out-Null
    Start-Sleep -Milliseconds 300
    $before = Get-ServerMetrics
}
Write-Host ("BEFORE: PID={0} RSS={1}MB Handles={2} GDI={3} USER={4}" -f $before.Pid, $before.RssMB, $before.Handles, $before.Gdi, $before.User)

& $exe
$rc = $LASTEXITCODE
Start-Sleep -Milliseconds 300

$after = Get-ServerMetrics
if (-not $after) {
    Write-Host "FAIL: HkrimeServer.exe CRASHED during stress test!"
    exit 2
}
Write-Host ("AFTER : PID={0} RSS={1}MB Handles={2} GDI={3} USER={4}" -f $after.Pid, $after.RssMB, $after.Handles, $after.Gdi, $after.User)

if ($rc -ne 0) {
    Write-Host "FAIL: hkrime_win_stress.exe exited with code $rc"
    exit $rc
}
if ($after.Pid -ne $before.Pid) {
    Write-Host "FAIL: HkrimeServer.exe PID changed ($($before.Pid) -> $($after.Pid))"
    exit 3
}
$rssDelta = [math]::Round($after.RssMB - $before.RssMB, 2)
$hdlDelta = $after.Handles - $before.Handles
$gdiDelta = [int]$after.Gdi - [int]$before.Gdi
$usrDelta = [int]$after.User - [int]$before.User
Write-Host ("DELTA : RSS={0:+#0.##;-#0.##;0}MB Handles={1:+#0;-#0;0} GDI={2:+#0;-#0;0} USER={3:+#0;-#0;0}" -f $rssDelta, $hdlDelta, $gdiDelta, $usrDelta)

if ($rssDelta -gt 40.0) { Write-Host "FAIL: RSS leak > 40MB"; exit 4 }
if ($hdlDelta -gt 80)   { Write-Host "FAIL: Handle leak > 80"; exit 5 }
if ($gdiDelta -gt 30)   { Write-Host "FAIL: GDI object leak > 30"; exit 6 }
if ($usrDelta -gt 30)   { Write-Host "FAIL: USER object leak > 30"; exit 7 }

Write-Host "=== ALL WINDOWS STRESS GATES PASSED ==="
exit 0
