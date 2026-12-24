#include "Ui.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kPi = 3.14159265f;

std::wstring PickFamily(IDWriteFactory* factory, std::initializer_list<const wchar_t*> names) {
    ComPtr<IDWriteFontCollection> fonts;
    factory->GetSystemFontCollection(&fonts);
    for (const wchar_t* name : names) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (fonts && SUCCEEDED(fonts->FindFamilyName(name, &index, &exists)) && exists) return name;
    }
    return L"Segoe UI";
}

}  // namespace

std::wstring GetClipboardText(bool singleLine) {
    std::wstring text;
    if (!OpenClipboard(nullptr)) return text;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            text = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    // A single-line box: newlines and tabs become spaces rather than vanishing, so pasting a
    // column of names still separates them.
    if (singleLine) {
        while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r')) text.pop_back();
        for (auto& c : text)
            if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    }
    return text;
}

void SetClipboardText(std::wstring_view text) {
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        auto* p = static_cast<wchar_t*>(GlobalLock(h));
        std::copy(text.begin(), text.end(), p);
        p[text.size()] = 0;
        GlobalUnlock(h);
        SetClipboardData(CF_UNICODETEXT, h);
    }
    CloseClipboard();
}

Id MakeId(std::string_view name, uint64_t index) {
    uint64_t h = 1469598103934665603ull;  // FNV-1a
    for (char c : name) {
        h ^= static_cast<uint8_t>(c);
        h *= 1099511628211ull;
    }
    h ^= index + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h ? h : 1;
}

bool Ui::Initialize(IDWriteFactory* factory) {
    dwrite = factory;
    // Segoe UI Variable is the Windows 11 UI font (Task Manager uses it); Segoe Fluent Icons
    // is the Windows 11 icon font. Both fall back to their Windows 10 equivalents.
    const auto text = PickFamily(factory, {L"Segoe UI Variable Text", L"Segoe UI"});
    const auto display = PickFamily(factory, {L"Segoe UI Variable Display", L"Segoe UI"});
    const auto smallText = PickFamily(factory, {L"Segoe UI Variable Small", L"Segoe UI"});
    const auto icons = PickFamily(factory, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"});
    // Cascadia Mono ships with Windows 11 (and Terminal); Consolas is on every Windows since
    // Vista. Mono rather than Code: no ligatures turning "<=" or "!=" into glyphs in SQL.
    const auto mono = PickFamily(factory, {L"Cascadia Mono", L"Consolas"});

    struct Spec {
        const std::wstring* family;
        float size;
        DWRITE_FONT_WEIGHT weight;
        bool wrap;
        DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL;
    };
    const Spec specs[static_cast<int>(Font::Count)] = {
        {&text, 12, DWRITE_FONT_WEIGHT_REGULAR, false},    // Caption
        {&text, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD, false},  // CaptionStrong
        {&text, 14, DWRITE_FONT_WEIGHT_REGULAR, false},    // Body
        {&text, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD, false},  // BodyStrong
        {&text, 14, DWRITE_FONT_WEIGHT_REGULAR, true},     // BodyWrap
        {&text, 12, DWRITE_FONT_WEIGHT_REGULAR, true},     // CaptionWrap
        {&display, 20, DWRITE_FONT_WEIGHT_SEMI_BOLD, false},
        {&display, 28, DWRITE_FONT_WEIGHT_SEMI_BOLD, false},
        {&mono, 13, DWRITE_FONT_WEIGHT_REGULAR, false},                           // Mono
        {&mono, 13, DWRITE_FONT_WEIGHT_BOLD, false},                              // MonoStrong
        {&mono, 13, DWRITE_FONT_WEIGHT_REGULAR, false, DWRITE_FONT_STYLE_ITALIC}, // MonoItalic
        {&smallText, 13, DWRITE_FONT_WEIGHT_REGULAR, false},                      // Grid
        {&smallText, 13, DWRITE_FONT_WEIGHT_REGULAR, false, DWRITE_FONT_STYLE_ITALIC},
        {&smallText, 13, DWRITE_FONT_WEIGHT_SEMI_BOLD, false},
        {&icons, 16, DWRITE_FONT_WEIGHT_REGULAR, false},
        {&icons, 12, DWRITE_FONT_WEIGHT_REGULAR, false},
        {&icons, 24, DWRITE_FONT_WEIGHT_REGULAR, false},
        {&icons, 48, DWRITE_FONT_WEIGHT_REGULAR, false},
    };
    for (int i = 0; i < static_cast<int>(Font::Count); ++i) {
        const Spec& s = specs[i];
        if (FAILED(factory->CreateTextFormat(s.family->c_str(), nullptr, s.weight, s.style,
                                             DWRITE_FONT_STRETCH_NORMAL, s.size, L"", &formats_[i])))
            return false;
        if (s.wrap) {
            formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        } else {
            formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> ellipsis;
            factory->CreateEllipsisTrimmingSign(formats_[i].Get(), &ellipsis);
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            formats_[i]->SetTrimming(&trimming, ellipsis.Get());
        }
    }
    return true;
}

void Ui::BindDevice(ID2D1DeviceContext* context) {
    if (dc == context && brush_) return;
    dc = context;
    brush_.Reset();
    factory_.Reset();
    if (!dc) return;
    dc->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush_);
    dc->GetFactory(&factory_);
}

