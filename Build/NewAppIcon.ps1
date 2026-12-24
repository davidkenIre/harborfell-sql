<#
.SYNOPSIS
    Renders Assets\AppIcon.ico and Assets\AppIcon.svg: a database cylinder whose side is a
    fell rising out of harbour water (issue #137).

.DESCRIPTION
    The mark keeps the database cylinder the earlier icon was built on (issue #80), so it
    still reads as a database tool, and draws the name on its side: Harborfell is a harbour
    under a fell. Above a sky-blue band, the fell's two summits; below them the harbour, its
    shore an arc parallel to the cylinder's rim, so the water reads as the inside of the
    cylinder rather than a flat stripe; the amber top is the lid, in the app's accent.

    Chosen from four drafts (a lighthouse, a fell on a tile, this, and a harbour seen from
    above). The lighthouse's beams turned to noise below 32px and the tile lost its edge on
    a dark taskbar; this one keeps its silhouette at 16px and is the closest to what users
    already know.

    One geometry, on a 16-unit grid, drives both outputs:
    - AppIcon.ico: every size is rendered at its own resolution, not scaled down from 256,
      so the small frames stay crisp. Detail is added only where it survives: 16px is the
      sky, fell, water and lid; the pale shoreline appears from 20px; the ring on the lid
      from 32px.
    - AppIcon.svg: the 256px frame as vectors, for the website, a favicon, or a size the
      .ico lacks. It is written from this script rather than edited by hand, so the two
      cannot drift apart; change the geometry here and re-run.

    The curves (the shore and the bottom rim) are drawn as polygons sampled from their
    ellipses rather than as arcs, so that DrawAppMark in SQLClient.UI\App.cpp can draw the
    16px form in the title bar from the same points with a plain polygon fill. Keep its
    constants in step with these.

    Colours were chosen for both taskbar themes: the fell is a mid brown and the water a mid
    blue, neither near-black, so the silhouette separates from a dark taskbar, and the amber
    lid carries the mark on both.

.EXAMPLE
    .\Build\NewAppIcon.ps1
#>
[CmdletBinding()]
param(
    [string]$OutFile = (Join-Path (Split-Path $PSScriptRoot -Parent) "Assets\AppIcon.ico"),
    [string]$SvgFile = (Join-Path (Split-Path $PSScriptRoot -Parent) "Assets\AppIcon.svg")
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

# Palette - the only literals to change for a re-colour.
$sky = "#3A86A8"      # the side above the fell
$fell = "#7C5433"     # the fell
$water = "#245C78"    # the harbour
$shore = "#FDE6C4"    # the shoreline (where the earlier icon had its database disc line)
$lid = "#D97706"      # the top (the app's accent family)
$ring = "#B45309"     # the ring on the lid
$sizes = 16, 20, 24, 32, 40, 48, 64, 256

# Geometry in grid units (0..16). Ellipses are centre + radii.
$cx = 8; $rx = 6.5; $ry = 2.5
$topY = 3.0          # centre of the lid
$bottomY = 13.0      # centre of the bottom rim
$shoreY = 9.8        # centre of the ellipse whose lower half is the shore
# The ridge, left edge to right edge: two summits, the right one the higher, both clear of
# the lid (its lower edge is at y 5.3 where the right summit stands). The flanks meet the
# shore above its ends, so the water takes the lower third of the side: with the shore at 11
# it was a strip under the shoreline and the fell read as a brown bowl.
$ridge = @(@(1.5, 9.5), @(5.3, 6.7), @(7.4, 8.4), @(10.2, 6.1), @(14.5, 9.1))
$ringR = @(4.1, 1.45)
$arcSteps = 24

function ArcPoints([double]$centreY, [bool]$leftToRight) {
    # The lower half of an ellipse of the cylinder's width centred at centreY.
    $pts = for ($i = 0; $i -le $arcSteps; $i++) {
        $a = [Math]::PI * $i / $arcSteps
        , @(($cx - $rx * [Math]::Cos($a)), ($centreY + $ry * [Math]::Sin($a)))
    }
    if (-not $leftToRight) { [array]::Reverse($pts) }
    return $pts   # unrolled into its points, so @(...) + @(...) joins two lists of points
}
# Fell: the ridge, then back along the shore. Water: the shore, then back along the bottom rim.
$fellShape = @($ridge) + @(ArcPoints $shoreY $false)
$waterShape = @(ArcPoints $shoreY $true) + @(ArcPoints $bottomY $false)
$shoreLine = ArcPoints $shoreY $true

function HexColor([string]$hex) { [System.Drawing.ColorTranslator]::FromHtml($hex) }

$frames = foreach ($size in $sizes) {
    $bitmap = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bitmap)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.Clear([System.Drawing.Color]::Transparent)
    # 1/16 margin at 32px and up, none below: at 16px every pixel is needed.
    $margin = if ($size -ge 32) { $size / 16 } else { 0 }
    $u = ($size - 2 * $margin) / 16
    function P([double]$v) { [float]($margin + $v * $u) }
    function D([double]$v) { [float]($v * $u) }
    # The comma keeps the typed array whole: returned bare, PowerShell unrolls it into objects
    # and DrawLines can no longer choose its PointF[] overload.
    function Pts($shape) { , [System.Drawing.PointF[]]@($shape | ForEach-Object { New-Object System.Drawing.PointF (P $_[0]), (P $_[1]) }) }

    $brush = New-Object System.Drawing.SolidBrush (HexColor $sky)
    $g.FillRectangle($brush, (P ($cx - $rx)), (P $topY), (D (2 * $rx)), (D ($bottomY - $topY)))
    $g.FillEllipse($brush, (P ($cx - $rx)), (P ($bottomY - $ry)), (D (2 * $rx)), (D (2 * $ry)))
    $brush.Dispose()
    $brush = New-Object System.Drawing.SolidBrush (HexColor $fell); $g.FillPolygon($brush, (Pts $fellShape)); $brush.Dispose()
    $brush = New-Object System.Drawing.SolidBrush (HexColor $water); $g.FillPolygon($brush, (Pts $waterShape)); $brush.Dispose()

    if ($size -ge 20) {
        # Clipped to the side: unclipped, the stroke's ends stand out past both edges.
        $outline = New-Object System.Drawing.Drawing2D.GraphicsPath
        $outline.FillMode = [System.Drawing.Drawing2D.FillMode]::Winding   # union, not the default even-odd
        $outline.AddRectangle((New-Object System.Drawing.RectangleF (P ($cx - $rx)), (P $topY), (D (2 * $rx)), (D ($bottomY - $topY))))
        $outline.AddEllipse((P ($cx - $rx)), (P ($bottomY - $ry)), (D (2 * $rx)), (D (2 * $ry)))
        $g.SetClip($outline)
        $pen = New-Object System.Drawing.Pen (HexColor $shore), ([float][Math]::Max(1, $u * 0.7))
        $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
        $g.DrawLines($pen, (Pts $shoreLine))
        $pen.Dispose()
        $g.ResetClip(); $outline.Dispose()
    }

    $brush = New-Object System.Drawing.SolidBrush (HexColor $lid)
    $g.FillEllipse($brush, (P ($cx - $rx)), (P ($topY - $ry)), (D (2 * $rx)), (D (2 * $ry)))
    $brush.Dispose()
    if ($size -ge 32) {
        $pen = New-Object System.Drawing.Pen (HexColor $ring), ([float][Math]::Max(1, $u * 0.4))
        $g.DrawEllipse($pen, (P ($cx - $ringR[0])), (P ($topY - $ringR[1])), (D (2 * $ringR[0])), (D (2 * $ringR[1])))
        $pen.Dispose()
    }
    $g.Dispose()

    $stream = New-Object System.IO.MemoryStream
    $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    [pscustomobject]@{ Size = $size; Bytes = $stream.ToArray() }
}

# ICO container with PNG-compressed frames (supported since Windows Vista).
$out = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter $out
$writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$frames.Count)
$offset = 6 + 16 * $frames.Count
foreach ($f in $frames) {
    $dim = if ($f.Size -ge 256) { 0 } else { $f.Size }
    $writer.Write([byte]$dim); $writer.Write([byte]$dim); $writer.Write([byte]0); $writer.Write([byte]0)
    $writer.Write([uint16]1); $writer.Write([uint16]32)
    $writer.Write([uint32]$f.Bytes.Length); $writer.Write([uint32]$offset)
    $offset += $f.Bytes.Length
}
foreach ($f in $frames) { $writer.Write($f.Bytes) }
$writer.Flush()
New-Item -ItemType Directory -Force -Path (Split-Path $OutFile -Parent) | Out-Null
[System.IO.File]::WriteAllBytes($OutFile, $out.ToArray())
Write-Host "Wrote $OutFile ($($frames.Count) sizes)"

# SVG: the full-detail (256px) frame, in the same 256 box with the same 1/16 margin (u = 14).
$inv = [System.Globalization.CultureInfo]::InvariantCulture
function S([double]$v) { (16 + $v * 14).ToString("0.##", $inv) }
function L([double]$v) { ($v * 14).ToString("0.##", $inv) }
function SvgPoints($shape) { ($shape | ForEach-Object { "$(S $_[0]) $(S $_[1])" }) -join " L " }
$svg = New-Object System.Text.StringBuilder
[void]$svg.AppendLine('<?xml version="1.0" encoding="UTF-8"?>')
[void]$svg.AppendLine('<!-- Harborfell SQL application mark. Generated by Build\NewAppIcon.ps1 (issue #137): edit the script, not this file. -->')
[void]$svg.AppendLine('<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256" viewBox="0 0 256 256">')
[void]$svg.AppendLine('  <clipPath id="side">')
[void]$svg.AppendLine("    <rect x=""$(S ($cx - $rx))"" y=""$(S $topY)"" width=""$(L (2 * $rx))"" height=""$(L ($bottomY - $topY))""/>")
[void]$svg.AppendLine("    <ellipse cx=""$(S $cx)"" cy=""$(S $bottomY)"" rx=""$(L $rx)"" ry=""$(L $ry)""/>")
[void]$svg.AppendLine('  </clipPath>')
[void]$svg.AppendLine("  <rect x=""$(S ($cx - $rx))"" y=""$(S $topY)"" width=""$(L (2 * $rx))"" height=""$(L ($bottomY - $topY))"" fill=""$sky""/>")
[void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $bottomY)"" rx=""$(L $rx)"" ry=""$(L $ry)"" fill=""$sky""/>")
[void]$svg.AppendLine("  <path d=""M $(SvgPoints $fellShape) Z"" fill=""$fell""/>")
[void]$svg.AppendLine("  <path d=""M $(SvgPoints $waterShape) Z"" fill=""$water""/>")
[void]$svg.AppendLine("  <path d=""M $(SvgPoints $shoreLine)"" fill=""none"" stroke=""$shore"" stroke-width=""$(L 0.7)"" stroke-linejoin=""round"" clip-path=""url(#side)""/>")
[void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $topY)"" rx=""$(L $rx)"" ry=""$(L $ry)"" fill=""$lid""/>")
[void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $topY)"" rx=""$(L $ringR[0])"" ry=""$(L $ringR[1])"" fill=""none"" stroke=""$ring"" stroke-width=""$(L 0.4)""/>")
[void]$svg.AppendLine('</svg>')
[System.IO.File]::WriteAllText($SvgFile, $svg.ToString())
Write-Host "Wrote $SvgFile"
