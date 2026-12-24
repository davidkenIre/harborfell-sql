// Query history (issue #10): every statement run, kept in a SQLite file in %LOCALAPPDATA%
// (HistoryStore), searchable, and one double-click from the editor again.

#include <algorithm>
#include <ctime>

#include "App.h"
#include "Text.h"

namespace {

std::wstring g_filter;
TextBoxState g_filterState;
TableState g_table{0, -1, 0, true};
std::vector<sqc::HistoryEntry> g_rows;
uint64_t g_loadedRevision = 0;
std::wstring g_loadedFilter;
int g_sortedBy = -2;
bool g_sortedDesc = true;

std::wstring When(int64_t unix) {
    const time_t t = static_cast<time_t>(unix);
    tm local{};
    localtime_s(&local, &t);
    const time_t now = time(nullptr);
    tm today{};
    localtime_s(&today, &now);
    wchar_t buffer[64];
    if (local.tm_year == today.tm_year && local.tm_yday == today.tm_yday)
        wcsftime(buffer, 64, L"Today %H:%M:%S", &local);
    else
        wcsftime(buffer, 64, L"%d %b %Y %H:%M", &local);
    return buffer;
}

std::wstring OneLine(const std::wstring& sql) {
    std::wstring s;
    for (wchar_t c : sqc::TrimView(sql)) {
        if (c == L'\r') continue;
        if (c == L'\n' || c == L'\t') c = L' ';
        if (c == L' ' && !s.empty() && s.back() == L' ') continue;
        s += c;
        if (s.size() > 300) break;
    }
    return s;
}

void Sort() {
    const int col = g_table.sortColumn;
    const bool desc = g_table.sortDescending;
    auto key = [&](const sqc::HistoryEntry& a, const sqc::HistoryEntry& b) {
        switch (col) {
            case 1: return a.connection < b.connection;
            case 2: return a.sql < b.sql;
            case 3: return a.seconds < b.seconds;
            case 4: return a.rows < b.rows;
            case 5: return a.ok < b.ok;
            default: return a.id < b.id;
        }
    };
    std::stable_sort(g_rows.begin(), g_rows.end(), [&](const auto& a, const auto& b) { return desc ? key(b, a) : key(a, b); });
    g_sortedBy = col;
    g_sortedDesc = desc;
}

}  // namespace

void PaintHistoryPage(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;

    if (g_loadedRevision != app.historyRevision || g_loadedFilter != g_filter) {
        g_rows = app.history.Find(g_filter, 5000);
        g_loadedRevision = app.historyRevision;
        g_loadedFilter = g_filter;
        g_sortedBy = -2;
    }
    if (g_sortedBy != g_table.sortColumn || g_sortedDesc != g_table.sortDescending) Sort();
    const int sel = g_table.selected;
    const bool have = sel >= 0 && sel < static_cast<int>(g_rows.size());

    const Command commands[] = {
        {MakeId("history.open"), L"Open in editor", L'\uE8A7', have, ButtonStyle::Accent},
        {MakeId("history.copy"), L"Copy", L'\uE8C8', have},
    };
    int clicked = -1;
    std::wstring caption = app.history.IsOpen() ? sqc::FormatCount(g_rows.size()) + (g_rows.size() == 1 ? L" statement" : L" statements") +
                                                      (g_filter.empty() ? L"" : L" matching")
                                                : L"History is unavailable (the history file could not be opened)";
    const float top = PageHeader(app, c, L"History", caption, commands, &clicked);
    auto open = [&](int row) {
        app.NewDocument(g_rows[row].sql);
        app.Navigate(Page::Editor);
    };
    if (clicked == 0 && have) open(sel);
    if (clicked == 1 && have) SetClipboardText(g_rows[sel].sql);

    ui.TextBox(MakeId("history.filter"), MakeRect(c.left + 28, top, std::min(460.0f, RectWidth(c) - 56), 32), g_filter,
               g_filterState, L"Search statements", L'\uE721');

    const Rect table = D2D1::RectF(c.left + 20, top + 44, c.right - 20, c.bottom - 16);
    if (g_rows.empty()) {
        EmptyState(app, table, L'\uE81C', g_filter.empty() ? L"No history yet" : L"Nothing matches",
                   g_filter.empty() ? L"Every statement you run is kept here, with how long it took and what it returned."
                                    : L"No statement in the history contains that text.");
        return;
    }
    ui.FillRound(table, 6, t.card);
    ui.StrokeRound(Inflate(table, -0.5f, -0.5f), 6, t.cardStroke);
    static const TableColumn columns[] = {{L"When", 1.3f, false, true}, {L"Connection", 1.2f}, {L"Statement", 5.0f},
                                          {L"Time", 0.8f, true, true},  {L"Rows", 0.8f, true, true}, {L"Result", 0.9f}};
    const TableEvents ev = ui.Table(MakeId("history.table"), Inflate(table, -4, -4), columns, static_cast<int>(g_rows.size()),
                                    g_table, [&](int row, int col, const Rect& cell, bool) {
                                        const sqc::HistoryEntry& h = g_rows[row];
                                        switch (col) {
                                            case 0: ui.Text(When(h.when), cell, Font::Body, t.textSecondary); break;
                                            case 1: ui.Text(h.connection, cell, Font::Body, t.text); break;
                                            case 2: ui.Text(OneLine(h.sql), cell, Font::Mono, t.text); break;
                                            case 3:
                                                ui.Text(sqc::FormatDuration(h.seconds), cell, Font::Body, t.textSecondary,
                                                        DWRITE_TEXT_ALIGNMENT_TRAILING);
                                                break;
                                            case 4:
                                                if (h.rows >= 0)
                                                    ui.Text(sqc::FormatCount(static_cast<uint64_t>(h.rows)), cell, Font::Body,
                                                            t.textSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
                                                break;
                                            case 5:
                                                ui.Text(h.ok ? L"OK" : L"Error", cell, h.ok ? Font::Body : Font::BodyStrong,
                                                        h.ok ? t.success : t.danger);
                                                break;
                                        }
                                    });
    if (ev.activated >= 0) open(ev.activated);
    if (ev.contextRow >= 0) {
        const sqc::HistoryEntry h = g_rows[ev.contextRow];
        std::vector<MenuItem> items;  // issue #30: app-drawn
        items.push_back({L"Open in editor", {}, false, true, [&app, h] {
                             app.NewDocument(h.sql);
                             app.Navigate(Page::Editor);
                         }});
        items.push_back({L"Copy statement", {}, false, true, [h] { SetClipboardText(h.sql); }});
        if (!h.message.empty())
            items.push_back({h.ok ? L"Show message" : L"Show error", {}, false, true,
                             [&app, h] { app.ShowValue(h.ok ? L"Message" : L"Error", h.message + L"\n\n" + h.sql); }});
        app.ShowMenu(std::move(items));
    }
}
