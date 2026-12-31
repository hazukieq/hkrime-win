param(
    [string]$BuildDir = "..\build",
    [string]$DataDir = "..\..\hkrime-builtin-schemas",
    [string]$Version = "1.6.1"
)

$ErrorActionPreference = "Stop"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not [System.IO.Path]::IsPathRooted($DataDir)) {
    $DataDir = (Resolve-Path (Join-Path $ScriptDir $DataDir)).Path
}
if (-not (Test-Path (Join-Path $DataDir "schemas\hakka.toml"))) {
    throw "Missing fixed hkrime-builtin-schemas directory at: $DataDir (never bundle from %APPDATA%\hkrime)"
}
$BuildPath = (Resolve-Path (Join-Path $ScriptDir $BuildDir)).Path
if (-not (Test-Path (Join-Path $BuildPath "HkrimeServer.exe")) -and
    (Test-Path (Join-Path $BuildPath "Release\HkrimeServer.exe"))) {
    $BuildPath = Join-Path $BuildPath "Release"
}
$StageDir = Join-Path $ScriptDir "stage"

Write-Host "==> Staging HKRIME Windows installer payload..."
if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "data") | Out-Null

foreach ($bin in @("HkrimeServer.exe", "HkrimeSettings.exe", "HkrimeTsf.dll")) {
    $src = Join-Path $BuildPath $bin
    if (-not (Test-Path $src)) { throw "Missing build artifact: $src" }
    Copy-Item -Force $src (Join-Path $StageDir $bin)
}

foreach ($sub in @("schemas", "dicts", "conv", "assoc", "translit", "ja_dicts", "models")) {
    $src = Join-Path $DataDir $sub
    if (Test-Path $src) {
        Copy-Item -Recurse -Force $src (Join-Path $StageDir "data\$sub")
        Write-Host "    Bundled data\$sub"
    } else {
        Write-Warning "Optional data directory not found: $src"
    }
}
$scoringSrc = Join-Path $DataDir "scoring_profile.toml"
if (Test-Path $scoringSrc) {
    Copy-Item -Force $scoringSrc (Join-Path $StageDir "data\scoring_profile.toml")
}

# Hard privacy guard: strip & assert zero private/personal files ever enter installer payload
$forbidden = Get-ChildItem -Recurse -File (Join-Path $StageDir "data") -ErrorAction SilentlyContinue | Where-Object {
    $_.Name -match '(?i)(personal|private|userdb|\.hkudb|hakka_nlm|bilingual_lm|neural_cache)'
}
if ($forbidden) {
    $names = ($forbidden | ForEach-Object { $_.FullName }) -join ", "
    throw "PRIVACY GUARD: Refusing to package private/personal files: $names"
}

$isccCandidates = @(
    "C:\dev\inno\ISCC.exe",
    "${env:ProgramFiles}\Inno Setup 7\ISCC.exe",
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
    "${env:ProgramFiles}\Inno Setup 6\ISCC.exe",
    "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe",
    "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
)
$iscc = $isccCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) {
    $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($cmd) { $iscc = $cmd.Source }
}
if (-not $iscc) {
    throw "Inno Setup 6 (ISCC.exe) not found. Install via: winget install JRSoftware.InnoSetup"
}

Write-Host "==> Compiling HkrimeSetup.iss with $iscc ..."
& $iscc "/DAppVersion=$Version" (Join-Path $ScriptDir "HkrimeSetup.iss")
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }

$outExe = Join-Path $ScriptDir "dist\HkrimeSetup-$Version-x64.exe"
Write-Host "==> Built installer: $outExe"
Get-Item $outExe | Format-List Name, Length, FullName
