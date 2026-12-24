// The results grid's own tools (issue #89): a quick filter, sorting by a header, a record view
// for wide rows, Fetch more / Fetch all past the fetch limit, and the figures for a selection.
//
// Sort and filter work on the rows already fetched and never run the query again; they
// rearrange ResultSet::data.rows in place (sqc::ApplyRowView), so the grid, its selection, Copy
// and Export need no mapping from shown rows to fetched ones - and Copy and Export take what
// is shown. Fetch more does have to run the query again: Session abandons a cursor at the fetch
// limit rather than hold it open (it would block the connection - MySQL's unbuffered result
// owns it until read to the end - and every other run on it), so the statement is re-run with
// a higher limit, the same binds, and the sort and filter put back once it is in.

#include <algorithm>
#include <cmath>

#include "App.h"
#include "Sql.h"
#include "Text.h"

using sqc::Widen;

namespace {

constexpr float kStripH = 38;
constexpr float kRecordRowH = 28;

std::wstring Figure(double v) {
    // Whole numbers as integers (with separators), others to a sensible precision.
    if (std::abs(v) < 1e15 && v == std::floor(v)) {
        const std::wstring s = sqc::FormatCount(static_cast<uint64_t>(std::abs(v)));
        return v < 0 ? L"-" + s : s;
    }
    wchar_t buf[64];
    swprintf(buf, 64, L"%.6g", v);
    return buf;
}

}  // namespace

float ResultStripHeight() { return kStripH; }

bool App::CanFetchMore(const Document& d, const ResultSet& rs) const {
    if (d.running || !rs.data.limited || d.results.size() != 1 || rs.explain || rs.statement.empty()) return false;
    if (rs.edit.status == ResultEdit::Status::On) return false;  // edits are kept by row number (issue #85)
    // Running a statement again is only harmless for a query.
    return sqc::Classify(rs.statement) == sqc::StatementKind::Query;
}

void App::FetchMore(Document& d, bool all) {
    if (d.results.empty() || !CanFetchMore(d, *d.results.front())) return;
    const ResultSet& rs = *d.results.front();
    const size_t have = rs.view.Total(rs.data);
    // "All" is bounded only by memory; a million-row SELECT is a lot of grid, and the user asked.
    d.fetchLimitOnce = all ? static_cast<size_t>(-1) : have + static_cast<size_t>(settings.fetchLimit);
    d.restoreView = rs.view;
    d.restoreView->order.clear();
    d.restoreView->hidden.clear();
    d.restoreView->hiddenOrder.clear();
    const int index = std::max(0, rs.statementIndex);
    RunBinds binds;
    if (index < static_cast<int>(d.runBinds.size())) binds.push_back(d.runBinds[index]);
    BeginRun(d, {rs.statement}, false, std::move(binds));
}

void App::ApplyResultView(ResultSet& rs) {
    sqc::ApplyRowView(rs.data, rs.view);
    rs.grid.sortColumn = rs.view.sortColumn;
    rs.grid.sortDescending = rs.view.descending;
    rs.grid.curRow = rs.grid.ancRow = 0;
    rs.grid.scrollY = 0;
}

