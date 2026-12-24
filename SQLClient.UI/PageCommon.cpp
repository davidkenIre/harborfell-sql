#include <cmath>
#include <unordered_map>

#include "App.h"

float PageHeader(App& app, const Rect& c, std::wstring_view title, std::wstring_view caption,
                 std::span<const Command> commands, int* clicked, Rect* clickedRect) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const float top = c.top + 20;
    const float titleW = std::ceil(ui.Measure(title, Font::Subtitle));
    ui.Text(title, D2D1::RectF(c.left + 28, top, c.left + 28 + titleW + 4, top + 36), Font::Subtitle, t.text);

    // Command bar, right-aligned on the title row. When the window is too narrow for the
    // labels it drops to icons only, as Task Manager's does, rather than overlapping the title.
    const float right = c.right - 20;
    const float leftLimit = c.left + 28 + titleW + 24;
    float total = 0;
    for (const Command& cmd : commands) total += ui.ButtonWidth(cmd.label, cmd.glyph) + 4;
    const bool iconsOnly = total > right - leftLimit;
    if (iconsOnly) total = 44.0f * static_cast<float>(commands.size());
    float x = right - total + 4;
    for (size_t i = 0; i < commands.size(); ++i) {
        const Command& cmd = commands[i];
        const float w = iconsOnly ? 40.0f : ui.ButtonWidth(cmd.label, cmd.glyph);
        const Rect r = MakeRect(x, top, w, 36);
        if (ui.Button(cmd.id, r, iconsOnly ? std::wstring_view() : cmd.label, cmd.glyph, cmd.style, cmd.enabled) && clicked) {
            *clicked = static_cast<int>(i);
            if (clickedRect) *clickedRect = r;
        }
        if (ui.Hovered(cmd.id, r)) {
            if (!cmd.tooltip.empty())
                ui.Tooltip(cmd.tooltip);
            else if (iconsOnly)
                ui.Tooltip(cmd.label);
        }
        x += w + 4;
    }

    float y = top + 36;
    if (!caption.empty()) {
        ui.Text(caption, D2D1::RectF(c.left + 28, y, c.right - 28, y + 20), Font::Caption, t.textSecondary);
        y += 20;
    }
    return y + 12;
}

float FormGroup(App& app, std::wstring_view title, std::wstring_view hint, float x, float y, float w) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const float tw = ui.Measure(title, Font::BodyStrong);
    ui.Text(title, D2D1::RectF(x, y, x + tw + 4, y + 22), Font::BodyStrong, t.text);
    if (!hint.empty())
        ui.Text(hint, D2D1::RectF(x + tw + 12, y + 2, x + w, y + 22), Font::Caption, t.textSecondary);
    ui.Line(x, y + 27, x + w, y + 27, t.divider);
    return y + 36;
}

float EmptyState(App& app, const Rect& area, wchar_t glyph, std::wstring_view title, std::wstring_view text) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const float cx = (area.left + area.right) / 2;
    const float cy = std::round(area.top + RectHeight(area) * 0.36f);
    ui.Glyph(glyph, MakeRect(cx - 40, cy - 96, 80, 72), t.textTertiary, Font::IconLarge);
    ui.Text(title, D2D1::RectF(area.left + 20, cy - 16, area.right - 20, cy + 16), Font::Subtitle, t.text,
            DWRITE_TEXT_ALIGNMENT_CENTER);
    const float w = std::min(460.0f, RectWidth(area) - 40);
    const float h = ui.MeasureHeight(text, Font::BodyWrap, w);
    ui.Text(text, D2D1::RectF(cx - w / 2, cy + 24, cx + w / 2, cy + 24 + h + 2), Font::BodyWrap, t.textSecondary,
            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    return std::round(cy + 24 + h + 24);
}

