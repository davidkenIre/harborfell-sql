// Every menu in the app (issue #30): right-click menus at the mouse, dropdowns under their
// control. They were native Win32 menus (TrackPopupMenuEx), each built and run in its own
// function. Issue #29 replaced the branch picker with a dropdown drawn by the app, because a
// menu opened at the mouse from a button read as detached from it and looked unlike the rest of
// the window; once reviewed, the rest followed, so that every menu looks and behaves alike.
//
// What a native menu does for free is done here:
//  * Modal input. An open menu takes input layer 3 (above the message dialog's 2; 1 was the
//    connect dialog's, until it became the Connections page in issue #74), so everything under it is inert without knowing about menus, and a
//    click outside only closes it - the same rule the dialogs use (Ui.h).
//  * Keyboard. Up/Down skip separators and disabled items, Home/End, Enter, Escape; every other
//    key is swallowed while it is open, as a native menu does (no F9 running SQL behind it).
//  * Placement. At the mouse it opens down and right, flipping left or up at the window's edge;
//    under a control it opens below at least as wide as the control, or above if there is no
//    room. A list longer than the window scrolls.
//  * Closing: a pick, Escape, a click outside, or the window losing focus.
//
// What it doesn't reproduce: mnemonics (Alt+letter) and screen-reader announcements. The menus
// it replaced had no mnemonics; the accessibility gap is the cost of a custom-drawn window, and
// applies to every other control here as well (Graphics.h).
//
// The branch dropdown (SourceControlPanel.cpp) stays separate: it has a filter box and
// headings, which this list doesn't need.

#include <algorithm>
#include <cmath>

#include "App.h"

namespace {

constexpr int kMenuLayer = 3;
constexpr float kRow = 32, kSeparator = 9, kPad = 4;

bool Pickable(const MenuItem& item) { return !item.label.empty() && item.enabled; }

}  // namespace

void App::ShowMenu(std::vector<MenuItem> items, const Rect* anchor) {
    if (items.empty()) return;
    CloseBranchFlyout();
    menu_ = {};
    menu_.open = true;
    menu_.items = std::move(items);
    menu_.anchored = anchor != nullptr;
    if (anchor) menu_.anchor = *anchor;
    menu_.atX = ui.in.mouseX;
    menu_.atY = ui.in.mouseY;
    menu_.lastMouseX = ui.in.mouseX;
    menu_.lastMouseY = ui.in.mouseY;
    menu_.fresh = true;
    // A dropdown starts on its ticked item, so Enter straight away changes nothing.
    if (anchor)
        for (size_t i = 0; i < menu_.items.size(); ++i)
            if (menu_.items[i].checked && Pickable(menu_.items[i])) {
                menu_.hot = static_cast<int>(i);
                menu_.scrollToHot = true;
                break;
            }
    ui.inputLayer = kMenuLayer;  // the rest of this frame is already inert
    Invalidate();
}

void App::CloseMenu() {
    if (!menu_.open) return;
    menu_.open = false;
    menu_.items.clear();
    Invalidate();
}

void App::PickMenuItem(int index) {
    if (index < 0 || index >= static_cast<int>(menu_.items.size()) || !Pickable(menu_.items[static_cast<size_t>(index)])) return;
    std::function<void()> action = std::move(menu_.items[static_cast<size_t>(index)].action);
    CloseMenu();
    if (action) Defer(std::move(action));
}

bool App::MenuKey(UINT key) {
    MenuState& m = menu_;
    const int n = static_cast<int>(m.items.size());
    auto step = [&](int from, int dir) {
        for (int k = 1; k <= n; ++k) {
            const int i = ((from + dir * k) % n + n) % n;
            if (Pickable(m.items[static_cast<size_t>(i)])) return i;
        }
        return -1;
    };
    switch (key) {
        case VK_ESCAPE: CloseMenu(); break;
        case VK_DOWN: m.hot = step(m.hot < 0 ? -1 : m.hot, 1); m.scrollToHot = true; break;
        case VK_UP: m.hot = step(m.hot < 0 ? 0 : m.hot, -1); m.scrollToHot = true; break;
        case VK_HOME: m.hot = step(-1, 1); m.scrollToHot = true; break;
        case VK_END: m.hot = step(0, -1); m.scrollToHot = true; break;
        case VK_RETURN:
        case VK_SPACE: PickMenuItem(m.hot); break;
        default: break;  // swallowed, as a native menu does
    }
    Invalidate();
    return true;
}