void Ui::ReleaseDevice() {
    brush_.Reset();
    factory_.Reset();
    dc = nullptr;
}

void Ui::BeginFrame(const Theme& t, double time) {
    theme = &t;
    now = time;
    animating_ = false;
    focusClaimed_ = false;
    overTextInputNext_ = false;
    boxesNext_.clear();
    inputsNext_.clear();
    cursorNext_ = nullptr;
    tooltip_.clear();
    layer = 0;
}

void Ui::EndFrame() {
    if (in.leftPressed && !focusClaimed_) focus = 0;  // a click on nothing in particular unfocuses
    if (in.leftReleased || !in.leftDown) active = 0;   // a release nobody claimed (widget vanished)
    overTextInput_ = overTextInputNext_;
    boxes_.swap(boxesNext_);
    inputs_.swap(inputsNext_);
    cursor_ = cursorNext_;
}

void Ui::Tooltip(std::wstring_view text) { tooltip_ = text; }

void Ui::DrawOverlays() {
    if (tooltip_.empty() || !theme) return;
    const Theme& t = *theme;
    const float w = Measure(tooltip_, Font::Caption) + 18;
    D2D1_SIZE_F size = dc->GetSize();
    float x = std::min(in.mouseX + 12, size.width - w - 4);
    float y = in.mouseY + 22;
    if (y + 28 > size.height) y = in.mouseY - 34;
    const Rect r = MakeRect(std::round(x), std::round(y), w, 26);
    FillRound(r, 4, t.flyout);
    StrokeRound(Inflate(r, -0.5f, -0.5f), 4, t.cardStroke);
    Text(tooltip_, Inflate(r, -9, 0), Font::Caption, t.text);
}

// ---------------------------------------------------------------------------------------------
// Drawing

ID2D1SolidColorBrush* Ui::Brush(Color c) {
    brush_->SetColor(c);
    return brush_.Get();
}

void Ui::Fill(const Rect& r, Color c) {
    if (c.a <= 0) return;
    dc->FillRectangle(r, Brush(c));
}

void Ui::FillRound(const Rect& r, float radius, Color c) {
    if (c.a <= 0) return;
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), Brush(c));
}

void Ui::StrokeRound(const Rect& r, float radius, Color c, float width) {
    if (c.a <= 0) return;
    dc->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), Brush(c), width);
}

void Ui::FillCircle(float cx, float cy, float radius, Color c) {
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), Brush(c));
}

void Ui::StrokeCircle(float cx, float cy, float radius, Color c, float width) {
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), Brush(c), width);
}

void Ui::Line(float x1, float y1, float x2, float y2, Color c, float width) {
    dc->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), Brush(c), width);
}

void Ui::Text(std::wstring_view text, const Rect& r, Font font, Color c, DWRITE_TEXT_ALIGNMENT align,
              DWRITE_PARAGRAPH_ALIGNMENT valign) {
    if (text.empty() || r.right <= r.left) return;
    IDWriteTextFormat* f = Format(font);
    f->SetTextAlignment(align);
    f->SetParagraphAlignment(valign);
    dc->DrawText(text.data(), static_cast<UINT32>(text.size()), f, r, Brush(c));
}

void Ui::TextVertical(std::wstring_view text, const Rect& r, Font font, Color c, DWRITE_TEXT_ALIGNMENT align) {
    if (text.empty() || r.bottom <= r.top) return;
    // Rotate 90 degrees clockwise about r's top-left corner. A point (u, v) along and across
    // the text box (left, top - width, left + height, top) then lands at (left + width - v,
    // top + u): the text runs down r, the tops of the letters facing right, as on Visual
    // Studio's side tabs. The old transform is kept and put back, so this composes with any
    // offset already in force.
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(90, D2D1::Point2F(r.left, r.top)) * old);
    Text(text, D2D1::RectF(r.left, r.top - RectWidth(r), r.left + RectHeight(r), r.top), font, c, align);
    dc->SetTransform(old);
}

float Ui::Measure(std::wstring_view text, Font font) {
    if (text.empty()) return 0;
    ComPtr<IDWriteTextLayout> layout;
    IDWriteTextFormat* f = Format(font);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (FAILED(dwrite->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), f, 10000, 1000, &layout))) return 0;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

float Ui::MeasureHeight(std::wstring_view text, Font font, float width) {
    if (text.empty()) return 0;
    ComPtr<IDWriteTextLayout> layout;
    IDWriteTextFormat* f = Format(font);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (FAILED(dwrite->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), f, width, 10000, &layout))) return 0;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return m.height;
}

void Ui::Glyph(wchar_t glyph, const Rect& r, Color c, Font font) {
    Text(std::wstring_view(&glyph, 1), r, font, c, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
}

void Ui::PushClip(const Rect& r) { dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED); }
void Ui::PopClip() { dc->PopAxisAlignedClip(); }

// ---------------------------------------------------------------------------------------------
// Interaction

bool Ui::Hovered(Id id, const Rect& r) const {
    if (layer != inputLayer) return false;
    if (active != 0 && active != id) return false;
    return Contains(r, in.mouseX, in.mouseY);
}

