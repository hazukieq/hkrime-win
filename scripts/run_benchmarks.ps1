param(
    [string]$BuildDir = "..\build",
    [switch]$SkipUiGate
)

$ErrorActionPreference = "Continue"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildPath = (Resolve-Path (Join-Path $ScriptDir $BuildDir)).Path
if (-not (Test-Path (Join-Path $BuildPath "hkrime_win_bench.exe")) -and
    (Test-Path (Join-Path $BuildPath "Release\hkrime_win_bench.exe"))) {
    $BuildPath = Join-Path $BuildPath "Release"
}

$cfgPath = "$env:APPDATA\hkrime\config.toml"
$statePath = "$env:APPDATA\hkrime\state.toml"
$origCfg = if (Test-Path $cfgPath) { Get-Content $cfgPath -Raw } else { $null }
$origState = if (Test-Path $statePath) { Get-Content $statePath -Raw } else { $null }

$allPass = $true

try {
    Write-Host "==> [1/4] hkrime_win_policy_test.exe"
    & (Join-Path $BuildPath "hkrime_win_policy_test.exe")
    if ($LASTEXITCODE -ne 0) { $allPass = $false; throw "policy_test failed" }

    Write-Host "`n==> [2/4] hkrime_win_smoke.exe"
    & (Join-Path $BuildPath "hkrime_win_smoke.exe")
    if ($LASTEXITCODE -ne 0) { $allPass = $false; throw "smoke test failed" }

    $serverRunning = $null -ne (Get-Process HkrimeServer -ErrorAction SilentlyContinue)
    Write-Host "`n==> [3/4] hkrime_win_bench.exe (live-ipc=$serverRunning)"
    if ($serverRunning) {
        & (Join-Path $BuildPath "hkrime_win_bench.exe") --live-ipc
    } else {
        & (Join-Path $BuildPath "hkrime_win_bench.exe")
    }
    if ($LASTEXITCODE -ne 0) { $allPass = $false; throw "bench_suite failed" }

    if (-not $SkipUiGate -and $serverRunning) {
        Write-Host "`n==> [4/4] Interactive UI & Rendering Gate"
        Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;

public static class UiGateApi {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr value);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool UpdateWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    public static IntPtr FindPidWindowByClass(uint targetPid, string targetClass) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, l) => {
            uint pid;
            GetWindowThreadProcessId(h, out pid);
            if (pid == targetPid) {
                var cls = new StringBuilder(128);
                GetClassName(h, cls, 128);
                if (cls.ToString() == targetClass) { found = h; return false; }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static long ClickDipMs(IntPtr hwnd, double dipX, double dipY) {
        uint dpi = GetDpiForWindow(hwnd);
        if (dpi == 0) dpi = 96;
        int px = (int)Math.Round(dipX * dpi / 96.0);
        int py = (int)Math.Round(dipY * dpi / 96.0);
        IntPtr lParam = (IntPtr)((py << 16) | (px & 0xFFFF));
        var sw = System.Diagnostics.Stopwatch.StartNew();
        SendMessage(hwnd, 0x0201, (IntPtr)1, lParam);
        SendMessage(hwnd, 0x0202, IntPtr.Zero, lParam);
        UpdateWindow(hwnd);
        sw.Stop();
        return sw.ElapsedMilliseconds;
    }

    public static long HoverSweepMs(IntPtr hwnd, int steps) {
        uint dpi = GetDpiForWindow(hwnd);
        if (dpi == 0) dpi = 96;
        var sw = System.Diagnostics.Stopwatch.StartNew();
        for (int i = 0; i < steps; i++) {
            double dipY = 250.0 + (i % 6) * 55.0;
            int px = (int)Math.Round(400.0 * dpi / 96.0);
            int py = (int)Math.Round(dipY * dpi / 96.0);
            SendMessage(hwnd, 0x0200, IntPtr.Zero, (IntPtr)((py << 16) | (px & 0xFFFF)));
            UpdateWindow(hwnd);
        }
        sw.Stop();
        return sw.ElapsedMilliseconds;
    }

    public static void SendIpc(string pipeName, ushort opcode, uint a0, uint a1, uint a2, uint a3) {
        using (var pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut)) {
            pipe.Connect(3000);
            byte[] req = new byte[36];
            BitConverter.GetBytes(0x484B5749u).CopyTo(req, 0);
            BitConverter.GetBytes((ushort)1).CopyTo(req, 4);
            BitConverter.GetBytes(opcode).CopyTo(req, 6);
            BitConverter.GetBytes((ulong)9999).CopyTo(req, 8);
            BitConverter.GetBytes(a0).CopyTo(req, 16);
            BitConverter.GetBytes(a1).CopyTo(req, 20);
            BitConverter.GetBytes(a2).CopyTo(req, 24);
            BitConverter.GetBytes(a3).CopyTo(req, 28);
            BitConverter.GetBytes(0u).CopyTo(req, 32);
            pipe.Write(req, 0, req.Length);
            pipe.Flush();
            byte[] resp = new byte[20];
            int got = 0;
            while (got < 20) { int r = pipe.Read(resp, got, 20 - got); if (r <= 0) break; got += r; }
            int extra = (int)(BitConverter.ToUInt32(resp, 8) + BitConverter.ToUInt32(resp, 12));
            if (extra > 0) {
                byte[] skip = new byte[extra];
                int s = 0;
                while (s < extra) { int r = pipe.Read(skip, s, extra - s); if (r <= 0) break; s += r; }
            }
        }
    }
}
"@
        [void][UiGateApi]::SetProcessDpiAwarenessContext([IntPtr](-4))
        $proc = Get-Process HkrimeServer | Select-Object -First 1
        $sid = $proc.SessionId
        $pipe = "hkrime-win-s$sid"

        # Open standalone WebView2 Settings window via IPC (PanelKind::kSettings = 4)
        [UiGateApi]::SendIpc($pipe, 9, 4, 0, 0, 0)
        Start-Sleep -Milliseconds 1200
        $settingsProc = Get-Process HkrimeSettings -ErrorAction SilentlyContinue | Select-Object -First 1
        $settingsHwnd = if ($settingsProc) {
            [UiGateApi]::FindPidWindowByClass([uint32]$settingsProc.Id, "HkrimeSettingsWebView")
        } else { [IntPtr]::Zero }
        $candHwnd = [UiGateApi]::FindPidWindowByClass([uint32]$proc.Id, "HkrimeCandidatePopup")
        if ($settingsHwnd -eq [IntPtr]::Zero -or $candHwnd -eq [IntPtr]::Zero) {
            throw "UI windows not found (settings=$settingsHwnd cand=$candHwnd)"
        }
        $settingsVis = [UiGateApi]::IsWindowVisible($settingsHwnd)
        $sr = New-Object UiGateApi+RECT
        [void][UiGateApi]::GetWindowRect($settingsHwnd, [ref]$sr)
        Write-Host "  Standalone HkrimeSettings.exe: PID=$($settingsProc.Id) Vis=$settingsVis Rect=($($sr.Left),$($sr.Top),$($sr.Right),$($sr.Bottom)) PASS=$settingsVis"

        # Close Settings window cleanly (WM_CLOSE) and verify process exits (0 resident RAM)
        [void][UiGateApi]::SendMessage($settingsHwnd, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 500
        $settingsGone = ($null -eq (Get-Process HkrimeSettings -ErrorAction SilentlyContinue))
        Write-Host "  HkrimeSettings.exe clean exit (0 resident RAM): PASS=$settingsGone"

        # Candidate popup (DirectComposition) caret + long preedit width clamp gate
        [UiGateApi]::SendIpc($pipe, 7, 600, 400, 2, 24)
        for ($i = 0; $i -lt 26; $i++) { [UiGateApi]::SendIpc($pipe, 4, 0x006B, 0, 0, 0) }
        Start-Sleep -Milliseconds 200
        $r1 = New-Object UiGateApi+RECT
        [void][UiGateApi]::GetWindowRect($candHwnd, [ref]$r1)
        $dpi = [UiGateApi]::GetDpiForWindow($candHwnd)
        if ($dpi -eq 0) { $dpi = 96 }
        $maxWpx = [Math]::Ceiling(380.0 * $dpi / 96.0) + 4
        $w1 = $r1.Right - $r1.Left
        [UiGateApi]::SendIpc($pipe, 7, 900, 600, 2, 24)
        Start-Sleep -Milliseconds 200
        $r2 = New-Object UiGateApi+RECT
        [void][UiGateApi]::GetWindowRect($candHwnd, [ref]$r2)
        [UiGateApi]::SendIpc($pipe, 4, 0xFF1B, 0, 0, 0)

        $caretOk = ([Math]::Abs($r1.Left - 600) -le 5 -and [Math]::Abs($r2.Left - 900) -le 5)
        $widthOk = ($w1 -le $maxWpx)
        Write-Host "  Candidate caret snap: ($($r1.Left),$($r1.Top)) -> ($($r2.Left),$($r2.Top)) PASS=$caretOk"
        Write-Host "  Candidate long-preedit clamp: width=${w1}px (max=${maxWpx}px @ ${dpi}dpi) PASS=$widthOk"

        if (-not ($settingsVis -and $settingsGone -and $caretOk -and $widthOk)) {
            $allPass = $false
            throw "UI gate failed"
        }
    }
}
finally {
    if ($null -ne $origCfg) { Set-Content -Path $cfgPath -Value $origCfg -NoNewline }
    if ($null -ne $origState) { Set-Content -Path $statePath -Value $origState -NoNewline }
}

if ($allPass) {
    Write-Host "`nALL BENCHMARKS & GATES PASSED."
    exit 0
} else {
    exit 1
}