void App::PaintMenu(float w, float h) {
    MenuState& m = menu_;
    const Theme& t = theme;
    const int n = static_cast<int>(m.items.size());

    // Size: a tick column when anything is ticked, the widest label, the widest hint.
    bool anyTick = false;
    float labelW = 0, hintW = 0, listH = 0;
    for (const MenuItem& it : m.items) {
        anyTick = anyTick || it.checked;
        if (it.label.empty()) {
            listH += kSeparator;
            continue;
        }
        labelW = std::max(labelW, std::ceil(ui.Measure(it.label, Font::Body)));
        if (!it.hint.empty()) hintW = std::max(hintW, std::ceil(ui.Measure(it.hint, Font::Caption)));
        listH += kRow;
    }
    const float textL = anyTick ? 36.0f : 12.0f;
    // Must match the drawing below: the label from textL, then 24 before a hint, 16 after the end.
    float mw = 2 * kPad + textL + labelW + (hintW > 0 ? 24 + hintW : 0) + 16;
    mw = std::max(mw, m.anchored ? RectWidth(m.anchor) : 180.0f);
    mw = std::min(mw, w - 16);
    const float fullH = listH + 2 * kPad;
    float mh = std::min(fullH, h - 16 - kTitleBarHeight);

    float mx, my;
    if (m.anchored) {
        mx = m.anchor.left;
        const float below = h - 8 - (m.anchor.bottom + 4), above = m.anchor.top - 4 - kTitleBarHeight;
        if (mh <= below || below >= above) {
            mh = std::min(mh, below);
            my = m.anchor.bottom + 4;
        } else {
            mh = std::min(mh, above);
            my = m.anchor.top - 4 - mh;
        }
    } else {
        mx = m.atX + 2 > w - 8 - mw ? m.atX - mw : m.atX + 2;
        my = m.atY + 2 + mh > h - 8 ? m.atY - mh : m.atY + 2;
    }
    mx = std::clamp(mx, 8.0f, std::max(8.0f, w - 8 - mw));
    my = std::clamp(my, kTitleBarHeight, std::max(kTitleBarHeight, h - 8 - mh));
    m.rect = MakeRect(std::round(mx), std::round(my), mw, mh);

    // A click (either button) outside closes it, and does nothing else: all else is inert.
    // Not on the frame it opened in: the right-click that opened it is still in this frame's input.
    const bool fresh = m.fresh;
    m.fresh = false;
    if ((ui.in.leftPressed || ui.in.rightReleased) && !fresh && !Contains(m.rect, ui.in.mouseX, ui.in.mouseY)) {
        CloseMenu();
        return;
    }

    for (int i = 1; i <= 4; ++i) ui.FillRound(Inflate(m.rect, i * 2.0f, i * 2.0f), 8 + i * 2.0f, Rgb(0x000000, 0.03f));
    ui.FillRound(m.rect, 8, t.flyout);
    ui.StrokeRound(Inflate(m.rect, -0.5f, -0.5f), 8, t.cardStroke);

    const Rect view = Inflate(m.rect, -1, -kPad);
    const float viewH = RectHeight(view);
    if (Contains(view, ui.in.mouseX, ui.in.mouseY)) m.scroll -= ui.in.wheel * 64;
    // Where each item sits, for scrolling to the highlighted one.
    if (m.scrollToHot && m.hot >= 0) {
        float y = 0;
        for (int i = 0; i < m.hot; ++i) y += m.items[static_cast<size_t>(i)].label.empty() ? kSeparator : kRow;
        if (y < m.scroll) m.scroll = y;
        if (y + kRow > m.scroll + viewH) m.scroll = y + kRow - viewH;
    }
    m.scrollToHot = false;
    m.scroll = std::clamp(m.scroll, 0.0f, std::max(0.0f, listH - viewH));
    const bool mouseMoved = ui.in.mouseX != m.lastMouseX || ui.in.mouseY != m.lastMouseY;
    m.lastMouseX = ui.in.mouseX;
    m.lastMouseY = ui.in.mouseY;

    ui.PushClip(view);
    float y = view.top - m.scroll;
    int picked = -1;
    for (int i = 0; i < n; ++i) {
        const MenuItem& it = m.items[static_cast<size_t>(i)];
        if (it.label.empty()) {
            ui.Line(m.rect.left + 8, y + kSeparator / 2, m.rect.right - 8, y + kSeparator / 2, t.divider);
            y += kSeparator;
            continue;
        }
        const Rect r = D2D1::RectF(m.rect.left + kPad, y, m.rect.right - kPad, y + kRow);
        bool hov = false;
        if (it.enabled && Contains(view, ui.in.mouseX, ui.in.mouseY) && ui.Behavior(MakeId("menu.item", static_cast<uint64_t>(i)), r, &hov))
            picked = i;
        if (hov && mouseMoved) m.hot = i;
        if (!it.enabled && mouseMoved && Contains(r, ui.in.mouseX, ui.in.mouseY)) m.hot = -1;
        if (i == m.hot && it.enabled) ui.FillRound(r, 4, t.subtleHover);
        const Color ink = it.enabled ? t.text : t.textDisabled;
        if (it.checked) ui.Glyph(L'\uE73E', MakeRect(r.left + 10, r.top + 8, 16, 16), it.enabled ? t.accent : t.textDisabled, Font::IconSmall);
        const float hintL = it.hint.empty() ? r.right - 12 : r.right - 12 - std::ceil(ui.Measure(it.hint, Font::Caption));
        if (!it.hint.empty())
            ui.Text(it.hint, D2D1::RectF(hintL, r.top, r.right - 12, r.bottom), Font::Caption, it.enabled ? t.textSecondary : t.textDisabled);
        const float textR = it.hint.empty() ? r.right - 8 : hintL - 12;
        ui.PushClip(D2D1::RectF(r.left + textL, r.top, textR, r.bottom));
        ui.Text(it.label, D2D1::RectF(r.left + textL, r.top, textR + 8, r.bottom - 1), Font::Body, ink);
        ui.PopClip();
        y += kRow;
    }
    ui.PopClip();
    if (listH > viewH) {
        float scroll = m.scroll;
        ui.ScrollBar(MakeId("menu.scroll"), D2D1::RectF(m.rect.right - 8, view.top, m.rect.right - 2, view.bottom), scroll, listH, viewH);
        m.scroll = scroll;
    }
    if (picked >= 0) PickMenuItem(picked);
}