bool Ui::Behavior(Id id, const Rect& r, bool* hovered, bool* pressed) {
    const bool h = Hovered(id, r);
    if (h && in.leftPressed) active = id;
    bool clicked = false;
    if (active == id && in.leftReleased) {
        clicked = h;
        active = 0;
    }
    if (hovered) *hovered = h;
    if (pressed) *pressed = h && (active == id || in.leftPressed);
    return clicked;
}

// ---------------------------------------------------------------------------------------------
// Widgets

float Ui::ButtonWidth(std::wstring_view label, wchar_t glyph) {
    const float labelWidth = label.empty() ? 0 : Measure(label, Font::Body);
    const float glyphWidth = glyph ? 16.0f : 0.0f;
    const float gap = (glyph && !label.empty()) ? 8.0f : 0.0f;
    const float pad = label.empty() ? 12.0f : 12.0f;
    return std::ceil(pad + glyphWidth + gap + labelWidth + pad);
}

bool Ui::Button(Id id, const Rect& r, std::wstring_view label, wchar_t glyph, ButtonStyle style, bool enabled) {
    bool hov = false, pr = false;
    bool clicked = false;
    if (enabled) {
        clicked = Behavior(id, r, &hov, &pr);
    }
    const Theme& t = *theme;
    Color fill{0, 0, 0, 0}, ink = enabled ? t.text : t.textDisabled;
    bool stroke = false;
    switch (style) {
        case ButtonStyle::Subtle:
            fill = pr ? t.subtlePressed : hov ? t.subtleHover : Color{0, 0, 0, 0};
            if (pr) ink = t.textSecondary;
            break;
        case ButtonStyle::Standard:
            fill = pr ? t.controlPressed : hov ? t.controlHover : t.control;
            stroke = true;
            if (pr) ink = t.textSecondary;
            break;
        case ButtonStyle::Accent:
            fill = !enabled ? t.accentDisabled : pr ? t.accentPressed : hov ? t.accentHover : t.accent;
            ink = enabled ? t.textOnAccent : t.textOnAccentDisabled;
            break;
        case ButtonStyle::Danger:
            fill = !enabled ? t.accentDisabled : pr ? t.dangerPressed : hov ? t.dangerHover : t.danger;
            ink = Rgb(0xFFFFFF, enabled ? 1.0f : 0.6f);
            break;
    }
    FillRound(r, 4, fill);
    if (stroke) {
        StrokeRound(Inflate(r, -0.5f, -0.5f), 3.5f, t.controlStroke);
        // WinUI buttons have a slightly darker bottom edge, which is what makes them read as
        // raised rather than flat.
        Line(r.left + 3, r.bottom - 0.5f, r.right - 3, r.bottom - 0.5f, t.controlStrokeBottom);
    }

    const float labelWidth = label.empty() ? 0 : Measure(label, Font::Body);
    const float glyphWidth = glyph ? 16.0f : 0.0f;
    const float gap = (glyph && !label.empty()) ? 8.0f : 0.0f;
    float x = std::round(r.left + (RectWidth(r) - (labelWidth + glyphWidth + gap)) / 2);
    const float cy = (r.top + r.bottom) / 2;
    if (glyph) {
        Glyph(glyph, MakeRect(x, cy - 8, 16, 16), ink);
        x += 16 + gap;
    }
    if (!label.empty()) Text(label, D2D1::RectF(x, r.top, r.right - 4, r.bottom - 1), Font::Body, ink);
    return clicked;
}

bool Ui::Toggle(Id id, const Rect& r, bool& value) {
    bool hov = false, pr = false;
    const bool clicked = Behavior(id, r, &hov, &pr);
    if (clicked) value = !value;
    const Theme& t = *theme;
    const float cy = std::round((r.top + r.bottom) / 2);
    const Rect track = MakeRect(r.right - 40, cy - 10, 40, 20);
    Text(value ? L"On" : L"Off", D2D1::RectF(r.left, r.top, track.left - 12, r.bottom), Font::Body, t.text,
         DWRITE_TEXT_ALIGNMENT_TRAILING);
    const float knob = pr ? 7.0f : hov ? 7.0f : 6.0f;
    if (value) {
        FillRound(track, 10, pr ? t.accentPressed : hov ? t.accentHover : t.accent);
        FillCircle(track.right - 10, cy, knob, t.textOnAccent);
    } else {
        FillRound(track, 10, hov ? t.controlHover : t.controlAlt);
        StrokeRound(Inflate(track, -0.5f, -0.5f), 9.5f, t.controlStrongStroke);
        FillCircle(track.left + 10, cy, knob - 1, t.textSecondary);
    }
    return clicked;
}

bool Ui::Radio(Id id, const Rect& r, std::wstring_view label, bool selected) {
    bool hov = false, pr = false;
    const bool clicked = Behavior(id, r, &hov, &pr);
    const Theme& t = *theme;
    const float cx = r.left + 10, cy = std::round((r.top + r.bottom) / 2);
    if (selected) {
        FillCircle(cx, cy, 10, pr ? t.accentPressed : hov ? t.accentHover : t.accent);
        FillCircle(cx, cy, pr ? 3.0f : hov ? 5.0f : 4.0f, t.textOnAccent);
    } else {
        FillCircle(cx, cy, 10, hov ? t.controlHover : t.controlAlt);
        StrokeCircle(cx, cy, 9.5f, t.controlStrongStroke);
        if (pr) FillCircle(cx, cy, 5, t.textSecondary);
    }
    Text(label, D2D1::RectF(r.left + 30, r.top, r.right, r.bottom), Font::Body, t.text);
    return clicked && !selected;
}

