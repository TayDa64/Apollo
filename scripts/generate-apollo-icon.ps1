<#
.SYNOPSIS
    Generates Apollo's Option B transparent floating 3x3 equalizer dash icons
    with darker matching color outlines for dark title bars and light wallpapers.

.DESCRIPTION
    Uses built-in Windows .NET System.Drawing (zero external dependencies) to render:
      - juce/Resources/ApolloIcon_Small.png (32x32 RGBA PNG)
      - juce/Resources/ApolloIcon_Big.png   (512x512 RGBA PNG)
      - juce/Resources/Apollo.ico           (multi-resolution ICO with PNG frames at
                                             16, 24, 32, 48, 64, 128, 256 px)
#>
[CmdletBinding()]
param(
    [string]$OutputDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'juce\Resources')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Drawing

# Row color definitions (Option B: vibrant LED fill + darker matching outline)
$RowPalette = @(
    @{
        Name    = 'Green'
        Fill    = [System.Drawing.Color]::FromArgb(255, 34, 211, 102)   # #22D366
        Outline = [System.Drawing.Color]::FromArgb(255, 12, 102, 48)    # #0C6630
    },
    @{
        Name    = 'Yellow'
        Fill    = [System.Drawing.Color]::FromArgb(255, 250, 204, 21)   # #FACC15
        Outline = [System.Drawing.Color]::FromArgb(255, 138, 92, 0)     # #8A5C00
    },
    @{
        Name    = 'Red'
        Fill    = [System.Drawing.Color]::FromArgb(255, 244, 63, 78)    # #F43F4E
        Outline = [System.Drawing.Color]::FromArgb(255, 139, 19, 32)    # #8B1320
    }
)

function New-RoundedRectPath {
    param(
        [float]$X,
        [float]$Y,
        [float]$Width,
        [float]$Height,
        [float]$Radius
    )

    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $r = [Math]::Min($Radius, [Math]::Min($Width, $Height) * 0.5)

    if ($r -le 0.15) {
        $path.AddRectangle([System.Drawing.RectangleF]::new($X, $Y, $Width, $Height))
        return $path
    }

    $d = [float]($r * 2.0)
    $path.AddArc($X, $Y, $d, $d, 180.0, 90.0)
    $path.AddArc($X + $Width - $d, $Y, $d, $d, 270.0, 90.0)
    $path.AddArc($X + $Width - $d, $Y + $Height - $d, $d, $d, 0.0, 90.0)
    $path.AddArc($X, $Y + $Height - $d, $d, $d, 90.0, 90.0)
    $path.CloseFigure()
    return $path
}

function Blend-Color {
    param(
        [System.Drawing.Color]$ColorA,
        [System.Drawing.Color]$ColorB,
        [double]$Amount
    )
    $red   = [int][Math]::Round($ColorA.R * (1.0 - $Amount) + $ColorB.R * $Amount)
    $green = [int][Math]::Round($ColorA.G * (1.0 - $Amount) + $ColorB.G * $Amount)
    $blue  = [int][Math]::Round($ColorA.B * (1.0 - $Amount) + $ColorB.B * $Amount)
    $alpha = [int][Math]::Round($ColorA.A * (1.0 - $Amount) + $ColorB.A * $Amount)
    return [System.Drawing.Color]::FromArgb($alpha, $red, $green, $blue)
}

