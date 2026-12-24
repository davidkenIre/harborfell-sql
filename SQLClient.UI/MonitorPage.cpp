// The Monitor group's pages (issue #48): Sessions - who is connected and what each is doing -
// and Locks - who holds or waits for what. Read-only views of the server, loaded on the
// metadata connection (Session::LoadMonitor) so they still answer while the user's own query
// is the one stuck on a lock, and shown in the results grid, like the schema browser's tabs.
//
// Top SQL (issue #96) is the third: the statements that have cost the server most, sortable by
// any figure, each one a double-click from the editor.
//
// Kill session and Cancel running statement (issue #59) are the first actions on these rows,
// confirmed with the statement shown. Further actions wait for the actions framework
// (issue #41), which is meant to take these over.

#include <algorithm>
#include <ctime>

#include "App.h"
#include "Text.h"

namespace {

using sqc::MonitorView;
using sqc::Widen;

const wchar_t* Title(MonitorView view) {
    return view == MonitorView::Sessions ? L"Sessions" : view == MonitorView::Locks ? L"Locks" : L"Top SQL";
}

std::wstring Clock(time_t when) {
    tm local{};
    localtime_s(&local, &when);
    wchar_t buffer[32];
    wcsftime(buffer, 32, L"%H:%M:%S", &local);
    return buffer;
}

std::wstring RefreshLabel(int seconds) {
    if (seconds <= 0) return L"Auto-refresh off";
    return L"Every " + std::to_wstring(seconds) + L" s";
}

// The server's error, plus what usually fixes it: a monitoring view is the first thing an
// ordinary login is refused, and "table or view does not exist" does not say that.
std::wstring Explain(const App& app, const std::string& error) {
    std::wstring text = Widen(error);
    if (app.current.engine == sqc::EngineKind::Oracle && error.find("ORA-00942") != std::string::npos)
        text += L"\n\nReading sessions, locks and statements needs SELECT_CATALOG_ROLE (or SELECT ANY DICTIONARY) for this login.";
    else if (app.current.engine == sqc::EngineKind::MySql && error.find("PROCESS") != std::string::npos)
        text += L"\n\nThis needs the PROCESS privilege for this login.";
    else if (app.current.engine == sqc::EngineKind::MySql && error.find("performance_schema") != std::string::npos)
        text += L"\n\nTop SQL reads performance_schema: it needs SELECT on it, and the server started with it on.";
    return text;
}

}  // namespace