int Ui::Segmented(Id id, const Rect& r, std::span<const std::wstring_view> options, int selected) {
    const Theme& t = *theme;
    FillRound(r, 4, t.control);
    StrokeRound(Inflate(r, -0.5f, -0.5f), 3.5f, t.controlStroke);
    const float w = RectWidth(r) / static_cast<float>(options.size());
    int result = selected;
    for (size_t i = 0; i < options.size(); ++i) {
        const Rect s = D2D1::RectF(r.left + w * i, r.top, r.left + w * (i + 1), r.bottom);
        bool hov = false, pr = false;
        if (Behavior(id + i + 1, s, &hov, &pr)) result = static_cast<int>(i);
        const bool on = static_cast<int>(i) == selected;
        if (on)
            FillRound(Inflate(s, -3, -3), 3, t.accent);
        else if (hov)
            FillRound(Inflate(s, -3, -3), 3, pr ? t.subtlePressed : t.subtleHover);
        Text(options[i], s, Font::Body, on ? t.textOnAccent : t.text, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    return result;
}

bool Ui::TextBox(Id id, const Rect& r, std::wstring& text, TextBoxState& st, std::wstring_view placeholder, wchar_t glyph,
                  bool masked, bool wrap) {
    const Theme& t = *theme;
    bool changed = false;
    boxesNext_.push_back(id);
    const bool hov = Hovered(id, r);
    if (hov) overTextInputNext_ = true;

    const float textLeft = r.left + (glyph ? 36.0f : 11.0f);
    const Rect clearRect = MakeRect(r.right - 32, r.top + 3, 28, wrap ? 28.0f : RectHeight(r) - 6);
    const bool showClear = !text.empty();
    const float textRight = r.right - (showClear ? 36.0f : 10.0f);
    st.caret = std::min(st.caret, text.size());
    st.anchor = std::min(st.anchor, text.size());

    // Wrapped: lines from textTop, scrolled by st.scroll vertically; one line: centred, scrolled sideways.
    const float textTop = r.top + 7;
    const float wrapWidth = std::max(1.0f, textRight - textLeft);
    IDWriteTextFormat* f = Format(Font::Body);
    auto makeLayout = [&] {
        ComPtr<IDWriteTextLayout> layout;
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        f->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (wrap) {
            const std::wstring& s = text;
            dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), f, wrapWidth, 100000, &layout);
            if (layout) layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            return layout;
        }
        // A password shows one bullet per character; caret positions map one to one.
        const std::wstring shown = masked ? std::wstring(text.size(), L'\u2022') : std::wstring();
        const std::wstring& s = masked ? shown : text;
        dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), f, 100000, RectHeight(r), &layout);
        return layout;
    };
    auto hitIndex = [&](float mx, float my) -> size_t {
        auto layout = makeLayout();
        if (!layout) return text.size();
        BOOL trailing = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS m{};
        if (wrap)
            layout->HitTestPoint(mx - textLeft, my - textTop + st.scroll, &trailing, &inside, &m);
        else
            layout->HitTestPoint(mx - textLeft + st.scroll, RectHeight(r) / 2, &trailing, &inside, &m);
        return std::min(text.size(), static_cast<size_t>(m.textPosition + (trailing ? m.length : 0)));
    };

    // Clear ("x") button first, so a click on it does not also move the caret.
    bool clearHover = false, clearPressed = false;
    if (showClear && Behavior(id ^ 0xC1EA5, clearRect, &clearHover, &clearPressed)) {
        text.clear();
        st.caret = st.anchor = 0;
        changed = true;
        ClaimFocus(id);
    }
    const bool overClear = showClear && Contains(clearRect, in.mouseX, in.mouseY);
    if (hov && in.leftPressed && !overClear) {
        ClaimFocus(id);
        active = id;
        st.caret = st.anchor = hitIndex(in.mouseX, in.mouseY);
        if (in.doubleClick) {
            st.anchor = 0;
            st.caret = text.size();
        }
        st.lastEdit = now;
    } else if (active == id && in.leftDown) {
        st.caret = hitIndex(in.mouseX, in.mouseY);  // drag-select
    }
    if (active == id && in.leftReleased) active = 0;

    const bool focused = focus == id && layer == inputLayer;  // a dialog over the box takes the keys
    if (focused) {
        if (hov || active == id) focusClaimed_ = focusClaimed_ || in.leftPressed;
        auto selMin = [&] { return std::min(st.caret, st.anchor); };
        auto selMax = [&] { return std::max(st.caret, st.anchor); };
        auto eraseSelection = [&] {
            if (st.caret == st.anchor) return false;
            text.erase(selMin(), selMax() - selMin());
            st.caret = st.anchor = selMin();
            changed = true;
            return true;
        };
        for (UINT key : in.keys) {
            st.lastEdit = now;
            switch (key) {
                case VK_LEFT:
                    if (st.caret != st.anchor && !in.shift)
                        st.caret = selMin();
                    else if (st.caret > 0)
                        --st.caret;
                    if (!in.shift) st.anchor = st.caret;
                    break;
                case VK_RIGHT:
                    if (st.caret != st.anchor && !in.shift)
                        st.caret = selMax();
                    else if (st.caret < text.size())
                        ++st.caret;
                    if (!in.shift) st.anchor = st.caret;
                    break;
                case VK_UP:
                case VK_DOWN:
                    // A line up or down, at the same x: only a wrapped box has lines.
                    if (wrap) {
                        if (auto layout = makeLayout()) {
                            float cx = 0, cy = 0;
                            DWRITE_HIT_TEST_METRICS cm{};
                            layout->HitTestTextPosition(static_cast<UINT32>(st.caret), FALSE, &cx, &cy, &cm);
                            const float ty = key == VK_UP ? cy - cm.height / 2 : cy + cm.height * 1.5f;
                            if (ty >= 0) {
                                BOOL trailing = FALSE, inside = FALSE;
                                DWRITE_HIT_TEST_METRICS m{};
                                layout->HitTestPoint(cx, ty, &trailing, &inside, &m);
                                st.caret = std::min(text.size(), static_cast<size_t>(m.textPosition + (trailing ? m.length : 0)));
                            } else {
                                st.caret = 0;
                            }
                            if (!in.shift) st.anchor = st.caret;
                        }
                    }
                    break;
                case VK_HOME:
                    st.caret = 0;
                    if (!in.shift) st.anchor = 0;
                    break;
                case VK_END:
                    st.caret = text.size();
                    if (!in.shift) st.anchor = st.caret;
                    break;
                case VK_BACK:
                    if (!eraseSelection() && st.caret > 0) {
                        text.erase(st.caret - 1, 1);
                        st.anchor = --st.caret;
                        changed = true;
                    }
                    break;
                case VK_DELETE:
                    if (!eraseSelection() && st.caret < text.size()) {
                        text.erase(st.caret, 1);
                        changed = true;
                    }
                    break;
                case 'A':
                    if (in.ctrl) {
                        st.anchor = 0;
                        st.caret = text.size();
                    }
                    break;
                case 'C':
                case 'X':
                    if (in.ctrl && st.caret != st.anchor && !masked) {
                        SetClipboardText(std::wstring_view(text).substr(selMin(), selMax() - selMin()));
                        if (key == 'X') eraseSelection();
                    }
                    break;
                case 'V':
                    if (in.ctrl) {
                        const std::wstring paste = GetClipboardText(true);
                        eraseSelection();
                        text.insert(st.caret, paste);
                        st.caret += paste.size();
                        st.anchor = st.caret;
                        changed = !paste.empty() || changed;
                    }
                    break;
            }
        }
        for (wchar_t c : in.chars) {
            if (c < 32 || c == 127) continue;  // control characters (Ctrl+A arrives as 0x01)
            eraseSelection();
            text.insert(st.caret, 1, c);
            st.anchor = ++st.caret;
            changed = true;
            st.lastEdit = now;
        }
    }

    // --- draw ---
    FillRound(r, 4, focused ? t.inputFocused : hov ? t.controlHover : t.control);
    StrokeRound(Inflate(r, -0.5f, -0.5f), 3.5f, t.controlStroke);
    if (focused) {
        FillRound(D2D1::RectF(r.left + 1.5f, r.bottom - 2, r.right - 1.5f, r.bottom), 1, t.accent);  // WinUI's focus underline
    } else {
        Line(r.left + 3, r.bottom - 0.5f, r.right - 3, r.bottom - 0.5f, t.controlStrongStroke);
    }
    if (glyph) Glyph(glyph, MakeRect(r.left + 10, r.top, 16, RectHeight(r)), t.textSecondary, Font::Icon);

    const Rect textRect = D2D1::RectF(textLeft - 1, r.top, textRight, r.bottom);
    if (text.empty()) {
        if (wrap)
            Text(placeholder, D2D1::RectF(textLeft, textTop - 1, textRight, r.bottom - 4), Font::BodyWrap, t.textSecondary,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        else
            Text(placeholder, D2D1::RectF(textLeft, r.top, textRight, r.bottom - 1), Font::Body, t.textSecondary);
        st.scroll = 0;
    }
    auto layout = makeLayout();
    if (layout && wrap) {
        // Keep the caret's line in view, then draw from textTop less the scroll.
        DWRITE_HIT_TEST_METRICS cm{};
        float caretX = 0, caretY = 0;
        layout->HitTestTextPosition(static_cast<UINT32>(st.caret), FALSE, &caretX, &caretY, &cm);
        // Whole lines only, so a line is never shown cut in half: as many as fit, and the scroll
        // moves a line at a time (the caret's line top is always a multiple of the line height).
        const float lineH = cm.height > 1 ? cm.height : 19.0f;
        const float visible = std::max(1.0f, std::floor((r.bottom - 4 - textTop) / lineH)) * lineH;
        if (caretY + cm.height - st.scroll > visible) st.scroll = caretY + cm.height - visible;
        if (caretY - st.scroll < 0) st.scroll = caretY;
        DWRITE_TEXT_METRICS tm{};
        layout->GetMetrics(&tm);
        st.scroll = std::clamp(st.scroll, 0.0f, std::max(0.0f, tm.height - visible));
        if (Hovered(id, r) && in.wheel != 0)
            st.scroll = std::clamp(st.scroll - (in.wheel > 0 ? lineH : -lineH), 0.0f, std::max(0.0f, tm.height - visible));
        st.scroll = std::round(st.scroll / lineH) * lineH;

        const Rect clip = D2D1::RectF(textLeft - 1, textTop, textRight, textTop + visible);
        PushClip(clip);
        if (focused && st.caret != st.anchor) {
            const size_t a = std::min(st.caret, st.anchor), b = std::max(st.caret, st.anchor);
            UINT32 count = 0;
            layout->HitTestTextRange(static_cast<UINT32>(a), static_cast<UINT32>(b - a), 0, 0, nullptr, 0, &count);
            std::vector<DWRITE_HIT_TEST_METRICS> ranges(count);
            if (count && SUCCEEDED(layout->HitTestTextRange(static_cast<UINT32>(a), static_cast<UINT32>(b - a), 0, 0,
                                                            ranges.data(), count, &count)))
                for (UINT32 i = 0; i < count; ++i)
                    Fill(MakeRect(textLeft + ranges[i].left, textTop - st.scroll + ranges[i].top, ranges[i].width,
                                  ranges[i].height),
                         t.accentSelection);
        }
        if (!text.empty()) dc->DrawTextLayout(D2D1::Point2F(textLeft, textTop - st.scroll), layout.Get(), Brush(t.text));
        const bool blinkOn = std::fmod(now - st.lastEdit, 1.06) < 0.53;
        if (focused && blinkOn) {
            const float x = std::round(textLeft + caretX) + 0.5f;
            const float y = textTop - st.scroll + caretY;
            Line(x, y + 1, x, y + cm.height - 1, t.text);
        }
        PopClip();
    } else if (layout) {
        DWRITE_HIT_TEST_METRICS cm{};
        float caretX = 0, caretY = 0;
        layout->HitTestTextPosition(static_cast<UINT32>(st.caret), FALSE, &caretX, &caretY, &cm);
        const float visible = textRight - textLeft;
        if (caretX - st.scroll > visible) st.scroll = caretX - visible;
        if (caretX - st.scroll < 0) st.scroll = caretX;
        DWRITE_TEXT_METRICS tm{};
        layout->GetMetrics(&tm);
        st.scroll = std::clamp(st.scroll, 0.0f, std::max(0.0f, tm.widthIncludingTrailingWhitespace - visible));

        PushClip(textRect);
        if (focused && st.caret != st.anchor) {
            float ax = 0, ay = 0;
            DWRITE_HIT_TEST_METRICS am{};
            layout->HitTestTextPosition(static_cast<UINT32>(st.anchor), FALSE, &ax, &ay, &am);
            const float x1 = textLeft - st.scroll + std::min(ax, caretX);
            const float x2 = textLeft - st.scroll + std::max(ax, caretX);
            Fill(D2D1::RectF(x1, r.top + 7, x2, r.bottom - 7), t.accentSelection);
        }
        if (!text.empty()) dc->DrawTextLayout(D2D1::Point2F(textLeft - st.scroll, r.top - 1), layout.Get(), Brush(t.text));
        const bool blinkOn = std::fmod(now - st.lastEdit, 1.06) < 0.53;
        if (focused && blinkOn) {
            const float x = std::round(textLeft - st.scroll + caretX) + 0.5f;
            Line(x, r.top + 8, x, r.bottom - 8, t.text);
        }
        PopClip();
    }

    if (showClear) {
        FillRound(clearRect, 4, clearPressed ? t.subtlePressed : clearHover ? t.subtleHover : Color{0, 0, 0, 0});
        Glyph(L'\uE894', clearRect, t.textSecondary, Font::IconSmall);
    }
    return changed;
}