function New-ApolloIconBitmap {
    param(
        [int]$Size
    )

    $bmp = [System.Drawing.Bitmap]::new(
        $Size,
        $Size,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb
    )
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    try {
        $g.Clear([System.Drawing.Color]::Transparent)

        if ($Size -eq 16) {
            # Pixel-exact 16x16 rendering:
            # 3 columns x 4px wide with 1px gaps (x = 1, 6, 11 -> 14px span, 1px left/right margins)
            # 3 rows x 3px tall with 1px gaps (y = 3, 7, 11 -> bright core at y=3..12 = 10px ~62% height)
            # Top corners subtly blended toward outline for rounded cap feel; bottom row in darker matching outline
            # so every dash pops sharply on both dark title bars and light wallpapers without muddying fill.
            $colXs = @(1, 6, 11)
            $rowYs = @(3, 7, 11)

            for ($row = 0; $row -lt 3; $row++) {
                $fillColor = $RowPalette[$row].Fill
                $outlineColor = $RowPalette[$row].Outline
                $cornerColor = Blend-Color -ColorA $fillColor -ColorB $outlineColor -Amount 0.42
                $y0 = $rowYs[$row]

                foreach ($x0 in $colXs) {
                    # Top row of 4x3 dash: soft-outlined corners + bright center
                    $bmp.SetPixel($x0 + 0, $y0 + 0, $cornerColor)
                    $bmp.SetPixel($x0 + 1, $y0 + 0, $fillColor)
                    $bmp.SetPixel($x0 + 2, $y0 + 0, $fillColor)
                    $bmp.SetPixel($x0 + 3, $y0 + 0, $cornerColor)

                    # Middle row of 4x3 dash: full bright vibrant fill
                    $bmp.SetPixel($x0 + 0, $y0 + 1, $fillColor)
                    $bmp.SetPixel($x0 + 1, $y0 + 1, $fillColor)
                    $bmp.SetPixel($x0 + 2, $y0 + 1, $fillColor)
                    $bmp.SetPixel($x0 + 3, $y0 + 1, $fillColor)

                    # Bottom row of 4x3 dash: crisp darker matching outline rim
                    $bmp.SetPixel($x0 + 0, $y0 + 2, $outlineColor)
                    $bmp.SetPixel($x0 + 1, $y0 + 2, $outlineColor)
                    $bmp.SetPixel($x0 + 2, $y0 + 2, $outlineColor)
                    $bmp.SetPixel($x0 + 3, $y0 + 2, $outlineColor)
                }
            }
            return $bmp
        }

        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality

        # Geometry matching cap-height of 'A' in "Apollo" (~60% vertical span)
        $padX = [float](0.04 * $Size)
        $padY = [float](0.195 * $Size)
        $availW = [float]($Size - 2.0 * $padX)
        $availH = [float]($Size - 2.0 * $padY)

        $gapX = [float](0.095 * $availW)
        $gapY = [float](0.19 * $availH)

        $dashW = [float](($availW - 2.0 * $gapX) / 3.0)
        $dashH = [float](($availH - 2.0 * $gapY) / 3.0)
        $dashR = [float](0.30 * $dashH)

        $outlineWidth = [float][Math]::Max(1.0, $Size * 0.028)

        for ($row = 0; $row -lt 3; $row++) {
            $fillColor = $RowPalette[$row].Fill
            $outlineColor = $RowPalette[$row].Outline

            $fillBrush = [System.Drawing.SolidBrush]::new($fillColor)
            $outlinePen = [System.Drawing.Pen]::new($outlineColor, $outlineWidth)
            $outlinePen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round

            try {
                for ($col = 0; $col -lt 3; $col++) {
                    $x = [float]($padX + $col * ($dashW + $gapX))
                    $y = [float]($padY + $row * ($dashH + $gapY))

                    $path = New-RoundedRectPath -X $x -Y $y -Width $dashW -Height $dashH -Radius $dashR
                    try {
                        # 1. Vibrant LED fill
                        $g.FillPath($fillBrush, $path)

                        # 2. Subtle top LED specular sheen on >= 64px icons
                        if ($Size -ge 64) {
                            $inset = [float]($outlineWidth * 0.5)
                            $sheenX = [float]($x + $inset)
                            $sheenY = [float]($y + $inset)
                            $sheenW = [float]($dashW - 2.0 * $inset)
                            $sheenH = [float](($dashH - 2.0 * $inset) * 0.48)

                            if ($sheenW -gt 1.0 -and $sheenH -gt 1.0) {
                                # Extend gradient rect by 1px top/bottom + TileFlipXY to prevent
                                # GDI+ LinearGradientBrush edge wrap-around hairline artifact.
                                $gradRect = [System.Drawing.RectangleF]::new(
                                    $sheenX,
                                    [float]($sheenY - 1.0),
                                    $sheenW,
                                    [float]($sheenH + 2.0)
                                )
                                $sheenBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
                                    $gradRect,
                                    [System.Drawing.Color]::FromArgb(88, 255, 255, 255),
                                    [System.Drawing.Color]::FromArgb(0, 255, 255, 255),
                                    [System.Drawing.Drawing2D.LinearGradientMode]::Vertical
                                )
                                $sheenBrush.WrapMode = [System.Drawing.Drawing2D.WrapMode]::TileFlipXY
                                $sheenPath = New-RoundedRectPath `
                                    -X $sheenX `
                                    -Y $sheenY `
                                    -Width $sheenW `
                                    -Height $sheenH `
                                    -Radius ([float][Math]::Max(0.5, $dashR - $inset))
                                try {
                                    $g.FillPath($sheenBrush, $sheenPath)
                                }
                                finally {
                                    $sheenPath.Dispose()
                                    $sheenBrush.Dispose()
                                }
                            }
                        }

                        # 3. Crisp darker matching perimeter outline
                        $g.DrawPath($outlinePen, $path)
                    }
                    finally {
                        $path.Dispose()
                    }
                }
            }
            finally {
                $fillBrush.Dispose()
                $outlinePen.Dispose()
            }
        }
    }
    finally {
        $g.Dispose()
    }

    return $bmp
}

function Convert-BitmapToPngBytes {
    param(
        [System.Drawing.Bitmap]$Bitmap
    )
    $ms = [System.IO.MemoryStream]::new()
    try {
        $Bitmap.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
        return ,$ms.ToArray()
    }
    finally {
        $ms.Dispose()
    }
}

function Write-MultiResIco {
    param(
        [string]$Path,
        [int[]]$Sizes
    )

    $frames = New-Object System.Collections.Generic.List[hashtable]
    foreach ($sz in $Sizes) {
        $bmp = New-ApolloIconBitmap -Size $sz
        try {
            [byte[]]$pngBytes = Convert-BitmapToPngBytes -Bitmap $bmp
            if ($pngBytes.Length -lt 32) {
                throw "PNG payload for ${sz}x${sz} unexpectedly small ($($pngBytes.Length) bytes)"
            }
            $frames.Add(@{
                Size  = $sz
                Bytes = $pngBytes
            })
        }
        finally {
            $bmp.Dispose()
        }
    }

    $fs = [System.IO.File]::Create($Path)
    $bw = [System.IO.BinaryWriter]::new($fs)
    try {
        # ICONDIR header (6 bytes)
        $bw.Write([UInt16]0)                 # idReserved
        $bw.Write([UInt16]1)                 # idType = 1 (ICO)
        $bw.Write([UInt16]$frames.Count)     # idCount

        # ICONDIRENTRY table (16 bytes each)
        $offset = [UInt32](6 + 16 * $frames.Count)
        foreach ($frame in $frames) {
            [byte[]]$payload = $frame.Bytes
            $dimByte = if ($frame.Size -ge 256) { [byte]0 } else { [byte]$frame.Size }
            $bw.Write($dimByte)                          # bWidth (0 means 256)
            $bw.Write($dimByte)                          # bHeight (0 means 256)
            $bw.Write([byte]0)                           # bColorCount
            $bw.Write([byte]0)                           # bReserved
            $bw.Write([UInt16]1)                         # wPlanes
            $bw.Write([UInt16]32)                        # wBitCount (32-bit RGBA)
            $bw.Write([UInt32]$payload.Length)           # dwBytesInRes
            $bw.Write([UInt32]$offset)                   # dwImageOffset
            $offset += [UInt32]$payload.Length
        }

        # PNG image payloads
        foreach ($frame in $frames) {
            [byte[]]$payload = $frame.Bytes
            $bw.Write($payload, 0, $payload.Length)
        }
    }
    finally {
        $bw.Dispose()
        $fs.Dispose()
    }
}

# Ensure output directory exists
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$resolvedOutDir = (Resolve-Path $OutputDir).Path

$smallPngPath = Join-Path $resolvedOutDir 'ApolloIcon_Small.png'
$bigPngPath   = Join-Path $resolvedOutDir 'ApolloIcon_Big.png'
$icoPath      = Join-Path $resolvedOutDir 'Apollo.ico'

# Generate 32x32 Small PNG
$smallBmp = New-ApolloIconBitmap -Size 32
try {
    $smallBmp.Save($smallPngPath, [System.Drawing.Imaging.ImageFormat]::Png)
}
finally {
    $smallBmp.Dispose()
}

# Generate 512x512 Big PNG
$bigBmp = New-ApolloIconBitmap -Size 512
try {
    $bigBmp.Save($bigPngPath, [System.Drawing.Imaging.ImageFormat]::Png)
}
finally {
    $bigBmp.Dispose()
}

# Generate multi-resolution ICO (16, 24, 32, 48, 64, 128, 256)
$icoSizes = @(16, 24, 32, 48, 64, 128, 256)
Write-MultiResIco -Path $icoPath -Sizes $icoSizes

Write-Output "Generated Apollo icons:"
Write-Output ("  {0} ({1} bytes, 32x32)" -f $smallPngPath, (Get-Item $smallPngPath).Length)
Write-Output ("  {0} ({1} bytes, 512x512)" -f $bigPngPath, (Get-Item $bigPngPath).Length)
Write-Output ("  {0} ({1} bytes, frames: {2})" -f $icoPath, (Get-Item $icoPath).Length, ($icoSizes -join ','))
