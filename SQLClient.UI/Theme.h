#pragma once

// Colour tokens, named after (and valued from) the WinUI 3 / Fluent design tokens -
// LayerFillColorDefault, SubtleFillColorSecondary, ControlStrokeColorDefault and so on.
// Ported from DiskSpaceMap, an earlier native app, so the two look like one family; the
// translucent values are deliberate, they are composited over the Mica backdrop.
//
// Accent: one accent family per app. Harborfell SQL is amber (issue #2). Changing it is the
// kAccent* literals in Theme.cpp, plus Build\NewAppIcon.ps1's palette - never a re-theme.

#include <d2d1.h>

#include <cstdint>

#include "Engine.h"
#include "Sql.h"

using Color = D2D1_COLOR_F;

constexpr Color Rgb(uint32_t rgb, float alpha = 1.0f) {
    return {((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha};
}
constexpr Color WithAlpha(Color c, float alpha) { return {c.r, c.g, c.b, alpha}; }
Color Mix(Color a, Color b, float t);  // t = 0 -> a, 1 -> b
float Luminance(Color c);

struct Theme {
    bool dark = false;
    bool backdrop = true;  // Mica is behind the window; false = paint windowSolid ourselves

    Color windowSolid;
    Color text, textSecondary, textTertiary, textDisabled, textOnAccent, textOnAccentDisabled;
    Color accent, accentHover, accentPressed, accentDisabled, accentSelection, accentText;
    Color layer, layerStroke;
    Color card, cardHover, cardStroke;
    Color subtleHover, subtlePressed, navSelected, navSelectedHover;
    Color control, controlHover, controlPressed, controlStroke, controlStrokeBottom, controlStrongStroke;
    Color controlAlt;  // the fill of an "off" toggle track
    Color inputFocused;
    Color divider, overlay, dialog, dialogFooter, flyout;
    Color danger, dangerHover, dangerPressed, warning, success;
    Color closeHover, closePressed;

    // SQL editor. Light values are the mockup's (VS-like, so they read as SQL at a glance).
    Color editor, editorGutter, editorLineNumber, editorCurrentLine, editorSelection;
    Color syntax[static_cast<int>(sqc::TokenKind::Delimiter) + 1];

    // Results grid
    Color grid, gridHeader, gridLine, gridRowNumber, gridNull, gridSelection, gridCurrent;

    Color EnvironmentColor(sqc::Environment e) const;
};

Theme MakeTheme(bool dark, bool backdrop);
bool SystemUsesDarkTheme();
const wchar_t* EnvironmentName(sqc::Environment e);