void Ui::ProgressBar(const Rect& r, double fraction) {
    const Theme& t = *theme;
    const float cy = std::round((r.top + r.bottom) / 2);
    const float w = RectWidth(r);
    Fill(D2D1::RectF(r.left, cy - 0.5f, r.right, cy + 0.5f), WithAlpha(t.controlStrongStroke, t.dark ? 0.5f : 0.35f));
    if (fraction >= 0) {
        const float fw = static_cast<float>(std::clamp(fraction, 0.0, 1.0)) * w;
        if (fw > 0) FillRound(D2D1::RectF(r.left, cy - 1.5f, r.left + fw, cy + 1.5f), 1.5f, t.accent);
    } else {
        // Indeterminate: one segment sweeping left to right, as WinUI's ProgressBar does.
        const double phase = std::fmod(now, 1.8) / 1.8;
        const float seg = w * 0.35f;
        const float x = r.left - seg + static_cast<float>(phase) * (w + seg);
        PushClip(r);
        FillRound(D2D1::RectF(x, cy - 1.5f, x + seg, cy + 1.5f), 1.5f, t.accent);
        PopClip();
        RequestAnimationFrame();
    }
}

void Ui::FillPolygon(std::span<const D2D1_POINT_2F> points, Color c) {
    if (points.size() < 3) return;
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(factory_->CreatePathGeometry(&path))) return;
    ComPtr<ID2D1GeometrySink> sink;
    path->Open(&sink);
    sink->BeginFigure(points[0], D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(points.data() + 1, static_cast<UINT32>(points.size() - 1));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    dc->FillGeometry(path.Get(), Brush(c));
}

