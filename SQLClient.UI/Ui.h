#pragma once

// A small immediate-mode UI toolkit drawn with Direct2D, styled after WinUI 3 controls.
//
// Immediate mode because the whole window is custom drawn (see Graphics.h for why), and an
// IMGUI keeps a custom-drawn UI to a few hundred lines: every frame, each widget is drawn
// and asked "were you clicked?" in the same call, so there is no retained control tree,
// event wiring or layout system to keep in sync with the data.
//
// Rules that keep it correct:
//  * Mouse-button, wheel and key events render a frame synchronously (App::FrameNow), so a
//    press and its release are never folded into one frame out of order.
//  * Hover is a direct hit test against the rect being drawn, filtered by `layer`: while a
//    dialog is open it draws on layer 1 and sets inputLayer = 1, which makes everything on
//    layer 0 inert without any widget knowing about dialogs.
//  * A pressed widget becomes `active` and keeps the mouse until release, so dragging off a
//    button cancels it like a real one.

#include <windows.h>
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Theme.h"

using Microsoft::WRL::ComPtr;
using Rect = D2D1_RECT_F;
using Id = uint64_t;

inline Rect MakeRect(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }
inline float RectWidth(const Rect& r) { return r.right - r.left; }
inline float RectHeight(const Rect& r) { return r.bottom - r.top; }
inline bool Contains(const Rect& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
inline Rect Inflate(const Rect& r, float dx, float dy) { return D2D1::RectF(r.left - dx, r.top - dy, r.right + dx, r.bottom + dy); }

Id MakeId(std::string_view name, uint64_t index = 0);

// The clipboard, as text. singleLine turns line breaks and tabs into spaces (for text boxes).
std::wstring GetClipboardText(bool singleLine);
void SetClipboardText(std::wstring_view text);

enum class Font {
    Caption,        // 12 - secondary text, table headers
    CaptionStrong,
    Body,           // 14 - default
    BodyStrong,
    BodyWrap,       // 14, wrapping - dialog messages, descriptions
    CaptionWrap,
    Subtitle,       // 20 semibold - page titles (Task Manager's page header size)
    Title,          // 28 semibold - empty-state headings
    Mono,           // 13 Cascadia Mono / Consolas - the SQL editor
    MonoStrong,     // keywords
    MonoItalic,     // comments
    Grid,           // 13 - results grid cells
    GridItalic,     // NULL
    GridStrong,     // grid headers
    Icon,           // Segoe Fluent Icons 16
    IconSmall,      // 12
    IconMedium,     // 24
    IconLarge,      // 48
    Count
};

enum class ButtonStyle { Subtle, Standard, Accent, Danger };

struct Input {
    float mouseX = -10000, mouseY = -10000;  // DIPs, client relative; far away = outside
    bool leftDown = false;
    bool leftPressed = false, leftReleased = false, doubleClick = false, rightReleased = false;
    bool middleReleased = false;  // closes a tab (issue #79), as in browsers and VS Code
    float wheel = 0, hwheel = 0;  // notches; wheel positive = away from the user, hwheel positive = right
    std::vector<UINT> keys;
    std::wstring chars;
    bool ctrl = false, shift = false;

    void ClearTransient() {
        leftPressed = leftReleased = doubleClick = rightReleased = middleReleased = false;
        wheel = hwheel = 0;
        keys.clear();
        chars.clear();
    }
};

struct TextBoxState {
    size_t caret = 0, anchor = 0;
    float scroll = 0;
    double lastEdit = 0;
};

struct TableColumn {
    std::wstring_view title;
    float weight;
    bool alignRight = false;
    bool defaultDescending = false;  // first click on a numeric column sorts biggest first
};

struct TableState {
    float scroll = 0;
    int selected = -1;
    int sortColumn = -1;
    bool sortDescending = true;
};

struct TableEvents {
    int clicked = -1;
    int activated = -1;   // double-click or Enter
    int contextRow = -1;  // right-click or the Menu key
    bool sortChanged = false;
};

using CellPainter = std::function<void(int row, int column, const Rect& cell, bool selected)>;

class Ui {
public:
    bool Initialize(IDWriteFactory* factory);
    void BindDevice(ID2D1DeviceContext* dc);
    void ReleaseDevice();
    void BeginFrame(const Theme& theme, double now);
    void EndFrame();

    void RequestAnimationFrame() { animating_ = true; }
    bool WantsAnimation() const { return animating_; }
    bool OverTextInput() const { return overTextInput_; }
    // A widget wanting a particular cursor this frame (splitter, column border). The shell
    // applies it at once and from WM_SETCURSOR until a frame no longer asks for it.
    void SetCursorShape(LPCWSTR shape) {
        cursorNext_ = shape;
        ::SetCursor(LoadCursorW(nullptr, shape));
    }
    LPCWSTR CursorShape() const { return cursor_; }
    // Something wants the keyboard for typing: a TextBox, or a TextInput widget.
    bool IsTextBoxFocused() const { return IsSingleLineFocused() || (focus != 0 && Has(inputs_, focus)); }
    // Only a single-line TextBox (search, dialog fields) - not the editor or grid.
    bool IsSingleLineFocused() const { return focus != 0 && Has(boxes_, focus); }

    // --- drawing ---
    void Fill(const Rect& r, Color c);
    void FillRound(const Rect& r, float radius, Color c);
    void StrokeRound(const Rect& r, float radius, Color c, float width = 1);
    void FillCircle(float cx, float cy, float radius, Color c);
    // A closed polygon, filled; curves come in as sampled points (the app mark, issue #137).
    void FillPolygon(std::span<const D2D1_POINT_2F> points, Color c);
    void StrokeCircle(float cx, float cy, float radius, Color c, float width = 1);
    void Line(float x1, float y1, float x2, float y2, Color c, float width = 1);
    void Text(std::wstring_view text, const Rect& r, Font font, Color c,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
              DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    // Text turned to run down r, top to bottom (side tabs); alignment is along the run.
    void TextVertical(std::wstring_view text, const Rect& r, Font font, Color c,
                      DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);
    float Measure(std::wstring_view text, Font font);
    float MeasureHeight(std::wstring_view text, Font font, float width);  // wrapped height
    void Glyph(wchar_t glyph, const Rect& r, Color c, Font font = Font::Icon);
    IDWriteTextFormat* Format(Font f) const { return formats_[static_cast<int>(f)].Get(); }
    ID2D1SolidColorBrush* Brush(Color c);
    void PushClip(const Rect& r);
    void PopClip();

    // --- interaction ---
    bool Hovered(Id id, const Rect& r) const;
    bool Behavior(Id id, const Rect& r, bool* hovered = nullptr, bool* pressed = nullptr);  // true = clicked
    void ClaimFocus(Id id) {
        focus = id;
        focusClaimed_ = true;
    }

    // --- widgets ---
    bool Button(Id id, const Rect& r, std::wstring_view label, wchar_t glyph = 0,
                ButtonStyle style = ButtonStyle::Standard, bool enabled = true);
    float ButtonWidth(std::wstring_view label, wchar_t glyph) ;
    bool Toggle(Id id, const Rect& r, bool& value);  // switch drawn at the right edge of r
    bool Radio(Id id, const Rect& r, std::wstring_view label, bool selected);
    int Segmented(Id id, const Rect& r, std::span<const std::wstring_view> options, int selected);
    // wrap: the text wraps to the box's width and scrolls up and down, Up and Down move a line
    // (the assistant's chat box, issue #73); otherwise one line that scrolls sideways.
    bool TextBox(Id id, const Rect& r, std::wstring& text, TextBoxState& state, std::wstring_view placeholder,
                 wchar_t glyph = 0, bool masked = false, bool wrap = false);
    // For widgets that take typed text themselves (the code editor, the grid): routes WM_CHAR
    // and keys to them while focused and shows the I-beam over them, exactly as for a TextBox.
    void TextInput(Id id, bool hovered, bool ibeam = true) {
        inputsNext_.push_back(id);
        if (hovered && ibeam) overTextInputNext_ = true;
    }
    bool IsFocused(Id id) const { return focus == id; }
    void ProgressBar(const Rect& r, double fraction);  // fraction < 0 = indeterminate
    void ProgressRing(float cx, float cy, float radius, Color c);
    void ScrollBar(Id id, const Rect& track, float& offset, float content, float view);
    void HScrollBar(Id id, const Rect& track, float& offset, float content, float view);
    void Tooltip(std::wstring_view text);  // drawn by DrawOverlays, beside the mouse
    void DrawOverlays();                   // the shell calls this last in the frame
    TableEvents Table(Id id, const Rect& r, std::span<const TableColumn> columns, int rowCount, TableState& state,
                      const CellPainter& paintCell);

    Input in;
    Id active = 0, focus = 0;
    int layer = 0, inputLayer = 0;
    double now = 0;
    const Theme* theme = nullptr;
    ID2D1DeviceContext* dc = nullptr;
    IDWriteFactory* dwrite = nullptr;

private:
    ComPtr<IDWriteTextFormat> formats_[static_cast<int>(Font::Count)];
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1Factory> factory_;
    bool animating_ = false;
    bool focusClaimed_ = false;
    bool overTextInput_ = false, overTextInputNext_ = false;
    // Every TextBox / TextInput drawn last frame. "The last box drawn" is not enough once a
    // page has several (the Connections page), and the order of focus and drawing must not matter.
    std::vector<Id> boxes_, boxesNext_, inputs_, inputsNext_;
    static bool Has(const std::vector<Id>& ids, Id id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }
    std::wstring tooltip_;
    LPCWSTR cursor_ = nullptr, cursorNext_ = nullptr;
    float dragGrab_ = 0;  // scrollbar thumb drag: mouse offset within the thumb
};
