# Draws res\app.ico: a green rounded square with a white bell, as PNG images from 16 to 256 px.
# Rerun after changing the design, then rebuild.
#   powershell -ExecutionPolicy Bypass -File tools\make-icon.ps1
# ASCII-only on purpose: PowerShell 5.1 reads a BOM-less .ps1 as the ANSI codepage.
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$pngs = New-Object 'System.Collections.Generic.List[byte[]]'

function P([single]$x, [single]$y) { New-Object System.Drawing.PointF ($x * $script:w), ($y * $script:w) }

foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality

    # Rounded square filling the image, corner radius ~23%.
    $script:w = [single]$s
    $w = $script:w
    $r = $w * 0.23
    $d = 2 * $r
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc(0, 0, $d, $d, 180, 90)
    $path.AddArc($w - $d, 0, $d, $d, 270, 90)
    $path.AddArc($w - $d, $w - $d, $d, $d, 0, 90)
    $path.AddArc(0, $w - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    $rect = New-Object System.Drawing.RectangleF 0, 0, $w, $w
    $top = [System.Drawing.Color]::FromArgb(255, 0x3c, 0xcf, 0x91)
    $bottom = [System.Drawing.Color]::FromArgb(255, 0x12, 0x86, 0x5c)
    $fill = New-Object System.Drawing.Drawing2D.LinearGradientBrush $rect, $top, $bottom, ([single]60)
    $g.FillPath($fill, $path)

    # Bell: a dome over straight sides that flare out at the rim, a knob on top, a clapper below.
    $white = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::White)
    $bell = New-Object System.Drawing.Drawing2D.GraphicsPath
    $bell.AddBezier((P 0.19 0.71), (P 0.27 0.68), (P 0.30 0.64), (P 0.30 0.58))
    $bell.AddLine((P 0.30 0.58), (P 0.30 0.46))
    $bell.AddBezier((P 0.30 0.46), (P 0.30 0.31), (P 0.39 0.24), (P 0.50 0.24))
    $bell.AddBezier((P 0.50 0.24), (P 0.61 0.24), (P 0.70 0.31), (P 0.70 0.46))
    $bell.AddLine((P 0.70 0.46), (P 0.70 0.58))
    $bell.AddBezier((P 0.70 0.58), (P 0.70 0.64), (P 0.73 0.68), (P 0.81 0.71))
    $bell.CloseFigure()
    $g.FillPath($white, $bell)
    $k = $w * 0.05
    $g.FillEllipse($white, $w * 0.5 - $k, $w * 0.205 - $k, 2 * $k, 2 * $k)
    $c = $w * 0.075
    $g.FillEllipse($white, $w * 0.5 - $c, $w * 0.755 - $c, 2 * $c, 2 * $c)

    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $pngs.Add($ms.ToArray())
}

# ICO: header, one 16-byte entry per image, then the PNG data.
$out = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter $out
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $px = [byte]($sizes[$i] % 256)   # 256 is written as 0
    $bw.Write($px); $bw.Write($px); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($p in $pngs) { $bw.Write($p) }
$bw.Flush()
New-Item -ItemType Directory -Force -Path (Join-Path $root "res") | Out-Null
$ico = Join-Path $root "res\app.ico"
[System.IO.File]::WriteAllBytes($ico, $out.ToArray())
Write-Host "Wrote $ico ($([math]::Round($out.Length / 1KB)) KB)"