void Ui::ProgressRing(float cx, float cy, float radius, Color c) {
    // A rotating arc whose length breathes, approximating WinUI's ProgressRing.
    const float rotation = static_cast<float>(std::fmod(now * 1.1, 1.0)) * 2 * kPi;
    const float sweep = (0.35f + 0.25f * std::sin(static_cast<float>(now) * 2.6f)) * 2 * kPi;
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(factory_->CreatePathGeometry(&path))) return;
    ComPtr<ID2D1GeometrySink> sink;
    path->Open(&sink);
    const D2D1_POINT_2F start = D2D1::Point2F(cx + radius * std::cos(rotation), cy + radius * std::sin(rotation));
    const D2D1_POINT_2F end =
        D2D1::Point2F(cx + radius * std::cos(rotation + sweep), cy + radius * std::sin(rotation + sweep));
    sink->BeginFigure(start, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(end, D2D1::SizeF(radius, radius), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                  sweep > kPi ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    ComPtr<ID2D1StrokeStyle> round;
    factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &round);
    dc->DrawGeometry(path.Get(), Brush(c), std::max(2.0f, radius / 4), round.Get());
    RequestAnimationFrame();
}

void Ui::ScrollBar(Id id, const Rect& track, float& offset, float content, float view) {
    if (content <= view + 0.5f) {
        offset = 0;
        return;
    }
    const Theme& t = *theme;
    const float trackH = RectHeight(track) - 4;
    const float thumbH = std::max(32.0f, trackH * view / content);
    const float range = content - view;
    const float thumbY = track.top + 2 + (trackH - thumbH) * (offset / range);
    const Rect thumb = D2D1::RectF(track.left, thumbY, track.right, thumbY + thumbH);

    const bool hov = Hovered(id, track);
    if (hov && in.leftPressed) {
        active = id;
        if (Contains(thumb, in.mouseX, in.mouseY))
            dragGrab_ = in.mouseY - thumbY;
        else
            dragGrab_ = thumbH / 2;  // click in the track: jump the thumb there, then drag
    }
    if (active == id && in.leftDown) {
        const float y = in.mouseY - dragGrab_ - track.top - 2;
        offset = std::clamp(y / std::max(1.0f, trackH - thumbH) * range, 0.0f, range);
    }
    if (active == id && in.leftReleased) active = 0;

    // Fluent's overlay scrollbar: a hairline at rest, a rounded 6px thumb when hovered.
    const bool wide = hov || active == id;
    const float cx = track.right - 6;
    if (wide) {
        FillRound(D2D1::RectF(track.left + 2, track.top, track.right - 2, track.bottom), 4,
                  WithAlpha(t.dark ? t.dialog : t.flyout, 0.85f));
        FillRound(D2D1::RectF(cx - 3, thumb.top, cx + 3, thumb.bottom), 3, t.textTertiary);
    } else {
        FillRound(D2D1::RectF(cx - 1, thumb.top, cx + 1, thumb.bottom), 1, t.textTertiary);
    }
}

