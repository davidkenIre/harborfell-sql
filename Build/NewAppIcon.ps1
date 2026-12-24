<#
.SYNOPSIS
    Renders Assets\AppIcon.ico and Assets\AppIcon.svg: a cut ironbark log that is also a
    database cylinder (issue #80).

.DESCRIPTION
    The mark is a standing section of trunk. Its side is the dark, deeply furrowed bark
    ironbark is named for; its top is the cut face, amber heartwood with growth rings. The
    same silhouette is the usual "database" cylinder, and a pale band round the middle
    keeps that reading (a database drawing's disc line).

    One geometry, on the 16-unit grid the earlier placeholder used, drives both outputs:
    - AppIcon.ico: every size is rendered at its own resolution, not scaled down from 256,
      so the small frames stay crisp. Detail is added only where it survives: 16px is the
      bare silhouette (bark side, amber top); the band appears from 20px; the furrows and
      rings from 32px. Furrows drawn at 16px only blur the side.
    - AppIcon.svg: the 256px frame as vectors, for the website, a favicon, or a size the
      .ico lacks. It is written from this script rather than edited by hand, so the two
      cannot drift apart; change the geometry here and re-run.

    Colours were chosen for both taskbar themes: the bark is a mid brown, not near-black,
    so the silhouette still separates from a dark taskbar, and the amber top carries the
    mark on both. The amber family is the app's accent (issue #2). DrawAppMark in
    SQLClient.UI\App.cpp draws the 16px form in the title bar with the same colours.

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
$bark = "#7C5433"     # log side
$furrow = "#4A301E"   # bark furrows
$heart = "#D97706"    # cut face (the app's accent family)
$ring = "#B45309"     # growth rings and pith
$band = "#FDE6C4"     # the database disc line
$sizes = 16, 20, 24, 32, 40, 48, 64, 256

# Geometry in grid units (0..16). Ellipses are centre + radii.
$cx = 8; $rx = 6.5; $ry = 2.5
$topY = 3.0          # centre of the cut face
$bottomY = 13.0      # centre of the bottom edge
$bandY = 8.6         # centre of the ellipse whose lower half is the band
$rings = @(@(4.4, 1.7), @(2.4, 0.95))   # growth-ring radii (rx, ry)
$pith = @(0.55, 0.25)
# Furrows: x positions, each a gentle S so it reads as bark rather than ruled lines.
$furrows = @(3.6, 5.9, 8.4, 10.7, 12.6)
$wiggle = 0.35

function EdgeY([double]$x, [double]$centreY) {
    # The lower edge of an ellipse of the log's width centred at centreY, at x.
    $t = ($x - $cx) / $rx
    return $centreY + $ry * [Math]::Sqrt([Math]::Max(0, 1 - $t * $t))
}

function FurrowPoints([double]$x) {
    # Start just under the cut face, end at the bottom edge; two control points sway the line.
    $y0 = (EdgeY $x $topY) + 0.3
    $y1 = (EdgeY $x $bottomY) - 0.5
    $h = $y1 - $y0
    return @(@($x, $y0), @(($x + $wiggle), ($y0 + $h / 3)), @(($x - $wiggle), ($y0 + 2 * $h / 3)), @($x, $y1))
}

function HexColor([string]$hex) { [System.Drawing.ColorTranslator]::FromHtml($hex) }

$frames = foreach ($size in $sizes) {
    $bitmap = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bitmap)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.Clear([System.Drawing.Color]::Transparent)
    # 1/16 margin at 32px and up, none below, as before: at 16px every pixel is needed.
    $margin = if ($size -ge 32) { $size / 16 } else { 0 }
    $u = ($size - 2 * $margin) / 16
    function P([double]$v) { [float]($margin + $v * $u) }
    function D([double]$v) { [float]($v * $u) }

    $sideBrush = New-Object System.Drawing.SolidBrush (HexColor $bark)
    $g.FillRectangle($sideBrush, (P ($cx - $rx)), (P $topY), (D (2 * $rx)), (D ($bottomY - $topY)))
    $g.FillEllipse($sideBrush, (P ($cx - $rx)), (P ($bottomY - $ry)), (D (2 * $rx)), (D (2 * $ry)))
    $sideBrush.Dispose()

    # Furrows and band are clipped to the log's outline: unclipped, the band's stroke stood
    # out past both sides and the furrows' round caps hung below the bottom edge.
    $outline = New-Object System.Drawing.Drawing2D.GraphicsPath
    $outline.FillMode = [System.Drawing.Drawing2D.FillMode]::Winding   # union, not the default even-odd
    $outline.AddRectangle((New-Object System.Drawing.RectangleF (P ($cx - $rx)), (P $topY), (D (2 * $rx)), (D ($bottomY - $topY))))
    $outline.AddEllipse((P ($cx - $rx)), (P ($bottomY - $ry)), (D (2 * $rx)), (D (2 * $ry)))
    $g.SetClip($outline)

    if ($size -ge 32) {
        $pen = New-Object System.Drawing.Pen (HexColor $furrow), ([float][Math]::Max(1, $u * 0.45))
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
        foreach ($fx in $furrows) {
            $p = FurrowPoints $fx
            $g.DrawBezier($pen, (P $p[0][0]), (P $p[0][1]), (P $p[1][0]), (P $p[1][1]), (P $p[2][0]), (P $p[2][1]), (P $p[3][0]), (P $p[3][1]))
        }
        $pen.Dispose()
    }

    if ($size -ge 20) {
        $pen = New-Object System.Drawing.Pen (HexColor $band), ([float][Math]::Max(1, $u * 0.8))
        $g.DrawArc($pen, (P ($cx - $rx)), (P ($bandY - $ry)), (D (2 * $rx)), (D (2 * $ry)), [float]0, [float]180)
        $pen.Dispose()
    }
    $g.ResetClip(); $outline.Dispose()

    $topBrush = New-Object System.Drawing.SolidBrush (HexColor $heart)
    $g.FillEllipse($topBrush, (P ($cx - $rx)), (P ($topY - $ry)), (D (2 * $rx)), (D (2 * $ry)))
    $topBrush.Dispose()
    if ($size -ge 32) {
        $pen = New-Object System.Drawing.Pen (HexColor $ring), ([float][Math]::Max(1, $u * 0.35))
        foreach ($r in $rings) {
            $g.DrawEllipse($pen, (P ($cx - $r[0])), (P ($topY - $r[1])), (D (2 * $r[0])), (D (2 * $r[1])))
        }
        $pen.Dispose()
        $pithBrush = New-Object System.Drawing.SolidBrush (HexColor $ring)
        $g.FillEllipse($pithBrush, (P ($cx - $pith[0])), (P ($topY - $pith[1])), (D (2 * $pith[0])), (D (2 * $pith[1])))
        $pithBrush.Dispose()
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
$svg = New-Object System.Text.StringBuilder
[void]$svg.AppendLine('<?xml version="1.0" encoding="UTF-8"?>')
[void]$svg.AppendLine('<!-- Harborfell SQL application mark. Generated by Build\NewAppIcon.ps1 (issue #80): edit the script, not this file. -->')
[void]$svg.AppendLine('<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256" viewBox="0 0 256 256">')
[void]$svg.AppendLine("  <rect x=""$(S ($cx - $rx))"" y=""$(S $topY)"" width=""$(L (2 * $rx))"" height=""$(L ($bottomY - $topY))"" fill=""$bark""/>")
[void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $bottomY)"" rx=""$(L $rx)"" ry=""$(L $ry)"" fill=""$bark""/>")
[void]$svg.AppendLine('  <clipPath id="log">')
[void]$svg.AppendLine("    <rect x=""$(S ($cx - $rx))"" y=""$(S $topY)"" width=""$(L (2 * $rx))"" height=""$(L ($bottomY - $topY))""/>")
[void]$svg.AppendLine("    <ellipse cx=""$(S $cx)"" cy=""$(S $bottomY)"" rx=""$(L $rx)"" ry=""$(L $ry)""/>")
[void]$svg.AppendLine('  </clipPath>')
[void]$svg.AppendLine('  <g clip-path="url(#log)">')
[void]$svg.AppendLine("  <g fill=""none"" stroke=""$furrow"" stroke-width=""$(L 0.45)"" stroke-linecap=""round"">")
foreach ($fx in $furrows) {
    $p = FurrowPoints $fx
    [void]$svg.AppendLine("    <path d=""M $(S $p[0][0]) $(S $p[0][1]) C $(S $p[1][0]) $(S $p[1][1]) $(S $p[2][0]) $(S $p[2][1]) $(S $p[3][0]) $(S $p[3][1])""/>")
}
[void]$svg.AppendLine('  </g>')
[void]$svg.AppendLine("  <path d=""M $(S ($cx - $rx)) $(S $bandY) A $(L $rx) $(L $ry) 0 0 0 $(S ($cx + $rx)) $(S $bandY)"" fill=""none"" stroke=""$band"" stroke-width=""$(L 0.8)""/>")
[void]$svg.AppendLine('  </g>')
[void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $topY)"" rx=""$(L $rx)"" ry=""$(L $ry)"" fill=""$heart""/>")
foreach ($r in $rings) {
    [void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $topY)"" rx=""$(L $r[0])"" ry=""$(L $r[1])"" fill=""none"" stroke=""$ring"" stroke-width=""$(L 0.35)""/>")
}
[void]$svg.AppendLine("  <ellipse cx=""$(S $cx)"" cy=""$(S $topY)"" rx=""$(L $pith[0])"" ry=""$(L $pith[1])"" fill=""$ring""/>")
[void]$svg.AppendLine('</svg>')
[System.IO.File]::WriteAllText($SvgFile, $svg.ToString())
Write-Host "Wrote $SvgFile"
