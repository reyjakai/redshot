# Generates a crisp multi-resolution Windows ICO (16..256px) for Redshot:
# Crimson crosshair reticle + rounded dark-crimson badge (Blood-native Greenshot aesthetic).
param(
    [string]$OutPath = "assets\redshot.ico"
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

if (-not [System.IO.Path]::IsPathRooted($OutPath)) {
    $OutPath = Join-Path (Get-Location).Path $OutPath
}
$outDir = Split-Path -Parent $OutPath
if ($outDir -and -not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Path $outDir -Force | Out-Null
}

function New-RedshotPngBytes([int]$Size) {
    $bmp = New-Object System.Drawing.Bitmap($Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)

    $s = [float]$Size
    $m = $s * 0.05
    $d = $s - 2.0 * $m
    $rad = $s * 0.22

    # Rounded square dark obsidian backing with crimson radial gradient
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc($m, $m, $rad * 2, $rad * 2, 180, 90)
    $path.AddArc($m + $d - $rad * 2, $m, $rad * 2, $rad * 2, 270, 90)
    $path.AddArc($m + $d - $rad * 2, $m + $d - $rad * 2, $rad * 2, $rad * 2, 0, 90)
    $path.AddArc($m, $m + $d - $rad * 2, $rad * 2, $rad * 2, 90, 90)
    $path.CloseFigure()

    $p0 = [System.Drawing.PointF]::new([float]$m, [float]$m)
    $p1 = [System.Drawing.PointF]::new([float]($s - $m), [float]($s - $m))
    $bgBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
        $p0,
        $p1,
        [System.Drawing.Color]::FromArgb(255, 245, 22, 58),
        [System.Drawing.Color]::FromArgb(255, 165, 8, 34)
    )
    $g.FillPath($bgBrush, $path)

    # Subtle bright top bevel
    $rimPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(90, 255, 190, 200), [Math]::Max(1.0, $s * 0.025))
    $g.DrawPath($rimPen, $path)

    # Crisp white viewfinder corner brackets + crosshair reticle
    $cx = $s * 0.5
    $cy = $s * 0.5
    $stroke = [Math]::Max(1.4, $s * 0.075)
    $wPen = New-Object System.Drawing.Pen([System.Drawing.Color]::White, $stroke)
    $wPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $wPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $wPen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round

    # Corner viewfinder L-brackets
    $b0 = [float]($s * 0.22)
    $b1 = [float]($s * 0.78)
    $arm = [float]($s * 0.14)
    $g.DrawLines($wPen, [System.Drawing.PointF[]]@(
        [System.Drawing.PointF]::new($b0, [float]($b0 + $arm)),
        [System.Drawing.PointF]::new($b0, $b0),
        [System.Drawing.PointF]::new([float]($b0 + $arm), $b0)
    ))
    $g.DrawLines($wPen, [System.Drawing.PointF[]]@(
        [System.Drawing.PointF]::new([float]($b1 - $arm), $b0),
        [System.Drawing.PointF]::new($b1, $b0),
        [System.Drawing.PointF]::new($b1, [float]($b0 + $arm))
    ))
    $g.DrawLines($wPen, [System.Drawing.PointF[]]@(
        [System.Drawing.PointF]::new($b1, [float]($b1 - $arm)),
        [System.Drawing.PointF]::new($b1, $b1),
        [System.Drawing.PointF]::new([float]($b1 - $arm), $b1)
    ))
    $g.DrawLines($wPen, [System.Drawing.PointF[]]@(
        [System.Drawing.PointF]::new([float]($b0 + $arm), $b1),
        [System.Drawing.PointF]::new($b0, $b1),
        [System.Drawing.PointF]::new($b0, [float]($b1 - $arm))
    ))

    # Center crosshair ring + dot
    $r = $s * 0.14
    $ringPen = New-Object System.Drawing.Pen([System.Drawing.Color]::White, [Math]::Max(1.2, $s * 0.06))
    $g.DrawEllipse($ringPen, $cx - $r, $cy - $r, $r * 2, $r * 2)

    $dotR = [Math]::Max(1.2, $s * 0.05)
    $dotBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::White)
    $g.FillEllipse($dotBrush, $cx - $dotR, $cy - $dotR, $dotR * 2, $dotR * 2)

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bytes = $ms.ToArray()

    $dotBrush.Dispose()
    $ringPen.Dispose()
    $wPen.Dispose()
    $rimPen.Dispose()
    $bgBrush.Dispose()
    $path.Dispose()
    $ms.Dispose()
    $g.Dispose()
    $bmp.Dispose()
    return $bytes
}

$sizes = @(16, 24, 32, 48, 64, 128, 256)
$images = @()
foreach ($sz in $sizes) {
    $images += ,@($sz, (New-RedshotPngBytes $sz))
}

$fs = [System.IO.File]::Open($OutPath, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
$bw = New-Object System.IO.BinaryWriter($fs)
$bw.Write([UInt16]0)
$bw.Write([UInt16]1)
$bw.Write([UInt16]$images.Count)

$offset = 6 + 16 * $images.Count
foreach ($entry in $images) {
    $sz = [int]$entry[0]
    $png = [byte[]]$entry[1]
    $bDim = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
    $bw.Write($bDim)
    $bw.Write($bDim)
    $bw.Write([byte]0)
    $bw.Write([byte]0)
    $bw.Write([UInt16]1)
    $bw.Write([UInt16]32)
    $bw.Write([UInt32]$png.Length)
    $bw.Write([UInt32]$offset)
    $offset += $png.Length
}
foreach ($entry in $images) {
    $bw.Write([byte[]]$entry[1])
}
$bw.Flush()
$bw.Dispose()
$fs.Dispose()

Write-Host "Generated $OutPath ($((Get-Item $OutPath).Length) bytes, $($sizes.Count) sizes)"
