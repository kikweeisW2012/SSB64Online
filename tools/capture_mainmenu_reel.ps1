<#
capture_mainmenu_reel.ps1 - record a short clip from the built game and pack it
into the looping centre clip used by the port main menu.

It launches SSB64Online.exe straight into an opening-movie scene with the
screenshot environment variables (SSB64_START_SCENE, SSB64_SCREENSHOT_FRAMES,
SSB64_SCREENSHOT_DIR, SSB64_MAX_FRAMES), waits for the run to shut down, and
hands the PNG frames to make_mainmenu_reel.ps1.

The clip is generated from the user's own ROM-backed build, so reel.bin stays
a build artifact and is never checked into the source tree.

Usage (from the repository root, after building Release):
  powershell -NoProfile -ExecutionPolicy Bypass -File tools/capture_mainmenu_reel.ps1
#>
param(
    [string]$GameDir = (Join-Path $PSScriptRoot '..\build\us\Release'),
    [int]$Scene = 43,            # nSCKindOpeningClash
    [int]$FirstFrame = 16,
    [int]$LastFrame = 300,
    [int]$Step = 4,
    [int]$SkipFrames = 4,
    [int]$MaxFrames = 72,
    [int]$Fps = 15,
    [int]$Size = 256,
    [string]$OutFile = ''
)

$ErrorActionPreference = 'Stop'
$GameDir = (Resolve-Path $GameDir).Path
$exe = Join-Path $GameDir 'SSB64Online.exe'
if (-not (Test-Path $exe)) {
    Write-Error "SSB64Online.exe not found in $GameDir - build the Release target first."
    exit 1
}
if (-not $OutFile) {
    $OutFile = Join-Path $GameDir 'assets\mainmenu\reel.bin'
}

$captureDir = Join-Path $GameDir 'mainmenu_capture'
if (Test-Path $captureDir) {
    Remove-Item -Path $captureDir -Recurse -Force
}
New-Item -ItemType Directory -Path $captureDir -Force | Out-Null

$frames = @()
for ($f = $FirstFrame; $f -le $LastFrame; $f += $Step) {
    $frames += $f
}

$env:SSB64_START_SCENE = "$Scene"
$env:SSB64_SCREENSHOT_FRAMES = ($frames -join ',')
$env:SSB64_SCREENSHOT_DIR = $captureDir
$env:SSB64_MAX_FRAMES = "$($LastFrame + 8)"

try {
    Push-Location $GameDir
    Write-Host "Capturing scene $Scene frames $FirstFrame..$LastFrame step $Step ..."
    & $exe | Out-Null
    $exitCode = $LASTEXITCODE
    Pop-Location
}
finally {
    Remove-Item Env:SSB64_START_SCENE -ErrorAction SilentlyContinue
    Remove-Item Env:SSB64_SCREENSHOT_FRAMES -ErrorAction SilentlyContinue
    Remove-Item Env:SSB64_SCREENSHOT_DIR -ErrorAction SilentlyContinue
    Remove-Item Env:SSB64_MAX_FRAMES -ErrorAction SilentlyContinue
}
if ($exitCode -ne 0) {
    Write-Error "SSB64Online.exe exited with code $exitCode"
    exit 1
}

$captured = @(Get-ChildItem -Path $captureDir -Filter 'frame_*.png')
Write-Host "Captured $($captured.Count) frames in $captureDir"
if ($captured.Count -eq 0) {
    Write-Error 'The game produced no screenshots.'
    exit 1
}

& (Join-Path $PSScriptRoot 'make_mainmenu_reel.ps1') -FramesDir $captureDir -OutFile $OutFile `
    -Size $Size -MaxFrames $MaxFrames -Fps $Fps -SkipFrames $SkipFrames
