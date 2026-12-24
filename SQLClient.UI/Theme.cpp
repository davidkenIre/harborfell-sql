#include "Theme.h"

#include <windows.h>

namespace {

// The app's accent family (see Theme.h). Light theme uses the darker shade for contrast on a
// light surface (#B45309 on white is 5:1); dark theme uses a lighter one. kAccentBase is the
// icon's side colour, used for selection tints in both themes.
constexpr uint32_t kAccentBase = 0xD97706;
constexpr uint32_t kAccentForLight = 0xB45309;
constexpr uint32_t kAccentForDark = 0xF2A33A;

}  // namespace

Color Mix(Color a, Color b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

float Luminance(Color c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }

bool SystemUsesDarkTheme() {
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return false;
    return value == 0;
}

const wchar_t* EnvironmentName(sqc::Environment e) {
    switch (e) {
        case sqc::Environment::Development: return L"Development";
        case sqc::Environment::Test: return L"Test";
        case sqc::Environment::Production: return L"Production";
        default: return L"None";
    }
}

// Toad's connection colours: the one thing that tells you, before you press F9, which server
// you are about to change. Production is the house destructive red (#C62828).
Color Theme::EnvironmentColor(sqc::Environment e) const {
    switch (e) {
        case sqc::Environment::Development: return Rgb(dark ? 0x5CB85F : 0x2E7D32);
        case sqc::Environment::Test: return Rgb(dark ? 0x64A8E8 : 0x1565C0);
        case sqc::Environment::Production: return Rgb(dark ? 0xEF5350 : 0xC62828);
        default: return textTertiary;
    }
}

Theme MakeTheme(bool dark, bool backdrop) {
    Theme t;
    t.dark = dark;
    t.backdrop = backdrop;
    const Color white = Rgb(0xFFFFFF), black = Rgb(0x000000);
    using K = sqc::TokenKind;
    auto syntax = [&](K k, Color c) { t.syntax[static_cast<int>(k)] = c; };

    if (!dark) {
        t.windowSolid = Rgb(0xF3F3F3);
        t.text = WithAlpha(black, 0.894f);
        t.textSecondary = WithAlpha(black, 0.62f);
        t.textTertiary = WithAlpha(black, 0.447f);
        t.textDisabled = WithAlpha(black, 0.361f);
        t.textOnAccent = white;
        t.textOnAccentDisabled = white;
        t.accent = Rgb(kAccentForLight);
        t.accentHover = Rgb(kAccentForLight, 0.9f);
        t.accentPressed = Rgb(kAccentForLight, 0.8f);
        t.accentDisabled = WithAlpha(black, 0.217f);
        t.accentText = Rgb(0x92400E);
        t.layer = WithAlpha(white, 0.5f);
        t.layerStroke = WithAlpha(black, 0.0578f);
        t.card = WithAlpha(white, 0.7f);
        t.cardHover = Rgb(0xF9F9F9, 0.5f);
        t.cardStroke = WithAlpha(black, 0.0578f);
        t.subtleHover = WithAlpha(black, 0.0373f);
        t.subtlePressed = WithAlpha(black, 0.0241f);
        t.navSelected = WithAlpha(black, 0.0373f);
        t.navSelectedHover = WithAlpha(black, 0.0241f);
        t.control = WithAlpha(white, 0.7f);
        t.controlHover = Rgb(0xF9F9F9, 0.5f);
        t.controlPressed = Rgb(0xF9F9F9, 0.3f);
        t.controlStroke = WithAlpha(black, 0.0578f);
        t.controlStrokeBottom = WithAlpha(black, 0.1622f);
        t.controlStrongStroke = WithAlpha(black, 0.4458f);
        t.controlAlt = WithAlpha(black, 0.0241f);
        t.inputFocused = white;
        t.divider = WithAlpha(black, 0.0803f);
        t.overlay = WithAlpha(black, 0.3f);
        t.dialog = white;
        t.dialogFooter = Rgb(0xF3F3F3);
        t.flyout = Rgb(0xFCFCFC);
        t.danger = Rgb(0xC42B1C);
        t.warning = Rgb(0x9D5D00);
        t.success = Rgb(0x0F7B0F);

        t.editor = Rgb(0xFFFFFF, 0.92f);
        t.editorGutter = Rgb(0xF7F7F7, 0.92f);
        t.editorLineNumber = Rgb(0x8A9099);
        t.editorCurrentLine = Rgb(0xFFF4E0);
        t.editorSelection = Rgb(0xADD6FF);
        syntax(K::Keyword, Rgb(0x1F4FBF));
        syntax(K::Function, Rgb(0x795E26));
        syntax(K::String, Rgb(0xA31515));
        syntax(K::Number, Rgb(0x098658));
        syntax(K::Comment, Rgb(0x5F6B76));
        syntax(K::Quoted, Rgb(0x267F99));
        syntax(K::Variable, Rgb(0x8B3FA8));
        syntax(K::Delimiter, Rgb(0xB45309));

        t.grid = Rgb(0xFFFFFF, 0.92f);
        t.gridHeader = Rgb(0xF5F5F5);
        t.gridLine = WithAlpha(black, 0.07f);
        t.gridRowNumber = Rgb(0xF7F7F7);
        t.gridNull = Rgb(0x9AA0A6);
        t.gridSelection = Rgb(0xD97706, 0.16f);
        t.gridCurrent = Rgb(0xB45309);
    } else {
        t.windowSolid = Rgb(0x202020);
        t.text = white;
        t.textSecondary = WithAlpha(white, 0.786f);
        t.textTertiary = WithAlpha(white, 0.545f);
        t.textDisabled = WithAlpha(white, 0.363f);
        t.textOnAccent = black;
        t.textOnAccentDisabled = WithAlpha(white, 0.53f);
        t.accent = Rgb(kAccentForDark);
        t.accentHover = Rgb(kAccentForDark, 0.9f);
        t.accentPressed = Rgb(kAccentForDark, 0.8f);
        t.accentDisabled = WithAlpha(white, 0.158f);
        t.accentText = Rgb(0xF8C987);
        t.layer = Rgb(0x3A3A3A, 0.3f);
        t.layerStroke = WithAlpha(black, 0.1f);
        t.card = WithAlpha(white, 0.0512f);
        t.cardHover = WithAlpha(white, 0.0837f);
        t.cardStroke = WithAlpha(black, 0.1f);
        t.subtleHover = WithAlpha(white, 0.0605f);
        t.subtlePressed = WithAlpha(white, 0.0419f);
        t.navSelected = WithAlpha(white, 0.0605f);
        t.navSelectedHover = WithAlpha(white, 0.0419f);
        t.control = WithAlpha(white, 0.0605f);
        t.controlHover = WithAlpha(white, 0.0837f);
        t.controlPressed = WithAlpha(white, 0.0326f);
        t.controlStroke = WithAlpha(white, 0.0698f);
        t.controlStrokeBottom = WithAlpha(white, 0.0930f);
        t.controlStrongStroke = WithAlpha(white, 0.5442f);
        t.controlAlt = WithAlpha(black, 0.1f);
        t.inputFocused = Rgb(0x1E1E1E, 0.7f);
        t.divider = WithAlpha(white, 0.0837f);
        t.overlay = WithAlpha(black, 0.5f);
        t.dialog = Rgb(0x2B2B2B);
        t.dialogFooter = Rgb(0x202020);
        t.flyout = Rgb(0x2C2C2C);
        t.danger = Rgb(0xC42B1C);
        t.warning = Rgb(0xFCE100);
        t.success = Rgb(0x6CCB5F);

        t.editor = Rgb(0x1E1E1E, 0.92f);
        t.editorGutter = Rgb(0x1E1E1E, 0.92f);
        t.editorLineNumber = Rgb(0x858585);
        t.editorCurrentLine = Rgb(0x2A2622);
        t.editorSelection = Rgb(0x264F78);
        syntax(K::Keyword, Rgb(0x569CD6));
        syntax(K::Function, Rgb(0xDCDCAA));
        syntax(K::String, Rgb(0xCE9178));
        syntax(K::Number, Rgb(0xB5CEA8));
        syntax(K::Comment, Rgb(0x6A9955));
        syntax(K::Quoted, Rgb(0x4EC9B0));
        syntax(K::Variable, Rgb(0xC586C0));
        syntax(K::Delimiter, Rgb(kAccentForDark));

        t.grid = Rgb(0x1E1E1E, 0.92f);
        t.gridHeader = Rgb(0x2B2B2B);
        t.gridLine = WithAlpha(white, 0.07f);
        t.gridRowNumber = Rgb(0x252525);
        t.gridNull = Rgb(0x7A7A7A);
        t.gridSelection = Rgb(0xF2A33A, 0.18f);
        t.gridCurrent = Rgb(kAccentForDark);
    }
    syntax(K::Whitespace, t.text);
    syntax(K::Newline, t.text);
    syntax(K::Identifier, t.text);
    syntax(K::Operator, t.text);
    syntax(K::Punctuation, t.text);

    t.accentSelection = WithAlpha(Rgb(kAccentBase), 0.45f);
    t.dangerHover = Mix(t.danger, black, 0.1f);
    t.dangerPressed = Mix(t.danger, black, 0.2f);
    t.closeHover = Rgb(0xC42B1C);
    t.closePressed = Rgb(0xC42B1C, 0.9f);
    return t;
}
