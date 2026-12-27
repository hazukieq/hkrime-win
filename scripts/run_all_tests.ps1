param(
  [string]$BuildDir = "C:\dev\hkrime-win\build",
  [string]$DataDir = "$env:APPDATA\hkrime",
  [switch]$SkipStress,
  [switch]$SkipSettingsUi
)

$ErrorActionPreference = "Stop"

function Resolve-Exe([string]$name) {
  $direct = Join-Path $BuildDir $name
  if (Test-Path $direct) { return $direct }
  $rel = Join-Path (Join-Path $BuildDir "Release") $name
  if (Test-Path $rel) { return $rel }
  throw "Executable not found: $name under $BuildDir"
}

function Run-Step([string]$label, [scriptblock]$cmd) {
  Write-Host "`n=== $label ===" -ForegroundColor Cyan
  & $cmd
  if ($LASTEXITCODE -ne 0) {
    throw "$label failed with exit code $LASTEXITCODE"
  }
}

$policyExe   = Resolve-Exe "hkrime_win_policy_test.exe"
$settingsExe = Resolve-Exe "hkrime_win_settings_test.exe"
$smokeExe    = Resolve-Exe "hkrime_win_smoke.exe"
$parityExe   = Resolve-Exe "hkrime_win_parity_test.exe"
$serverExe   = Resolve-Exe "HkrimeServer.exe"

Run-Step "1. Policy Unit Tests"   { & $policyExe }
Run-Step "2. Settings Config Tests" { & $settingsExe }
Run-Step "3. Core Smoke Test"     { & $smokeExe }
Run-Step "4. Isolated Parity Suite (IBus/Android Aligned)" { & $parityExe $serverExe $DataDir }

if (-not $SkipStress) {
  $stressExe = Resolve-Exe "hkrime_win_stress.exe"
  $proc = Get-Process HkrimeServer -ErrorAction SilentlyContinue
  if ($proc) {
    Run-Step "5. Live Named Pipe Stress & Fuzz Suite" { & $stressExe }
  } else {
    Write-Host "`n=== 5. Stress Suite skipped (no live HkrimeServer.exe running) ===" -ForegroundColor Yellow
  }
}

if (-not $SkipSettingsUi) {
  $node = Get-Command node -ErrorAction SilentlyContinue
  $uiScript = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) "test_settings_ui.mjs"
  if ($node -and (Test-Path $uiScript)) {
    Run-Step "6. Settings WebView UI Tests" { & node $uiScript }
  } else {
    Write-Host "`n=== 6. Settings UI Tests skipped (node not found) ===" -ForegroundColor Yellow
  }
}

$guiScript = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) "test_gui_e2e.ps1"
if (Test-Path $guiScript) {
  Run-Step "7. Interactive Desktop GUI E2E Test" { & $guiScript }
}

Write-Host "`nALL HKRIME-WIN TESTS PASSED." -ForegroundColor Green
