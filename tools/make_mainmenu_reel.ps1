<#
make_mainmenu_reel.ps1 - pack captured game screenshots into the looping centre
clip used by the port's four-corner main menu (port/gui/MainMenuOverlay.cpp).

Input frames are PNG screenshots written by the game with SSB64_SCREENSHOT_DIR
/ SSB64_SCREENSHOT_FRAMES (for example of an opening-movie scene). Each frame
is centre-cropped to a square, scaled to -Size pixels, and stored as RGBA with
a 36-byte header:

    char     magic[8] = "SSB64RL1"
    uint32   version  = 1
    uint32   width, height, fps, frameCount
    frameCount x width x height x 4 bytes RGBA

The output is generated from the user's own game run and is not part of the
source tree (see README: no copyrighted assets are shipped).

Usage:
  powershell -NoProfile -ExecutionPolicy Bypass -File tools/make_mainmenu_reel.ps1 `
      -FramesDir build/us/Release/mainmenu_capture `
      -OutFile   build/us/Release/assets/mainmenu/reel.bin `
      -SkipFrames 4 -MaxFrames 72 -Fps 15 -Size 256
#>
param(
    [Parameter(Mandatory = $true)][string]$FramesDir,
    [Parameter(Mandatory = $true)][string]$OutFile,
    [int]$Size = 256,
    [int]$MaxFrames = 72,
    [int]$Fps = 15,
    [int]$SkipFrames = 0
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$files = Get-ChildItem -Path $FramesDir -Filter 'frame_*.png' |
    Sort-Object { [int]($_.BaseName -replace 'frame_', '') } |
    Select-Object -Skip $SkipFrames -First $MaxFrames

if (-not $files -or $files.Count -eq 0) {
    Write-Error "No frame_*.png files found in $FramesDir"
    exit 1
}

$outDir = Split-Path -Parent $OutFile
if ($outDir -and -not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Path $outDir -Force | Out-Null
}

$stream = [System.IO.File]::Create($OutFile)
$writer = New-Object System.IO.BinaryWriter($stream)
$writer.Write([System.Text.Encoding]::ASCII.GetBytes('SSB64RL1'))
$writer.Write([uint32]1)
$writer.Write([uint32]$Size)
$writer.Write([uint32]$Size)
$writer.Write([uint32]$Fps)
$writer.Write([uint32]$files.Count)

$rgba = New-Object byte[] ($Size * $Size * 4)
foreach ($file in $files) {
    $src = [System.Drawing.Image]::FromFile($file.FullName)
    $side = [Math]::Min($src.Width, $src.Height)
    $sx = [int](($src.Width - $side) / 2)
    $sy = [int](($src.Height - $side) / 2)

    $bmp = New-Object System.Drawing.Bitmap($Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $dest = New-Object System.Drawing.Rectangle(0, 0, $Size, $Size)
    $g.DrawImage($src, $dest, $sx, $sy, $side, $side, [System.Drawing.GraphicsUnit]::Pixel)
    $g.Dispose()
    $src.Dispose()

    $rect = New-Object System.Drawing.Rectangle(0, 0, $Size, $Size)
    $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $stride = [Math]::Abs($data.Stride)
    $bytes = New-Object byte[] ($stride * $Size)
    [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
    $bmp.UnlockBits($data)

    # Stored as BGRA (or BGRX); keep byte order as-is so the overlay sees RGBA.
    for ($i = 0; $i -lt $Size * $Size; $i++) {
        $o = $i * 4
        $rgba[$o]     = $bytes[$o + 2]
        $rgba[$o + 1] = $bytes[$o + 1]
        $rgba[$o + 2] = $bytes[$o]
        $rgba[$o + 3] = 255
    }
    $writer.Write($rgba)
    $bmp.Dispose()
}

$writer.Dispose()
$stream.Dispose()
Write-Host "Wrote $($files.Count) frames (${Size}x${Size}) to $OutFile"