void PaintMonitorPage(App& app, const Rect& c, MonitorView view) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const bool sqlite = app.Connected() && app.current.engine == sqc::EngineKind::Sqlite;
    const bool usable = app.Connected() && !sqlite;

    // What is on screen, its time, and whether auto-refresh is due. The timer that wakes this
    // (App::UpdateTimers) only runs while a Monitor page is showing with auto-refresh on.
    BrowsedDetail* d = nullptr;
    if (usable) {
        app.LoadMonitor(view, false);
        d = &app.monitor[view];
        const int every = app.settings.monitorRefreshSeconds;
        if (every > 0 && d->loaded && !d->loading && app.ui.now - d->loadedAt >= every) app.LoadMonitor(view, true);
    }

    // Issue #59: Kill acts on the grid's current row - the highlighted one, also after a
    // right-click, which moves the selection to the row clicked.
    App::KillTarget target;
    const bool canKill = usable && d && d->loaded && d->error.empty() && app.KillTargetOf(*d, d->result.grid.curRow, target);
    const std::wstring refreshLabel = RefreshLabel(app.settings.monitorRefreshSeconds);
    const bool hideOwn = app.settings.monitorHideOwn;
    const bool top = view == MonitorView::TopSql;
    const int statementColumnAt = [&] {
        if (!d) return -1;
        for (size_t i = 0; i < d->result.data.columns.size(); ++i)
            if (d->result.data.columns[i].name == "Statement") return static_cast<int>(i);
        return -1;
    }();
    // Top SQL: the selected statement into a new editor tab, where it can be explained.
    auto openStatement = [&app, d, statementColumnAt] {
        if (!d || statementColumnAt < 0) return;
        const int row = d->result.grid.curRow;
        if (row < 0 || row >= static_cast<int>(d->result.data.rows.size())) return;
        const sqc::Cell& cell = d->result.data.rows[static_cast<size_t>(row)][static_cast<size_t>(statementColumnAt)];
        if (cell.null || cell.text.empty()) return;
        app.NewDocument(Widen(cell.text), L"Top SQL");
        app.Navigate(Page::Editor);
    };
    const bool canOpen = top && usable && d && d->loaded && d->error.empty() && statementColumnAt >= 0 && !d->result.data.rows.empty();
    const Command topCommands[] = {
        {MakeId("monitor.open"), L"Open in editor", L'\uE8A7', canOpen, ButtonStyle::Subtle,
         L"The selected statement in a new editor tab, to explain or run"},
        {MakeId("monitor.refresh"), L"Refresh", L'\uE72C', usable && d && !d->loading, ButtonStyle::Accent},
        {MakeId("monitor.auto"), refreshLabel, L'\uE916', usable, ButtonStyle::Subtle,
         L"Reload this page on its own while it is showing"},
    };
    const Command commands[] = {
        {MakeId("monitor.own"), hideOwn ? L"Show this app" : L"Hide this app", hideOwn ? L'\uE7B3' : L'\uED1A', usable,
         ButtonStyle::Subtle, L"List or hide this app's own other connections"},
        {MakeId("monitor.kill"), L"Kill session\u2026", L'\uE711', canKill, ButtonStyle::Danger,
         L"End the selected row's session; asks first"},
        {MakeId("monitor.refresh"), L"Refresh", L'\uE72C', usable && d && !d->loading, ButtonStyle::Accent},
        {MakeId("monitor.auto"), refreshLabel, L'\uE916', usable, ButtonStyle::Subtle,
         L"Reload this page on its own while it is showing"},
    };
    int clicked = -1;
    std::wstring caption = L"Not connected";
    if (app.Connected()) {
        caption = app.current.name + L"  \u00B7  " + app.serverVersion;
        // Kept while a refresh runs, so auto-refresh does not make the caption flicker.
        // loadedAt is the UI's clock (seconds); the wall time is now less its age.
        if (d && d->loaded)
            caption += L"  \u00B7  As of " + Clock(time(nullptr) - static_cast<time_t>(app.ui.now - d->loadedAt));
    }
    Rect clickedRect{};
    const float top0 = top ? PageHeader(app, c, Title(view), caption, topCommands, &clicked, &clickedRect)
                           : PageHeader(app, c, Title(view), caption, commands, &clicked, &clickedRect);
    if (top && clicked >= 0) {
        if (clicked == 0) openStatement();
        clicked = clicked == 0 ? -1 : clicked + 1;  // Refresh and auto-refresh, numbered as below
    }
    if (clicked == 0) {
        app.settings.monitorHideOwn = !hideOwn;
        app.settings.Save();
        app.LoadMonitor(sqc::MonitorView::Sessions, true);
        app.LoadMonitor(sqc::MonitorView::Locks, true);
    }
    if (clicked == 1 && canKill) app.KillMonitorSession(view, target, sqc::KillKind::Session);
    if (clicked == 2) app.LoadMonitor(view, true);
    if (clicked == 3) {
        std::vector<MenuItem> items;  // issue #30: app-drawn
        for (int seconds : {0, 5, 10, 30, 60})
            items.push_back({seconds ? L"Every " + std::to_wstring(seconds) + L" seconds" : std::wstring(L"Off"), {},
                             app.settings.monitorRefreshSeconds == seconds, true, [&app, seconds] {
                                 app.settings.monitorRefreshSeconds = seconds;
                                 app.settings.Save();
                             }});
        app.ShowMenu(std::move(items), &clickedRect);  // under the button, not at the mouse (issue #53)
    }

    const Rect area = D2D1::RectF(c.left + 20, top0, c.right - 20, c.bottom - 20);
    if (!app.Connected()) {
        const float by = EmptyState(app, area, view == MonitorView::Sessions ? L'\uE716' : top ? L'\uEC4A' : L'\uE72E', L"Not connected",
                                    view == MonitorView::Sessions ? L"Connect to a database to see who else is connected and what each session is doing."
                                    : top ? L"Connect to a database to see which statements have cost the server most."
                                          : L"Connect to a database to see which sessions hold locks and which are waiting.");
        const float bw = 140;
        if (ui.Button(MakeId("monitor.connect"), MakeRect((c.left + c.right - bw) / 2, by, bw, 32), L"Connect\u2026", 0,
                      ButtonStyle::Accent))
            app.OpenConnections();
        return;
    }
    if (sqlite) {
        EmptyState(app, area, L'\uE946', L"Not available for SQLite",
                   L"A SQLite database is a file that each program opens itself: there is no server, so no sessions to list, "
                   L"no lock table to read and no statement statistics kept.");
        return;
    }

    ui.FillRound(area, 6, t.card);
    ui.StrokeRound(Inflate(area, -0.5f, -0.5f), 6, t.cardStroke);
    const Rect body = Inflate(area, -12, -12);
    if (!d->loaded) {
        ui.ProgressRing(body.left + 24, body.top + 20, 8, t.accent);
        return;
    }
    auto message = [&](const std::wstring& text) {
        ui.Glyph(L'\uE946', MakeRect(body.left + 8, body.top + 6, 20, 24), t.textSecondary, Font::IconSmall);
        const float w = RectWidth(body) - 48;
        const float h = std::max(24.0f, ui.MeasureHeight(text, Font::BodyWrap, w) + 4);
        ui.Text(text, MakeRect(body.left + 36, body.top + 6, w, h), Font::BodyWrap, t.textSecondary);
    };
    if (!d->error.empty()) {
        message(L"This could not be read: " + Explain(app, d->error));
        return;
    }
    const std::wstring hiddenNote =
        d->hiddenOwn == 0 ? L""
                          : L"  \u00B7  " + sqc::FormatCount(d->hiddenOwn) + L" of this app's own hidden";
    if (d->result.data.rows.empty()) {
        message((view == MonitorView::Sessions ? std::wstring(L"This login can see no sessions.")
                 : top ? std::wstring(L"The server has no statement statistics yet.")
                       : std::wstring(L"Nothing is locked: no session that this login can see holds or "
                                      L"waits for a lock.")) +
                (d->hiddenOwn ? L" (This app's own are hidden: Show this app lists them.)" : L""));
        return;
    }
    // Issue #57: the selected session's statement in full, under the grid, where the grid's
    // own column has room for its first words only.
    const int statementColumn = view == MonitorView::Locks ? -1 : statementColumnAt;
    std::wstring statement;
    const int row = d->result.grid.curRow;
    if (statementColumn >= 0 && row >= 0 && row < static_cast<int>(d->result.data.rows.size())) {
        const sqc::Cell& cell = d->result.data.rows[static_cast<size_t>(row)][static_cast<size_t>(statementColumn)];
        if (!cell.null) statement = Widen(cell.text);
    }
    const float detailH = statementColumn >= 0 ? 92.0f : 0.0f;
    const Rect grid = D2D1::RectF(body.left, body.top, body.right, body.bottom - 26 - detailH);
    d->result.grid.maxAutoWidth = 240;  // issue #57
    d->result.grid.sortable = top;     // issue #96: by elapsed time, CPU, executions, buffer gets...
    const GridEvents ev = DataGrid(ui, MakeId("monitor.grid", static_cast<int>(view)), grid, d->result.data, d->result.grid);
    if (top && ev.sortClicked >= 0) {  // as the editor's grid does: ascending, descending, then as fetched
        sqc::RowView& v = d->result.view;
        if (v.sortColumn != ev.sortClicked) {
            v.sortColumn = ev.sortClicked;
            v.descending = !d->result.data.columns[static_cast<size_t>(ev.sortClicked)].type.empty() &&
                           d->result.data.columns[static_cast<size_t>(ev.sortClicked)].numeric;  // a figure: largest first
        } else if (v.descending == d->result.data.columns[static_cast<size_t>(ev.sortClicked)].numeric) {
            v.descending = !v.descending;
        } else {
            v.sortColumn = -1;
        }
        app.ApplyResultView(d->result);
    }
    if (detailH > 0) {
        const Rect box = D2D1::RectF(body.left, grid.bottom + 8, body.right, grid.bottom + detailH - 4);
        ui.FillRound(box, 4, t.editor);
        ui.StrokeRound(Inflate(box, -0.5f, -0.5f), 4, t.controlStroke);
        const Rect inner = Inflate(box, -10, -6);
        if (statement.empty()) {
            ui.Text(top ? L"No statement text." : L"The selected session is running no statement.", inner, Font::Caption, t.textSecondary);
        } else {
            IDWriteTextFormat* f = ui.Format(Font::Mono);
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            ui.PushClip(inner);
            ui.Text(statement, inner, Font::Mono, t.text, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            ui.PopClip();
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            if (ui.Hovered(MakeId("monitor.statement"), box))
                ui.Tooltip(top ? L"Double-click a row to open its statement in the editor" : L"Double-click the Statement cell to see it whole");
        }
    }
    if (top && ev.openRow >= 0) {
        openStatement();
    } else if (ev.openRow >= 0 && !app.OpenDetailRow(*d, ev.openRow)) {
        app.OpenValueViewer(nullptr, d->result, ev.openRow, ev.openCol);  // issue #97
    }
    if (ev.contextMenu) {
        std::vector<MenuItem> leading;
        if (top && statementColumnAt >= 0) leading.push_back({L"Open in editor", {}, false, true, openStatement});
        if (App::KillTarget at; app.KillTargetOf(*d, d->result.grid.curRow, at)) {
            leading.push_back({L"Kill " + at.who + L"\u2026", {}, false, true,
                               [&app, view, at] { app.KillMonitorSession(view, at, sqc::KillKind::Session); }});
            leading.push_back({L"Cancel its running statement\u2026", {}, false, true,
                               [&app, view, at] { app.KillMonitorSession(view, at, sqc::KillKind::Statement); }});
        }
        ShowResultGridMenu(app, &d->result, std::move(leading));
    }
    const size_t n = d->result.data.rows.size();
    std::wstring foot = sqc::FormatCount(n) + (n == 1 ? L" row" : L" rows");
    if (d->result.data.limited) foot = L"First " + foot;
    foot += hiddenNote;
    if (d->nameColumn >= 0) foot += L"  \u00B7  Double-click a row to open its object in the schema browser";
    ui.Text(foot, D2D1::RectF(body.left + 4, body.bottom - 22, body.right, body.bottom), Font::Caption, t.textTertiary);
}
