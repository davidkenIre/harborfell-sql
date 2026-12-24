// Run script as text (issue #104): a script of several statements answers in one log, the way
// SQL*Plus prints it, rather than with a grid tab for every SELECT in it. Twenty SELECTs in a
// script used to open twenty Result tabs, to be clicked through one by one to see what ran;
// here they read top to bottom, in order, with the DML counts and errors between them.
//
// The results are still collected as ResultSets (Document::results), as for a grid run: History
// and Messages are unchanged, and a table in the log opens in a grid tab on a double-click
// without running anything again. Only the panel's tabs differ (EditorPage.cpp PaintResults):
// Output and Messages. F9 on one statement, and F5 on a script of one, keep their grid - that
// result is the one being looked at. The setting "Run script shows text output" turns it off.

#include <algorithm>
#include <cmath>

#include "App.h"
#include "ResultData.h"
#include "Sql.h"
#include "Text.h"

using sqc::Widen;
using Style = Document::OutputLine::Style;

namespace {

// A table this long is a page of text nobody reads to the end; the grid is a double-click away.
constexpr size_t kTextRows = 1000;
constexpr float kLineH = 18;

// The statement's first line, as SQL*Plus echoes it.
std::wstring EchoLine(const std::wstring& sql) {
    size_t b = sql.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return L"SQL>";
    size_t e = sql.find_first_of(L"\r\n", b);
    std::wstring first = sql.substr(b, e == std::wstring::npos ? std::wstring::npos : e - b);
    const bool more = e != std::wstring::npos && sql.find_first_not_of(L" \t\r\n", e) != std::wstring::npos;
    if (first.size() > 200) first = first.substr(0, 200) + L"...";
    return L"SQL> " + first + (more ? L" ..." : L"");
}

std::wstring Counted(uint64_t n, const wchar_t* one, const wchar_t* many) {
    return sqc::FormatCount(n) + L" " + (n == 1 ? one : many);
}

}  // namespace

void App::AppendScriptOutput(Document& d, const sqc::SessionEvent& e, const std::wstring& sql) {
    auto add = [&](std::wstring text, Style style = Style::Plain, int result = -1) {
        d.outputWidest = std::max(d.outputWidest, text.size());
        d.output.push_back({std::move(text), style, result});
    };
    add(EchoLine(sql), Style::Statement);
    // The statement's results, in order: a MySQL CALL can return several.
    bool any = false;
    for (int ri = 0; ri < static_cast<int>(d.results.size()); ++ri) {
        const ResultSet& rs = *d.results[ri];
        if (rs.statementIndex != e.statement) continue;
        any = true;
        const sqc::ResultData& data = rs.data;
        if (data.rows.empty()) {
            add(L"no rows selected", Style::Note);
        } else {
            for (auto& line : sqc::TextTable(data, kTextRows)) add(std::move(line), Style::Plain, ri);
            const size_t shown = std::min(kTextRows, data.rows.size());
            std::wstring note = Counted(data.rows.size(), L"row selected", L"rows selected");
            if (shown < data.rows.size()) note += L"; the first " + sqc::FormatCount(shown) + L" shown here";
            if (data.limited) note += L" (the fetch limit: there are more)";
            note += L".  Double-click the table to open it in a grid.";
            add(std::move(note), Style::Note, ri);
        }
    }
    if (e.error) {
        std::wstring msg = Widen(e.message);
        size_t start = 0;
        bool firstLine = true;
        while (start <= msg.size()) {
            size_t nl = msg.find(L'\n', start);
            std::wstring line = msg.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            add((firstLine ? L"ERROR: " : L"       ") + line, Style::Error);
            firstLine = false;
            if (nl == std::wstring::npos) break;
            start = nl + 1;
        }
    } else if (!any) {
        const std::wstring kw = sqc::FirstKeyword(sql);
        // DDL reports 0 rows affected on SQLite and MySQL (a CREATE TABLE ... AS SELECT too):
        // "0 rows affected." under a CREATE reads as if it had done nothing.
        if (e.affected >= 0 && sqc::Classify(sql) != sqc::StatementKind::Ddl) {
            const wchar_t* verb = kw == L"INSERT" || kw == L"REPLACE" ? L"inserted"
                                  : kw == L"UPDATE"                   ? L"updated"
                                  : kw == L"DELETE"                   ? L"deleted"
                                  : kw == L"MERGE"                    ? L"merged"
                                                                      : L"affected";
            add(sqc::FormatCount(static_cast<uint64_t>(e.affected)) + (e.affected == 1 ? L" row " : L" rows ") + verb + L".",
                Style::Note);
        } else {
            add((kw.empty() ? std::wstring(L"Statement") : kw) + L" done.", Style::Note);
        }
    }
    if (!e.error && !e.message.empty()) add(Widen(e.message), Style::Note);
    for (const auto& l : e.output) add(Widen(l));
    if (e.outputCut) add(L"(more DBMS_OUTPUT was written; the rest was dropped)", Style::Note);
    add(L"Elapsed: " + sqc::FormatDuration(e.elapsed), Style::Note);
    add(L"");
}