TableEvents Ui::Table(Id id, const Rect& r, std::span<const TableColumn> columns, int rowCount, TableState& st,
                      const CellPainter& paintCell) {
    TableEvents ev;
    const Theme& t = *theme;
    constexpr float headerH = 34, rowH = 32, scrollW = 12;
    float totalWeight = 0;
    for (const auto& c : columns) totalWeight += c.weight;
    const float contentW = RectWidth(r) - scrollW;

    std::vector<float> xs(columns.size() + 1);
    xs[0] = r.left;
    for (size_t c = 0; c < columns.size(); ++c) xs[c + 1] = xs[c] + std::round(contentW * columns[c].weight / totalWeight);

    // Header
    for (size_t c = 0; c < columns.size(); ++c) {
        const Rect hr = D2D1::RectF(xs[c], r.top, xs[c + 1], r.top + headerH);
        bool hov = false, pr = false;
        if (Behavior(id ^ ((c + 1) * 0x9E3779B1ull), hr, &hov, &pr)) {
            if (st.sortColumn == static_cast<int>(c))
                st.sortDescending = !st.sortDescending;
            else {
                st.sortColumn = static_cast<int>(c);
                st.sortDescending = columns[c].defaultDescending;
            }
            ev.sortChanged = true;
        }
        if (hov) FillRound(Inflate(hr, -1, -3), 4, pr ? t.subtlePressed : t.subtleHover);
        const bool sorted = st.sortColumn == static_cast<int>(c);
        const Rect textRect = D2D1::RectF(hr.left + 12, hr.top, hr.right - 12 - (sorted ? 14.0f : 0.0f), hr.bottom);
        Text(columns[c].title, textRect, sorted ? Font::CaptionStrong : Font::Caption, sorted ? t.text : t.textSecondary,
             columns[c].alignRight ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        if (sorted)
            Glyph(st.sortDescending ? L'\uE70D' : L'\uE70E', MakeRect(hr.right - 24, hr.top, 12, headerH),
                  t.textSecondary, Font::IconSmall);
        if (c > 0) Line(hr.left + 0.5f, hr.top + 10, hr.left + 0.5f, hr.bottom - 10, t.divider);
    }
    Line(r.left, r.top + headerH + 0.5f, r.right, r.top + headerH + 0.5f, t.divider);

    const Rect body = D2D1::RectF(r.left, r.top + headerH + 1, r.right, r.bottom);
    const float viewH = RectHeight(body);
    const float contentH = rowCount * rowH;
    const float maxScroll = std::max(0.0f, contentH - viewH);

    if (Hovered(id, body) && in.wheel != 0) st.scroll -= in.wheel * rowH * 3;

    // Keyboard, when the table has focus (it takes focus when a row is clicked).
    if (focus == id && rowCount > 0) {
        const int page = std::max(1, static_cast<int>(viewH / rowH) - 1);
        for (UINT key : in.keys) {
            int sel = st.selected;
            switch (key) {
                case VK_UP: sel = std::max(0, sel - 1); break;
                case VK_DOWN: sel = std::min(rowCount - 1, sel + 1); break;
                case VK_PRIOR: sel = std::max(0, sel - page); break;
                case VK_NEXT: sel = std::min(rowCount - 1, sel + page); break;
                case VK_HOME: sel = 0; break;
                case VK_END: sel = rowCount - 1; break;
                case VK_RETURN:
                    if (sel >= 0) ev.activated = sel;
                    break;
                case VK_APPS:
                    if (sel >= 0) ev.contextRow = sel;
                    break;
            }
            if (sel != st.selected) {
                st.selected = sel;
                ev.clicked = sel;
                const float top = sel * rowH;
                if (top < st.scroll) st.scroll = top;
                if (top + rowH > st.scroll + viewH) st.scroll = top + rowH - viewH;
            }
        }
    }
    st.scroll = std::clamp(st.scroll, 0.0f, maxScroll);

    const int first = std::max(0, static_cast<int>(st.scroll / rowH));
    const int last = std::min(rowCount, static_cast<int>((st.scroll + viewH) / rowH) + 1);
    const bool mouseInBody = Contains(body, in.mouseX, in.mouseY);
    PushClip(body);
    for (int i = first; i < last; ++i) {
        const float y = body.top + i * rowH - st.scroll;
        const Rect rr = D2D1::RectF(r.left + 4, y + 1, r.right - scrollW, y + rowH - 1);
        bool hov = false, pr = false;
        const Id rid = id ^ (0xA24BAED4963EE407ull * (static_cast<uint64_t>(i) + 1));
        Behavior(rid, rr, &hov, &pr);
        hov = hov && mouseInBody;
        if (hov && in.leftPressed) {
            st.selected = i;
            ev.clicked = i;
            ClaimFocus(id);
        }
        if (hov && in.doubleClick) ev.activated = i;
        if (hov && in.rightReleased) {
            st.selected = i;
            ev.contextRow = i;
            ClaimFocus(id);
        }
        const bool sel = st.selected == i;
        if (sel)
            FillRound(rr, 4, hov ? t.navSelectedHover : t.navSelected);
        else if (hov)
            FillRound(rr, 4, pr ? t.subtlePressed : t.subtleHover);
        if (sel) FillRound(D2D1::RectF(rr.left, rr.top + 8, rr.left + 3, rr.bottom - 8), 1.5f, t.accent);
        for (size_t c = 0; c < columns.size(); ++c) {
            const Rect cell = D2D1::RectF(std::max(xs[c], rr.left) + 12, y, xs[c + 1] - 12, y + rowH);
            paintCell(i, static_cast<int>(c), cell, sel);
        }
    }
    PopClip();
    ScrollBar(id ^ 0x5C2011BA2ull, D2D1::RectF(r.right - scrollW, body.top, r.right, body.bottom), st.scroll, contentH,
              viewH);
    return ev;
}

void Ui::HScrollBar(Id id, const Rect& track, float& offset, float content, float view) {
    // ScrollBar turned on its side, for the results grid's columns.
    if (content <= view + 0.5f) {
        offset = 0;
        return;
    }
    const Theme& t = *theme;
    const float trackW = RectWidth(track) - 4;
    const float thumbW = std::max(32.0f, trackW * view / content);
    const float range = content - view;
    const float thumbX = track.left + 2 + (trackW - thumbW) * (offset / range);
    const Rect thumb = D2D1::RectF(thumbX, track.top, thumbX + thumbW, track.bottom);

    const bool hov = Hovered(id, track);
    if (hov && in.leftPressed) {
        active = id;
        dragGrab_ = Contains(thumb, in.mouseX, in.mouseY) ? in.mouseX - thumbX : thumbW / 2;
    }
    if (active == id && in.leftDown) {
        const float x = in.mouseX - dragGrab_ - track.left - 2;
        offset = std::clamp(x / std::max(1.0f, trackW - thumbW) * range, 0.0f, range);
    }
    if (active == id && in.leftReleased) active = 0;

    const bool wide = hov || active == id;
    const float cy = track.bottom - 6;
    if (wide) {
        FillRound(D2D1::RectF(track.left, track.top + 2, track.right, track.bottom - 2), 4,
                  WithAlpha(t.dark ? t.dialog : t.flyout, 0.85f));
        FillRound(D2D1::RectF(thumb.left, cy - 3, thumb.right, cy + 3), 3, t.textTertiary);
    } else {
        FillRound(D2D1::RectF(thumb.left, cy - 1, thumb.right, cy + 1), 1, t.textTertiary);
    }
}