void PaintResultStrip(App& app, Document& d, ResultSet& rs, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.Fill(r, t.grid);
    ui.Line(r.left, r.bottom - 0.5f, r.right, r.bottom - 0.5f, t.divider);
    const float h = 30, y = r.top + (kStripH - h) / 2;
    const bool idle = !d.running;
    const uintptr_t key = reinterpret_cast<uintptr_t>(&rs);
    const bool fetch = app.CanFetchMore(d, rs);
    const bool nav = rs.recordView && !rs.data.rows.empty();
    const int n = static_cast<int>(rs.data.rows.size());
    if (rs.edit.status == ResultEdit::Status::On) {
        PaintEditStrip(app, d, rs, r);
        return;
    }

    // The results panel is often a narrow dock beside the assistant: the filter box gives way
    // first, then the buttons lose their labels (their tooltips still say what they do), then
    // the "N of M" counts go (the status bar has the row).
    const float recW = ui.ButtonWidth(L"Record", L'\uE8A1'), moreW = ui.ButtonWidth(L"Fetch more", L'\uE896'),
                allW = ui.ButtonWidth(L"Fetch all", L'\uE8B3');
    const float navW = 34 + 34 + 4;
    const std::wstring shown = !rs.view.filter.empty()
                                   ? sqc::FormatCount(rs.data.rows.size()) + L" of " + sqc::FormatCount(rs.view.Total(rs.data))
                                   : std::wstring();
    const std::wstring rowText = nav ? sqc::FormatCount(rs.grid.curRow + 1) + L" of " + sqc::FormatCount(n) : std::wstring();
    const float shownW = shown.empty() ? 0 : ui.Measure(shown, Font::Caption) + 12;
    const float rowW = rowText.empty() ? 0 : ui.Measure(rowText, Font::Caption) + 12;
    const float avail = RectWidth(r) - 12;
    auto need = [&](bool labels, bool counts) {
        return 140 + 8 + (labels ? recW : 32) + (nav ? navW + (counts ? rowW : 0) : 0) + (fetch ? (labels ? moreW + allW : 68) + 12 : 0) +
               (counts ? shownW : 0);
    };
    const bool labels = need(true, true) <= avail || need(true, false) <= avail;
    const bool counts = need(labels, true) <= avail;
    const float filterW = std::clamp(avail - (need(labels, counts) - 140), 100.0f, 260.0f);

    float x = r.left + 6;
    const Id fid = MakeId("result.filter", key);
    if (idle) {
        ui.TextBox(fid, MakeRect(x, y, filterW, h), rs.filterText, rs.filterState, L"Filter rows", L'\uE71C');
        if (rs.filterText != rs.view.filter) {
            rs.view.filter = rs.filterText;
            app.ApplyResultView(rs);
        }
        if (ui.Hovered(fid, MakeRect(x, y, filterW, h)) && rs.filterText.empty())
            ui.Tooltip(L"Shows the fetched rows with a value containing this; the query is not run again");
    }
    x += filterW + 8;
    auto button = [&](const char* name, float w, std::wstring_view label, wchar_t glyph, bool on, bool enabled,
                      std::wstring_view tip) {
        const Id bid = MakeId(name, key);
        const Rect br = MakeRect(x, y, w, h);
        const bool clicked = ui.Button(bid, br, label, glyph, on ? ButtonStyle::Standard : ButtonStyle::Subtle, enabled);
        if (ui.Hovered(bid, br)) ui.Tooltip(tip);
        x += w + 4;
        return clicked;
    };
    if (button("result.record", labels ? recW : 32, labels ? L"Record" : L"", L'\uE8A1', rs.recordView, n > 0,
               rs.recordView ? L"Back to the grid" : L"One row as a list of columns and values, for wide rows"))
        rs.recordView = !rs.recordView;
    // An explain shown as a grid (issue #96): back to its tree, in the place Edit has - an
    // explain's rows are never a table's to edit.
    if (rs.explain && rs.planGrid && rs.plan && !rs.plan->nodes.empty()) {
        if (button("result.tree", labels ? ui.ButtonWidth(L"Show as tree", L'\uE8A4') : 32, labels ? L"Show as tree" : L"", L'\uE8A4',
                   false, true, L"The plan as a tree of steps"))
            rs.planGrid = false;
    } else {
    // Edit (issue #85): checking the table first; when it cannot be edited, the tooltip says why.
        const bool checking = rs.edit.status == ResultEdit::Status::Checking;
        const bool readOnly = rs.edit.status == ResultEdit::Status::ReadOnly;
        const std::wstring tip = checking   ? L"Reading the table's columns and keys\u2026"
                                 : readOnly ? rs.edit.reason + L" (click to check again)"
                                            : L"Edit the rows: change cells, add and delete rows, then Save";
        const float ew = labels ? ui.ButtonWidth(L"Edit", L'\uE70F') : 32;
        if (x + ew < r.right - 6 &&
            button("result.edit", ew, labels ? L"Edit" : L"", readOnly ? L'\uE72E' : L'\uE70F', false,
                   idle && !checking && !rs.explain && n >= 0 && app.Connected(), tip)) {
            if (readOnly) rs.edit.status = ResultEdit::Status::Off;  // try again (the table may have a key now)
            app.Defer([&app, &d, &rs] { app.ToggleEditing(d, rs); });
        }
    }
    if (nav) {
        if (button("result.recprev", 32, L"", L'\uE76B', false, rs.grid.curRow > 0, L"Previous row"))
            rs.grid.curRow = rs.grid.ancRow = rs.grid.curRow - 1;
        if (button("result.recnext", 32, L"", L'\uE76C', false, rs.grid.curRow < n - 1, L"Next row"))
            rs.grid.curRow = rs.grid.ancRow = rs.grid.curRow + 1;
        if (counts) {
            ui.Text(rowText, MakeRect(x + 2, y, rowW, h), Font::Caption, t.textSecondary);
            x += rowW;
        }
    }

    // On the right: the fetch buttons, and the filtered count before them.
    float right = r.right - 6;
    if (fetch) {
        const float aw = labels ? allW : 32, mw = labels ? moreW : 32;
        x = right - aw;
        if (button("result.fetchall", aw, labels ? L"Fetch all" : L"", L'\uE8B3', false, true, L"Runs the query again with no row limit"))
            app.Defer([&app, &d] { app.FetchMore(d, true); });
        x = right - aw - 4 - mw;
        if (button("result.fetchmore", mw, labels ? L"Fetch more" : L"", L'\uE896', false, true,
                   L"Runs the query again for " + sqc::FormatCount(app.settings.fetchLimit) + L" more rows"))
            app.Defer([&app, &d] { app.FetchMore(d, false); });
        right -= aw + 4 + mw + 8;
    }
    if (counts && !shown.empty())
        ui.Text(shown, D2D1::RectF(right - shownW, y, right, y + h), Font::Caption, t.textSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
}
// The strip while editing (issue #85): Done, + Row, Delete; Save and Revert on the right.
void PaintEditStrip(App& app, Document& d, ResultSet& rs, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const float h = 30, y = r.top + (kStripH - h) / 2;
    const bool idle = !d.running;
    const uintptr_t key = reinterpret_cast<uintptr_t>(&rs);
    const size_t pending = rs.edit.Pending(rs.data);
    const std::wstring saveLabel = pending ? L"Save (" + sqc::FormatCount(pending) + L")" : L"Save";
    const float doneW = ui.ButtonWidth(L"Done", L'\uE73E'), addW = ui.ButtonWidth(L"Row", L'\uE710'),
                delW = ui.ButtonWidth(L"Delete", L'\uE74D'), saveW = ui.ButtonWidth(saveLabel, L'\uE74E'),
                revW = ui.ButtonWidth(L"Revert", L'\uE7A7');
    const bool labels = doneW + addW + delW + saveW + revW + 40 <= RectWidth(r);
    float x = r.left + 6;
    auto button = [&](const char* name, float w, std::wstring_view label, wchar_t glyph, ButtonStyle style, bool enabled,
                      std::wstring_view tip) {
        const Id bid = MakeId(name, key);
        const Rect br = MakeRect(x, y, w, h);
        const bool clicked = ui.Button(bid, br, labels ? label : L"", glyph, style, enabled);
        if (ui.Hovered(bid, br)) ui.Tooltip(tip);
        x += w + 4;
        return clicked;
    };
    if (button("result.edit", labels ? doneW : 32, L"Done", L'\uE73E', ButtonStyle::Standard, idle && pending == 0,
               pending ? L"Save or revert the edits first" : L"Stop editing"))
        app.Defer([&app, &d, &rs] { app.ToggleEditing(d, rs); });
    if (button("result.addrow", labels ? addW : 32, L"Row", L'\uE710', ButtonStyle::Subtle, idle, L"Add a row (Tab moves to the next column)"))
        app.Defer([&app, &rs] { app.AddEditRow(rs); });
    if (button("result.delrows", labels ? delW : 32, L"Delete", L'\uE74D', ButtonStyle::Subtle, idle && !rs.data.rows.empty(),
               L"Mark the selected rows to be deleted when saved (Delete again unmarks them)"))
        app.Defer([&app, &rs] { app.DeleteEditRows(rs); });
    const float hintX = x + 6;
    x = r.right - 6 - (labels ? revW : 32);
    if (button("result.revert", labels ? revW : 32, L"Revert", L'\uE7A7', ButtonStyle::Subtle, idle && pending > 0,
               L"Put the rows back as they were fetched"))
        app.Defer([&app, &rs] { app.RevertEdits(rs); });
    x = r.right - 6 - (labels ? revW : 32) - 4 - (labels ? saveW : 32);
    if (button("result.save", labels ? saveW : 32, saveLabel, L'\uE74E', ButtonStyle::Accent, idle && pending > 0,
               L"Shows the statements, then runs them in this tab's transaction"))
        app.Defer([&app, &d, &rs] { app.SaveEdits(d, rs); });
    const float hintR = r.right - 6 - (labels ? revW + saveW : 64) - 16;
    // The key the rows are found by, and the keys, if there is room for them whole.
    const std::wstring keyText = L"Key: " + rs.edit.target.keyLabel;
    const std::wstring help = keyText + L"  \u00B7  double-click or F2 edits a cell, Ctrl+0 sets NULL";
    const std::wstring& hint = ui.Measure(help, Font::Caption) <= hintR - hintX ? help : keyText;
    if (ui.Measure(hint, Font::Caption) <= hintR - hintX)
        ui.Text(hint, D2D1::RectF(hintX, y, hintR, y + h), Font::Caption, t.textSecondary);
}

// One row as name / value pairs (issue #89): a 40-column row in a grid is a sideways scroll.
void PaintRecordView(App& app, Document* d, ResultSet& rs, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.Fill(r, t.grid);
    if (rs.data.rows.empty()) return;
    rs.grid.curRow = std::clamp(rs.grid.curRow, 0, static_cast<int>(rs.data.rows.size()) - 1);
    const sqc::Row& row = rs.data.rows[rs.grid.curRow];
    const size_t cols = rs.data.columns.size();
    float nameW = 120;
    for (const auto& c : rs.data.columns) nameW = std::max(nameW, ui.Measure(Widen(c.name), Font::GridStrong) + 24);
    nameW = std::min(nameW, std::max(120.0f, RectWidth(r) * 0.4f));
    const float contentH = cols * kRecordRowH + 8;
    const Id id = MakeId("result.recordview", reinterpret_cast<uintptr_t>(&rs));
    if (ui.Hovered(id, r)) rs.recordScroll -= ui.in.wheel * kRecordRowH * 3;
    rs.recordScroll = std::clamp(rs.recordScroll, 0.0f, std::max(0.0f, contentH - RectHeight(r)));
    ui.PushClip(r);
    for (size_t c = 0; c < cols; ++c) {
        const float y = r.top + 4 + c * kRecordRowH - rs.recordScroll;
        if (y + kRecordRowH < r.top || y > r.bottom) continue;
        const Rect line = D2D1::RectF(r.left, y, r.right - 12, y + kRecordRowH);
        const bool hov = ui.layer == ui.inputLayer && Contains(line, ui.in.mouseX, ui.in.mouseY);
        if (hov) ui.Fill(line, t.subtleHover);
        ui.Text(Widen(rs.data.columns[c].name), D2D1::RectF(r.left + 12, y, r.left + nameW - 8, y + kRecordRowH), Font::GridStrong,
                t.textSecondary);
        const sqc::Cell empty{"", true};
        const sqc::Cell& cell = c < row.size() ? row[c] : empty;
        const Rect vr = D2D1::RectF(r.left + nameW, y, r.right - 20, y + kRecordRowH);
        if (cell.null)
            ui.Text(L"NULL", vr, Font::GridItalic, t.gridNull);
        else
            ui.Text(CellDisplayText(cell), vr, Font::Grid, t.text);
        ui.Line(r.left + 8, y + kRecordRowH - 0.5f, r.right - 20, y + kRecordRowH - 0.5f, t.gridLine);
        if (hov && ui.in.doubleClick) app.OpenValueViewer(d, rs, rs.grid.curRow, static_cast<int>(c));  // issue #97
        if (hov && ui.in.rightReleased) SetClipboardText(cell.null ? L"" : Widen(cell.text));
        if (hov) ui.Tooltip(L"Double-click to see the value in full; right-click copies it");
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("result.recordview.scroll"), D2D1::RectF(r.right - 12, r.top, r.right, r.bottom), rs.recordScroll, contentH,
                 RectHeight(r));
}

// The status bar's figures for a selection of more than one cell (issue #89).
std::wstring SelectionFigures(const ResultSet& rs) {
    const sqc::CellRange sel = GridSelection(rs.grid, rs.data);
    if (sel.Empty() || (sel.row0 == sel.row1 && sel.col0 == sel.col1)) return {};
    const sqc::CellStats s = sqc::SelectionStats(rs.data, sel);
    std::wstring out = L"Count " + sqc::FormatCount(s.values);
    if (s.numbers > 0)
        out += L"  \u00B7  Sum " + Figure(s.sum) + L"  \u00B7  Avg " + Figure(s.sum / static_cast<double>(s.numbers)) + L"  \u00B7  Min " +
               Figure(s.min) + L"  \u00B7  Max " + Figure(s.max);
    return out;
}
