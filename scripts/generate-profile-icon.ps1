param(
    [string]$OutputPath = (Join-Path $PSScriptRoot '..\src\ImeTsf\CommonImeProfile.ico'),
    [string]$PreviewPngPath = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Drawing

function New-RoundedRectPath {
    param(
        [single]$X,
        [single]$Y,
        [single]$Width,
        [single]$Height,
        [single]$Radius
    )
    $path = [Drawing.Drawing2D.GraphicsPath]::new()
    $d = [single]($Radius * 2.0)
    $path.AddArc($X, $Y, $d, $d, 180, 90)
    $path.AddArc($X + $Width - $d, $Y, $d, $d, 270, 90)
    $path.AddArc($X + $Width - $d, $Y + $Height - $d, $d, $d, 0, 90)
    $path.AddArc($X, $Y + $Height - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

$sizes = @(16, 20, 24, 32, 48, 64, 256)
$images = foreach ($size in $sizes) {
    $bitmap = [Drawing.Bitmap]::new(
        $size,
        $size,
        [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    $tilePath = $null
    $lipPath = $null
    $bgBrush = $null
    $lipBrush = $null
    $borderPen = $null
    $textBrush = $null
    $letterPath = $null
    $fontFamily = $null
    $matrix = $null
    $stream = $null
    try {
        $graphics.Clear([Drawing.Color]::Transparent)
        $graphics.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $graphics.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $graphics.TextRenderingHint = [Drawing.Text.TextRenderingHint]::AntiAliasGridFit

        $pad = if ($size -le 20) { [single]0.5 } else { [single]([Math]::Max(1.0, $size * 0.04)) }
        $tileW = [single]($size - 2.0 * $pad)
        $tileH = [single]($size - 2.0 * $pad)
        $radius = [single]([Math]::Max(2.5, $tileW * 0.22))

        # Subtle bottom lip for keycap depth on >= 24px
        if ($size -ge 24) {
            $lipH = [single]([Math]::Max(1.5, $size * 0.055))
            $lipPath = New-RoundedRectPath -X $pad -Y $pad -Width $tileW -Height $tileH -Radius $radius
            $lipBrush = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(255, 13, 45, 34))
            $graphics.FillPath($lipBrush, $lipPath)
            $tilePath = New-RoundedRectPath -X $pad -Y $pad -Width $tileW -Height ($tileH - $lipH) -Radius $radius
        } else {
            $tilePath = New-RoundedRectPath -X $pad -Y $pad -Width $tileW -Height $tileH -Radius $radius
        }

        $topColor = [Drawing.Color]::FromArgb(255, 34, 96, 74)    # #22604A deep green
        $botColor = [Drawing.Color]::FromArgb(255, 20, 65, 49)    # #144131 forest green
        $gradRect = [Drawing.RectangleF]::new($pad, $pad, $tileW, $tileH)
        $bgBrush = [Drawing.Drawing2D.LinearGradientBrush]::new(
            $gradRect, $topColor, $botColor, [Drawing.Drawing2D.LinearGradientMode]::Vertical)
        $graphics.FillPath($bgBrush, $tilePath)

        # Subtle inner highlight border for crisp separation on dark/light taskbars
        $borderWidth = [single]([Math]::Max(1.0, $size * 0.025))
        $borderPen = [Drawing.Pen]::new([Drawing.Color]::FromArgb(46, 255, 255, 255), $borderWidth)
        $graphics.DrawPath($borderPen, $tilePath)

        # Crisp ivory-white "CI" monogram
        $textBrush = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(255, 248, 246, 240))
        $letterPath = [Drawing.Drawing2D.GraphicsPath]::new()
        $fontFamily = [Drawing.FontFamily]::new('Segoe UI')
        $emSize = if ($size -le 20) { [single]($size * 0.62) } else { [single]($size * 0.56) }
        $letterPath.AddString(
            'CI',
            $fontFamily,
            [int][Drawing.FontStyle]::Bold,
            $emSize,
            [Drawing.PointF]::new(0, 0),
            [Drawing.StringFormat]::GenericTypographic)
        $bounds = $letterPath.GetBounds()
        $faceHeight = if ($size -ge 24) { $tileH - [single]([Math]::Max(1.5, $size * 0.055)) } else { $tileH }
        $targetCenterX = $pad + $tileW / 2.0
        $targetCenterY = $pad + $faceHeight / 2.0
        $matrix = [Drawing.Drawing2D.Matrix]::new()
        $matrix.Translate(
            [single]($targetCenterX - ($bounds.X + $bounds.Width / 2.0)),
            [single]($targetCenterY - ($bounds.Y + $bounds.Height / 2.0)))
        $letterPath.Transform($matrix)
        $graphics.FillPath($textBrush, $letterPath)

        if ($size -eq 256 -and -not [string]::IsNullOrWhiteSpace($PreviewPngPath)) {
            $bitmap.Save($PreviewPngPath, [Drawing.Imaging.ImageFormat]::Png)
        }

        $stream = [IO.MemoryStream]::new()
        $bitmap.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
        [PSCustomObject]@{
            Size = $size
            Data = $stream.ToArray()
        }
    } finally {
        if ($stream) { $stream.Dispose() }
        if ($matrix) { $matrix.Dispose() }
        if ($fontFamily) { $fontFamily.Dispose() }
        if ($letterPath) { $letterPath.Dispose() }
        if ($textBrush) { $textBrush.Dispose() }
        if ($borderPen) { $borderPen.Dispose() }
        if ($bgBrush) { $bgBrush.Dispose() }
        if ($lipBrush) { $lipBrush.Dispose() }
        if ($lipPath) { $lipPath.Dispose() }
        if ($tilePath) { $tilePath.Dispose() }
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

$outputDirectory = Split-Path -Parent $OutputPath
if (-not (Test-Path -LiteralPath $outputDirectory)) {
    New-Item -ItemType Directory -Path $outputDirectory | Out-Null
}

$iconStream = [IO.MemoryStream]::new()
$writer = [IO.BinaryWriter]::new($iconStream)
try {
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$images.Count)

    $offset = 6 + 16 * $images.Count
    foreach ($image in $images) {
        $dimension = if ($image.Size -ge 256) { 0 } else { $image.Size }
        $writer.Write([byte]$dimension)
        $writer.Write([byte]$dimension)
        $writer.Write([byte]0)
        $writer.Write([byte]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$image.Data.Length)
        $writer.Write([uint32]$offset)
        $offset += $image.Data.Length
    }
    foreach ($image in $images) {
        $writer.Write([byte[]]$image.Data)
    }
    $writer.Flush()
    [IO.File]::WriteAllBytes($OutputPath, $iconStream.ToArray())
} finally {
    $writer.Dispose()
    $iconStream.Dispose()
}

Write-Output "Generated CommonIME profile icon: $OutputPath"