void CopyScriptOutput(const Document& d) {
    std::wstring text;
    for (const auto& l : d.output) text += l.text + L"\r\n";
    SetClipboardText(text);
}

// A copy of one of the log's results in a new tab's grid: the data is already here, so nothing
// runs again (a SELECT with side effects, or one that took minutes, should not).
void App::OpenResultInTab(const Document& from, int result) {
    if (result < 0 || result >= static_cast<int>(from.results.size())) return;
    const ResultSet& src = *from.results[result];
    Document& doc = NewDocument(src.statement, from.title + L" \u00B7 result");
    auto rs = std::make_unique<ResultSet>();
    rs->data = src.data;
    rs->statement = src.statement;
    rs->statementIndex = 0;
    rs->elapsed = src.elapsed;
    doc.results.push_back(std::move(rs));
    doc.resultTab = 0;
}

void PaintScriptOutput(App& app, Document& d, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.Fill(r, t.grid);
    if (d.output.empty()) {
        ui.Text(d.running ? L"Running\u2026" : L"No output.", D2D1::RectF(r.left + 16, r.top + 8, r.right, r.top + 36), Font::Body,
                t.textSecondary);
        return;
    }
    const Rect view = D2D1::RectF(r.left, r.top, r.right - 12, r.bottom - 12);
    const float charW = ui.Measure(L"0000000000", Font::Mono) / 10;
    const float contentH = d.output.size() * kLineH + 12;
    const float contentW = d.outputWidest * charW + 24;
    const Id id = MakeId("script.output");
    if (ui.Hovered(id, view)) {
        // Shift+wheel, or a tilt wheel, scrolls across: a wide table is the usual case here.
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (shift)
            d.outputScrollX -= ui.in.wheel * charW * 12;
        else
            d.outputScroll -= ui.in.wheel * kLineH * 3;
        d.outputScrollX += ui.in.hwheel * charW * 12;
    }
    const float maxY = std::max(0.0f, contentH - RectHeight(view));
    d.outputScroll = std::clamp(d.outputScroll, 0.0f, maxY);
    d.outputScrollX = std::clamp(d.outputScrollX, 0.0f, std::max(0.0f, contentW - RectWidth(view)));

    ui.PushClip(view);
    const size_t first = static_cast<size_t>(std::max(0.0f, (d.outputScroll - 6) / kLineH));
    const float x0 = view.left + 12 - d.outputScrollX;
    for (size_t i = first; i < d.output.size(); ++i) {
        const float y = view.top + 6 + i * kLineH - d.outputScroll;
        if (y > view.bottom) break;
        const auto& line = d.output[i];
        const Rect lr = D2D1::RectF(view.left, y, view.right, y + kLineH);
        const bool hov = line.result >= 0 && ui.layer == ui.inputLayer && Contains(lr, ui.in.mouseX, ui.in.mouseY);
        if (hov) {
            // The whole table lights up, so it is plain what a double-click opens.
            ui.Fill(lr, t.subtleHover);
            if (ui.in.doubleClick) {
                const int result = line.result;
                app.Defer([&app, &d, result] { app.OpenResultInTab(d, result); });
            }
            ui.Tooltip(L"Double-click to open this result in a grid");
        }
        if (line.text.empty()) continue;
        const Color c = line.style == Style::Error       ? t.danger
                        : line.style == Style::Statement ? t.accent
                        : line.style == Style::Note      ? t.textSecondary
                                                         : t.text;
        const Font f = line.style == Style::Statement || line.style == Style::Error ? Font::MonoStrong : Font::Mono;
        ui.Text(line.text, D2D1::RectF(x0, y, x0 + line.text.size() * charW + 40, y + kLineH), f, c);
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("script.output.v"), D2D1::RectF(r.right - 12, r.top, r.right, r.bottom - 12), d.outputScroll, contentH,
                 RectHeight(view));
    ui.HScrollBar(MakeId("script.output.h"), D2D1::RectF(r.left, r.bottom - 12, r.right - 12, r.bottom), d.outputScrollX, contentW,
                  RectWidth(view));
}
