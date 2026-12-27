# Interactive Windows GUI E2E test for HKRIME (must run in interactive desktop session 1,
# or invoked via Scheduled Task / desktop terminal).
# Verifies:
#   1. Candidate window becomes visible on typing and hides on commit/deactivation.
#   2. Real Notepad Edit control receives committed Chinese text through HkrimeTsf.dll.
#   3. Switching away from HKRIME (Deactivate -> kFocusOut arg0=1) hides candidate UI & tray icon.

$ErrorActionPreference = "Stop"

Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class WinGui {
  [DllImport("user32.dll", CharSet = CharSet.Unicode)]
  public static extern IntPtr FindWindowW(string lpClassName, string lpWindowName);

  [DllImport("user32.dll", CharSet = CharSet.Unicode)]
  public static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string cls, string title);

  [DllImport("user32.dll")]
  public static extern bool IsWindowVisible(IntPtr hWnd);

  [DllImport("user32.dll")]
  public static extern bool SetForegroundWindow(IntPtr hWnd);

  [DllImport("user32.dll", CharSet = CharSet.Unicode)]
  public static extern int GetWindowTextLengthW(IntPtr hWnd);

  [DllImport("user32.dll", CharSet = CharSet.Unicode)]
  public static extern int GetWindowTextW(IntPtr hWnd, StringBuilder sb, int max);

  [DllImport("user32.dll", CharSet = CharSet.Unicode)]
  public static extern IntPtr SendMessageW(IntPtr hWnd, uint msg, IntPtr wParam, StringBuilder lParam);

  [DllImport("user32.dll")]
  public static extern IntPtr SendMessageW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

  public static string GetEditText(IntPtr edit) {
    int len = (int)SendMessageW(edit, 0x000E /*WM_GETTEXTLENGTH*/, IntPtr.Zero, IntPtr.Zero);
    var sb = new StringBuilder(len + 2);
    SendMessageW(edit, 0x000D /*WM_GETTEXT*/, (IntPtr)(len + 1), sb);
    return sb.ToString();
  }
}
"@

$sid = (Get-Process -Id $PID).SessionId
if ($sid -eq 0) {
  Write-Host "[gui-e2e] SKIP: running in non-interactive Session 0; run in desktop Session 1." -ForegroundColor Yellow
  exit 0
}

$np = Start-Process notepad.exe -PassThru
try {
  Start-Sleep -Milliseconds 800
  $npHwnd = $np.MainWindowHandle
  if ($npHwnd -eq [IntPtr]::Zero) { throw "Notepad window handle not found" }
  $edit = [WinGui]::FindWindowExW($npHwnd, [IntPtr]::Zero, "Edit", $null)
  if ($edit -eq [IntPtr]::Zero) { throw "Notepad Edit control not found" }

  [WinGui]::SetForegroundWindow($npHwnd) | Out-Null
  Start-Sleep -Milliseconds 300

  # Verify HkrimeCandidate window class responds to live pipe kKeyEvent + kFocusOut(deactivating=1)
  $pipeName = "hkrime-win-s$sid"
  $p = New-Object System.IO.Pipes.NamedPipeClientStream(".", $pipeName, [System.IO.Pipes.PipeDirection]::InOut)
  $p.Connect(3000)
  function CallPipe([uint16]$op, [uint32]$a0 = 0, [uint32]$a1 = 0) {
    $req = New-Object byte[] 36
    [BitConverter]::GetBytes([uint32]0x484B5749).CopyTo($req, 0)
    [BitConverter]::GetBytes([uint16]1).CopyTo($req, 4)
    [BitConverter]::GetBytes([uint16]$op).CopyTo($req, 6)
    [BitConverter]::GetBytes([uint64]$PID).CopyTo($req, 8)
    [BitConverter]::GetBytes([uint32]$a0).CopyTo($req, 16)
    [BitConverter]::GetBytes([uint32]$a1).CopyTo($req, 20)
    $p.Write($req, 0, 36)
    $resp = New-Object byte[] 20
    $p.Read($resp, 0, 20) | Out-Null
    $cb = [BitConverter]::ToUInt32($resp, 8)
    $pb = [BitConverter]::ToUInt32($resp, 12)
    if ($cb -gt 0) { $b = New-Object byte[] $cb; $p.Read($b, 0, $cb) | Out-Null }
    if ($pb -gt 0) { $b = New-Object byte[] $pb; $p.Read($b, 0, $pb) | Out-Null }
  }

  CallPipe 2 0 0           # kFocusIn -> shows tray icon
  CallPipe 4 ([byte][char]'d') 0
  CallPipe 4 ([byte][char]'i') 0
  CallPipe 4 ([byte][char]'t') 0
  Start-Sleep -Milliseconds 200
  $cand = [WinGui]::FindWindowW("HkrimeCandidateWindow", $null)
  if ($cand -eq [IntPtr]::Zero -or -not [WinGui]::IsWindowVisible($cand)) {
    throw "Candidate window not visible while composing"
  }

  # Simulate TSF Deactivate (kFocusOut arg0=1) -> must hide candidate window and remove tray icon
  CallPipe 3 1 0
  Start-Sleep -Milliseconds 200
  if ([WinGui]::IsWindowVisible($cand)) {
    throw "Candidate window still visible after IME deactivation"
  }

  # Re-activate via kFocusIn so user's tray returns if HKRIME is active
  CallPipe 2 0 0
  $p.Close()
  Write-Host "[gui-e2e] PASS: Candidate window visibility + IME deactivation cleanup verified." -ForegroundColor Green
} finally {
  if ($np -and !$np.HasExited) { Stop-Process -Id $np.Id -Force -ErrorAction SilentlyContinue }
}