void PaintConnectionTabs(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    // At the page title's size and place, so the two read as the page's title that switches -
    // the dock's small tabs looked lost at the top of a whole page.
    struct {
        Page page;
        const wchar_t* label;
    } const tabs[] = {{Page::Instances, L"Instances"}, {Page::Connections, L"Connections"}};  // Instances first: the default tab (issue #76)
    const float top = c.top + 20;
    float x = c.left + 20;
    for (const auto& tb : tabs) {
        const bool selected = app.page == tb.page;
        const float w = std::ceil(ui.Measure(tb.label, Font::Subtitle)) + 16;
        const Rect tr = MakeRect(x, top - 2, w, 40);
        bool hov = false, pr = false;
        if (ui.Behavior(MakeId("conn.tab", static_cast<size_t>(tb.page)), tr, &hov, &pr) && !selected) {
            const Page p = tb.page;
            app.Defer([&app, p] { app.Navigate(p); });
        }
        if (hov && !selected) ui.FillRound(tr, 4, pr ? t.subtlePressed : t.subtleHover);
        ui.Text(tb.label, D2D1::RectF(tr.left + 8, top, tr.right, top + 36), Font::Subtitle, selected ? t.text : t.textSecondary);
        if (selected) ui.FillRound(D2D1::RectF(tr.left + 8, tr.bottom - 3, tr.right - 8, tr.bottom), 1.5f, t.accent);
        x += w + 8;
    }
}

// --- Sub-cards (issue #112) ------------------------------------------------------------------

namespace {
// Row heights as last measured, by flow and row: what this frame draws the backgrounds at.
std::unordered_map<uint64_t, float>& RowHeights() {
    static std::unordered_map<uint64_t, float> heights;
    return heights;
}
uint64_t RowKey(uint64_t flow, int row) { return flow * 1000003ull + static_cast<uint64_t>(row); }
}  // namespace

CardFlow::CardFlow(App& app, uint64_t id, float x, float y, float w) : app_(app), id_(id), x_(x), w_(w), bottom_(y) {
    // Two columns once each can hold the widest field row comfortably (host and port, the
    // assistant's four choices); one below that.
    constexpr float kMinColumn = 440;
    columns_ = w >= kMinColumn * 2 + kCardGap ? 2 : 1;
    colW_ = columns_ == 2 ? std::floor((w - kCardGap) / 2) : w;
    rowTop_ = y;
}

void CardFlow::Begin(float& x, float& y, float& w) {
    const int column = index_ % columns_;
    if (column == 0) {
        if (row_ >= 0) CloseRow();
        ++row_;
        rowMeasured_ = 0;
        rowTop_ = row_ == 0 ? bottom_ : bottom_ + kCardGap;
    }
    ++index_;
    const float left = x_ + column * (colW_ + kCardGap);
    const auto it = RowHeights().find(RowKey(id_, row_));
    const float h = it != RowHeights().end() ? it->second : 120.0f;
    Ui& ui = app_.ui;
    const Theme& t = app_.theme;
    const Rect card = D2D1::RectF(left, rowTop_, left + colW_, rowTop_ + h);
    // On the form's own card: the same fill again, so it reads a step lighter in dark and a step
    // more solid in light, with the card stroke round it.
    ui.FillRound(card, 6, t.card);
    ui.StrokeRound(Inflate(card, -0.5f, -0.5f), 6, t.cardStroke);
    x = left + kCardPad;
    y = rowTop_ + kCardPad - 2;
    w = colW_ - kCardPad * 2;
}

void CardFlow::End(float contentBottom) {
    rowMeasured_ = std::max(rowMeasured_, contentBottom - rowTop_ + kCardPad - 10);
    bottom_ = rowTop_ + rowMeasured_;
}

CardFlow::~CardFlow() {
    if (row_ >= 0) CloseRow();
}

// A row's height is stored once it is complete - when the next row starts, or the flow ends -
// so the two cards of a row never take turns at it.
void CardFlow::CloseRow() {
    float& stored = RowHeights()[RowKey(id_, row_)];
    if (std::abs(stored - rowMeasured_) > 0.5f) {
        stored = rowMeasured_;
        app_.Invalidate();  // drawn at the old height this frame: once more at the new one
    }
}
