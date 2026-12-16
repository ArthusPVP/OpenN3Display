# SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0
# Turns Roboto Medium (Apache-2.0) into n3_ui_font.h. Only needed to change the font:
# the header is in the repository, so building the goggles programs needs no font file.
param(
    [Parameter(Mandatory = $true)][string]$Font
)
$ErrorActionPreference = 'Stop'
$Out = Join-Path $PSScriptRoot 'n3_ui_font.h'
Add-Type -AssemblyName PresentationCore, WindowsBase
$en = [Globalization.CultureInfo]::GetCultureInfo('en-US')
$face = New-Object Windows.Media.GlyphTypeface ([Uri](Resolve-Path -LiteralPath $Font).Path)
$name = "$($face.FamilyNames[$en]) $($face.FaceNames[$en])"
$licence = $face.LicenseDescriptions[$en]
if ($name -ne 'Roboto Medium' -or $licence -notmatch 'Apache License, Version 2\.0') {
    throw "Expected Roboto Medium under the Apache License 2.0, got '$name': $licence"
}
$sizes = 36, 48, 63   # three display pixels for each unit of the layout in n3_ui_draw.h
$chars = @(32..126) + 0x2039, 0x203A   # ASCII, then the single angle quotes used as arrows
$words = New-Object Collections.Generic.List[uint32]
$nibbles = 0
$tables = New-Object Text.StringBuilder
foreach ($px in $sizes) {
    [void]$tables.Append("    { /* $px px */`n")
    foreach ($c in $chars) {
        $g = $face.CharacterToGlyphMap[$c]
        $adv = [int][Math]::Round($face.AdvanceWidths[$g] * $px)
        $outline = $face.GetGlyphOutline($g, $px, $px)
        $b = $outline.Bounds
        $w = $h = $x = $y = 0
        $at = $nibbles
        if (-not $b.IsEmpty) {
            $x = [int][Math]::Floor($b.Left); $y = [int][Math]::Floor($b.Top)
            $w = [int][Math]::Ceiling($b.Right) - $x; $h = [int][Math]::Ceiling($b.Bottom) - $y
            $visual = New-Object Windows.Media.DrawingVisual
            $dc = $visual.RenderOpen()
            $dc.PushTransform((New-Object Windows.Media.TranslateTransform (-$x), (-$y)))
            $dc.DrawGeometry([Windows.Media.Brushes]::White, $null, $outline)
            $dc.Close()
            $bmp = New-Object Windows.Media.Imaging.RenderTargetBitmap $w, $h, 96, 96, ([Windows.Media.PixelFormats]::Pbgra32)
            $bmp.Render($visual)
            $data = New-Object byte[] ($w * $h * 4)
            $bmp.CopyPixels($data, $w * 4, 0)
            for ($i = 3; $i -lt $data.Length; $i += 4) {
                if ($nibbles % 8 -eq 0) { $words.Add(0) }
                $v = [uint32][Math]::Round($data[$i] / 17.0)
                $words[$words.Count - 1] = $words[$words.Count - 1] -bor ($v -shl (4 * ($nibbles % 8)))
                $nibbles++
            }
        }
        $label = if ($c -eq 92) { 'backslash' } elseif ($c -lt 127) { [string][char]$c } else { 'U+{0:X4}' -f $c }
        if ($c -eq 42 -or $c -eq 47) { $label = 'U+{0:X4}' -f $c }   # would open or close a comment
        [void]$tables.Append("        { $w, $h, $adv, $x, $y, $at }, /* $label */`n")
    }
    [void]$tables.Append("    },`n")
}
$text = New-Object Text.StringBuilder
[void]$text.Append(@"
/* SPDX-License-Identifier: Apache-2.0 */
/* Roboto Medium, $($face.VersionStrings[$en]), Copyright 2011 Google Inc. All Rights Reserved.
 * Licensed under the Apache License, Version 2.0: http://www.apache.org/licenses/LICENSE-2.0
 * Changed from the original: drawn as pixels at 36, 48 and 63 px by make_ui_font.ps1. Do not edit. */
#ifndef N3_UI_FONT_H
#define N3_UI_FONT_H
#include <stdint.h>

typedef struct {
    uint8_t w, h, adv;
    int8_t x, y;  /* top left corner from the pen position on the baseline */
    uint32_t at;  /* first of w * h coverage values, 0..15, in ui_font_bits */
} ui_glyph;
#define UI_GLYPHS $($chars.Count) /* ASCII 32..126, U+2039, U+203A */
static const ui_glyph ui_font[3][UI_GLYPHS] = {

"@)
[void]$text.Append($tables.ToString())
[void]$text.Append("};`n/* 4 bits each, lowest bits first */`nstatic const uint32_t ui_font_bits[] = {`n")
for ($i = 0; $i -lt $words.Count; $i += 10) {
    $n = [Math]::Min(10, $words.Count - $i)
    [void]$text.Append('    ' + (($words.GetRange($i, $n) | ForEach-Object { '0x{0:x},' -f $_ }) -join ' ') + "`n")
}
[void]$text.Append("};`n#endif`n")
[IO.File]::WriteAllText($Out, $text.ToString().Replace("`r`n", "`n"), (New-Object Text.UTF8Encoding $false))
Write-Host "$Out`: $($chars.Count) characters, $($words.Count * 4) bytes of pixels"
