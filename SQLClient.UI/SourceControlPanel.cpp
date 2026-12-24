// Source control (issue #17): the instance's git folder - its branch, its changed files with a
// commit message, Pull / Push and new branches. Everything runs on
// the git worker; the panel only shows the last answer and what is in progress.
//
// Issue #27 moved it from a page of its own into the SQL editor's dock, as a tab beside the
// assistant. As a page, seeing what a save had changed, or committing it, meant leaving the
// code; VS Code's side bar is the model. The dock is a narrow column (280px up), so the page's
// wide rows became a stack: branch and Pull / Push, the message and Commit, then the changes
// as one line each (file name, its folder dimmed, a status letter). Export from the database
// moved to a page of its own (issue #28), and creating a branch into the branch dropdown,
// which is drawn here too (issue #29).

#include <algorithm>
#include <cmath>

#include "App.h"
#include "Text.h"

namespace {

// The path as the panel shows it: relative to the instance root when it is inside it.
std::wstring Shown(const GitState& g, const std::wstring& path) {
    const std::wstring& prefix = g.info.prefix;
    if (!prefix.empty() && path.size() > prefix.size() && _wcsnicmp(path.c_str(), prefix.c_str(), prefix.size()) == 0)
        return path.substr(prefix.size());
    return path;
}

bool Excluded(const GitState& g, const std::wstring& path) {
    return std::find(g.excluded.begin(), g.excluded.end(), path) != g.excluded.end();
}

// "HR\procedure\ADD_JOB.prc" -> "ADD_JOB.prc" and "HR\procedure": in a narrow column the file
// name has to come first, or every row reads "HR\procedure\..." and nothing else.
void SplitPath(const std::wstring& path, std::wstring& name, std::wstring& folder) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        name = path;
        folder.clear();
    } else {
        name = path.substr(slash + 1);
        folder = path.substr(0, slash);
    }
}

// One pickable row of the branch dropdown (issue #29).
struct BranchRow {
    enum class Kind { Local, Remote, Create } kind;
    std::wstring name;
};

bool ContainsNoCase(const std::wstring& text, const std::wstring& part) {
    if (part.empty()) return true;
    auto eq = [](wchar_t a, wchar_t b) { return towupper(a) == towupper(b); };
    return std::search(text.begin(), text.end(), part.begin(), part.end(), eq) != text.end();
}

// Local branches, then remote ones not already checked out (picking origin/x when x exists is
// the same branch), each kept if it contains the filter; then, if the filter names no branch,
// creating it. Enter takes the first row, so a typed name that matches goes to the match.
std::vector<BranchRow> BranchRows(const GitState& g, const std::wstring& typed) {
    const std::wstring filter(sqc::TrimView(typed));
    std::vector<BranchRow> rows;
    bool exists = false;
    for (const auto& b : g.branches.local) {
        exists = exists || b == filter;
        if (ContainsNoCase(b, filter)) rows.push_back({BranchRow::Kind::Local, b});
    }
    for (const auto& r : g.branches.remote) {
        const std::wstring local = r.substr(r.find(L'/') + 1);
        if (std::find(g.branches.local.begin(), g.branches.local.end(), local) != g.branches.local.end()) continue;
        exists = exists || local == filter || r == filter;
        if (ContainsNoCase(r, filter)) rows.push_back({BranchRow::Kind::Remote, r});
    }
    if (!filter.empty() && !exists) rows.push_back({BranchRow::Kind::Create, filter});
    return rows;
}

void PickBranch(App& app, const BranchRow& row) {
    app.CloseBranchFlyout();
    if (row.kind == BranchRow::Kind::Create)
        app.Defer([&app, name = row.name] { app.GitCreateBranch(name); });
    else if (!(row.kind == BranchRow::Kind::Local && row.name == app.git.info.branch))
        app.Defer([&app, row] { app.GitSwitch(row.name, row.kind == BranchRow::Kind::Remote); });
}

const Id kBranchFilterId = MakeId("git.branch.filter");

std::wstring InstanceName(const App& app) {
    const int i = app.FindInstance(app.current.instanceId);
    return i >= 0 ? app.instances[static_cast<size_t>(i)].name : app.current.name;
}

}  // namespace

float PaintDockTabs(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    using Tab = Settings::DockTab;
    struct TabInfo {
        Tab tab;
        const wchar_t* label;
    };
    // Without an API key the assistant leaves no trace (issue #15). Debug is there only while a
    // run is showing (issue #52).
    std::vector<TabInfo> tabs;
    if (app.AssistantAvailable()) tabs.push_back({Tab::Assistant, L"Assistant"});
    tabs.push_back({Tab::SourceControl, L"Source control"});
    if (app.DebugBarVisible()) tabs.push_back({Tab::Debug, L"Debug"});
    if (tabs.size() == 1) {  // one panel, so a title
        ui.Text(L"Source control", D2D1::RectF(r.left + 14, r.top, r.right, r.top + 40), Font::BodyStrong, t.text);
        return r.left + 14 + std::ceil(ui.Measure(L"Source control", Font::BodyStrong));
    }
    float x = r.left + 6;
    for (const auto& tb : tabs) {
        const bool selected = app.settings.dockTab == tb.tab;
        const float w = std::ceil(ui.Measure(tb.label, Font::BodyStrong)) + 20;
        const Rect tr = MakeRect(x, r.top + 4, w, 32);
        bool hov = false, pr = false;
        if (ui.Behavior(MakeId("dock.tab", static_cast<size_t>(tb.tab)), tr, &hov, &pr) && !selected) {
            const Tab tab = tb.tab;
            app.Defer([&app, tab] {
                if (tab == Tab::Debug) {
                    app.settings.dockTab = Tab::Debug;  // not saved: it is the run's
                    app.Invalidate();
                } else {
                    tab == Tab::Assistant ? app.ShowAssistant(false) : app.ShowSourceControl();
                }
            });
        }
        if (hov && !selected) ui.FillRound(tr, 4, t.subtleHover);
        ui.Text(tb.label, tr, selected ? Font::BodyStrong : Font::Body, selected ? t.text : t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_CENTER);
        if (selected) ui.FillRound(D2D1::RectF(tr.left + 10, tr.bottom - 3, tr.right - 10, tr.bottom), 1.5f, t.accent);
        if (ui.Hovered(MakeId("dock.tab", static_cast<size_t>(tb.tab)), tr))
            ui.Tooltip(tb.tab == Tab::Assistant       ? L"Assistant (Ctrl+Shift+A)"
                       : tb.tab == Tab::SourceControl ? L"Source control (Ctrl+Shift+G)"
                                                      : L"The debug run: call stack, variables, watches, output");
        x += w + 2;
    }
    return x;
}

void App::ToggleSourceControl() {
    if (settings.dockVisible && page == Page::Editor &&
        (settings.dockTab == Settings::DockTab::SourceControl || !AssistantAvailable())) {
        settings.dockVisible = false;
        SaveSettings();
        Invalidate();
        return;
    }
    ShowSourceControl();
}

void App::ShowSourceControl() {
    settings.dockVisible = true;
    settings.dockTab = Settings::DockTab::SourceControl;
    SaveSettings();
    Navigate(Page::Editor);
    // Opening it is the moment to look again: files saved since the last read show up.
    if (!git.folder.empty() && git.busy.empty() && !git.loading) RefreshGit(false);
    Invalidate();
}

void PaintSourceControlPanel(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    GitState& g = app.git;
    const bool ready = g.Ready();
    const bool idle = g.busy.empty();

    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);

    // Header: the dock's tabs, Refresh, hide.
    PaintDockTabs(app, D2D1::RectF(r.left, r.top, r.right - 84, r.top + 40));
    const Rect refreshR = MakeRect(r.right - 76, r.top + 4, 32, 32), hideR = MakeRect(r.right - 40, r.top + 4, 32, 32);
    if (ui.Button(MakeId("git.refresh"), refreshR, L"", L'\uE72C', ButtonStyle::Subtle, !g.folder.empty() && idle))
        g.info.ok ? app.RefreshGit(true) : app.RefreshGit(false);
    if (ui.Hovered(MakeId("git.refresh"), refreshR)) ui.Tooltip(L"Read the folder again and fetch from the remote");
    if (ui.Button(MakeId("git.hide"), hideR, L"", L'\uE76C', ButtonStyle::Subtle)) {
        app.settings.dockVisible = false;
        app.SaveSettings();
    }
    if (ui.Hovered(MakeId("git.hide"), hideR)) ui.Tooltip(L"Hide the panel (Ctrl+Shift+G)");

    // Where it stands with the remote, under the tabs; the folder itself is the tooltip.
    std::wstring caption;
    if (g.folder.empty())
        caption = app.Connected() || app.connecting ? L"No git folder for " + InstanceName(app) : L"Not connected";
    else if (ready) {
        caption = InstanceName(app);
        if (g.info.upstream.empty())
            caption += L"  \u00B7  not published";
        else if (g.info.ahead == 0 && g.info.behind == 0)
            caption += L"  \u00B7  up to date with " + g.info.upstream;
        else
            caption += L"  \u00B7  " + std::to_wstring(g.info.ahead) + L" ahead, " + std::to_wstring(g.info.behind) + L" behind " +
                       g.info.upstream;
    } else {
        caption = g.folder;
    }
    const Rect capR = D2D1::RectF(r.left + 14, r.top + 34, r.right - 14, r.top + 52);
    ui.Text(caption, capR, Font::Caption, t.textSecondary);
    if (!g.folder.empty() && ui.Hovered(MakeId("git.caption"), capR)) ui.Tooltip(g.folder);

    const float pad = 14;
    const float x0 = r.left + pad, w = RectWidth(r) - 2 * pad;
    const Rect body = D2D1::RectF(r.left + 1, r.top + 60, r.right - 1, r.bottom - 4);
    auto centredText = [&](std::wstring_view text, float y, Font font, Color c) {
        const float h = ui.MeasureHeight(text, Font::CaptionWrap, w);
        ui.Text(text, D2D1::RectF(x0, y, x0 + w, y + h + 2), font, c, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        return h;
    };

    if (g.folder.empty()) {
        // Start here: a new repository, or one that already exists. Either way the folder is
        // saved on the instance (issue #23), and the Database export page fills it (issue #28).
        const bool can = app.Connected() && idle;
        float y = body.top + 24;
        ui.Glyph(L'\uE895', MakeRect(x0, y, w, 56), t.textTertiary, Font::IconLarge);
        y += 66;
        ui.Text(L"No git repository", D2D1::RectF(x0, y, x0 + w, y + 24), Font::BodyStrong, t.text, DWRITE_TEXT_ALIGNMENT_CENTER);
        y += 30;
        y += centredText(app.Connected() ? L"Create a repository for this instance's code, or use a folder in one you already have. "
                                           L"Then fill it from the database on the Database export page."
                                         : L"Connect first: the repository belongs to the connection's instance.",
                         y, Font::CaptionWrap, t.textSecondary) +
             16;
        if (ui.Button(MakeId("git.create.repo"), MakeRect(x0, y, w, 32), L"Create repository\u2026", 0, ButtonStyle::Accent, can))
            app.CreateRepository();
        y += 40;
        if (ui.Button(MakeId("git.use.repo"), MakeRect(x0, y, w, 32), L"Use existing folder\u2026", 0, ButtonStyle::Standard, can))
            app.UseExistingRepository();
        y += 44;
        const std::wstring line = !idle ? g.busy : g.result;
        if (!line.empty()) centredText(line, y, Font::CaptionWrap, !idle || g.resultOk ? t.textSecondary : t.danger);
        return;
    }
    if (!ready) {
        float y = body.top + 40;
        if (g.loading) {
            ui.ProgressRing(r.left + RectWidth(r) / 2, y + 10, 10, t.accent);
            ui.Text(L"Reading the working copy\u2026", D2D1::RectF(x0, y + 30, x0 + w, y + 54), Font::Body, t.textSecondary,
                    DWRITE_TEXT_ALIGNMENT_CENTER);
            return;
        }
        ui.Glyph(L'\uE7BA', MakeRect(x0, y, w, 56), t.textTertiary, Font::IconLarge);
        y += 66;
        ui.Text(L"The git folder isn't usable", D2D1::RectF(x0, y, x0 + w, y + 24), Font::BodyStrong, t.text, DWRITE_TEXT_ALIGNMENT_CENTER);
        y += 30;
        y += centredText(g.info.error, y, Font::CaptionWrap, t.textSecondary) + 16;
        if (ui.Button(MakeId("git.retry"), MakeRect(x0, y, w, 32), L"Try again")) app.RefreshGit(false);
        y += 40;
        // The git folder is the instance's (issue #23), set on the Instances page.
        if (ui.Button(MakeId("git.instances"), MakeRect(x0, y, w, 32), L"Instance settings")) app.Navigate(Page::Instances);
        return;
    }

    if (ui.Hovered(MakeId("git.body"), body)) g.scroll -= ui.in.wheel * 64;
    // Clamped before drawing too, with the height the last frame measured (issue #66). Clamping
    // only after drawing drew one frame past the end on every wheel notch, then snapped back: the
    // panel bounced.
    g.scroll = std::clamp(g.scroll, 0.0f, std::max(0.0f, g.contentH - RectHeight(body)));
    ui.PushClip(body);
    float y = body.top + 4 - g.scroll;

    // Branch (a dropdown, issue #29), Pull and Push.
    {
        const float ib = 36;
        const Rect branchR = MakeRect(x0, y, w - 2 * (ib + 4), 32);
        // Drawn here rather than with ui.Button: a dropdown reads as one when its label sits at
        // the left and the chevron at the right edge; ui.Button centres glyph and label together,
        // which left the chevron floating mid-button with empty space before it.
        bool hov = false, pr = false;
        if (idle && ui.Behavior(MakeId("git.branch"), branchR, &hov, &pr)) app.ToggleBranchFlyout(branchR);
        const bool open = app.BranchFlyoutIsOpen();
        if (open) {  // it follows the button as the panel scrolls, and closes when the button isn't drawn
            app.BranchPicker().anchor = branchR;
            app.BranchPicker().anchorSeen = true;
        }
        ui.FillRound(branchR, 4, pr || open ? t.controlPressed : hov ? t.controlHover : t.control);
        ui.StrokeRound(Inflate(branchR, -0.5f, -0.5f), 3.5f, open ? t.accent : t.controlStroke);
        ui.Line(branchR.left + 3, branchR.bottom - 0.5f, branchR.right - 3, branchR.bottom - 0.5f, open ? t.accent : t.controlStrokeBottom);
        const Color ink = idle ? t.text : t.textDisabled;
        ui.Glyph(L'\uEA3C', MakeRect(branchR.left + 10, branchR.top + 8, 16, 16), idle ? t.textSecondary : t.textDisabled);
        ui.PushClip(D2D1::RectF(branchR.left, branchR.top, branchR.right - 30, branchR.bottom));
        ui.Text(g.BranchLabel(), D2D1::RectF(branchR.left + 34, branchR.top, branchR.right - 30, branchR.bottom - 1), Font::Body, ink);
        ui.PopClip();
        ui.Glyph(open ? L'\uE70E' : L'\uE70D', MakeRect(branchR.right - 26, branchR.top + 10, 12, 12), idle ? t.textSecondary : t.textDisabled,
                 Font::IconSmall);
        if (hov && !open) ui.Tooltip(L"Switch branch, or create one");
        const Rect pullR = MakeRect(branchR.right + 4, y, ib, 32), pushR = MakeRect(pullR.right + 4, y, ib, 32);
        if (ui.Button(MakeId("git.pull"), pullR, L"", L'\uE896', ButtonStyle::Subtle, idle && !g.info.upstream.empty())) app.GitPull();
        if (ui.Hovered(MakeId("git.pull"), pullR))
            ui.Tooltip(g.info.upstream.empty() ? L"Pull: this branch isn't published yet" : L"Pull: bring in the remote's commits (fast-forward only)");
        if (ui.Button(MakeId("git.push"), pushR, L"", L'\uE898', ButtonStyle::Subtle, idle)) app.GitPush();
        if (ui.Hovered(MakeId("git.push"), pushR)) ui.Tooltip(L"Push: send this branch's commits to the remote");
        y += 42;
    }

    // What is happening, or what the last operation said.
    if (!idle || !g.result.empty()) {
        const Color tone = !idle ? t.accent : g.resultOk ? t.success : t.danger;
        const std::wstring& text = idle ? g.result : g.busy;
        const float th = std::max(20.0f, ui.MeasureHeight(text, Font::CaptionWrap, w - 48));
        const Rect sr = MakeRect(x0, y, w, th + 16);
        ui.FillRound(sr, 6, WithAlpha(tone, t.dark ? 0.12f : 0.07f));
        ui.StrokeRound(Inflate(sr, -0.5f, -0.5f), 6, WithAlpha(tone, 0.35f));
        if (!idle)
            ui.ProgressRing(sr.left + 18, sr.top + 18, 6, t.accent);
        else
            ui.Glyph(g.resultOk ? L'\uE930' : L'\uEA39', MakeRect(sr.left + 6, sr.top + 6, 24, 24), tone);
        ui.Text(text, D2D1::RectF(sr.left + 36, sr.top + 8, sr.right - 10, sr.bottom - 6), Font::CaptionWrap, t.text,
                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        y += RectHeight(sr) + 10;
    }

    // The message and Commit, above the list they apply to, as in VS Code.
    const size_t n = g.changes.size();
    size_t ticked = 0;
    for (const auto& ch : g.changes) ticked += !Excluded(g, ch.path);
    ui.TextBox(MakeId("git.message"), MakeRect(x0, y, w, 36), g.commitMessage, g.commitState, L"Commit message (what changed, and why)");
    if (ui.IsFocused(MakeId("git.message")) &&
        std::find(ui.in.keys.begin(), ui.in.keys.end(), static_cast<UINT>(VK_RETURN)) != ui.in.keys.end())
        app.Defer([&app] { app.GitCommit(); });
    y += 42;
    const std::wstring commitLabel =
        ticked == 0 ? std::wstring(L"Commit") : L"Commit " + sqc::FormatCount(ticked) + (ticked == 1 ? L" file" : L" files");
    if (ui.Button(MakeId("git.commit"), MakeRect(x0, y, w, 34), commitLabel, L'\uE73E', ButtonStyle::Accent,
                  idle && ticked > 0 && !sqc::IsBlank(g.commitMessage)))
        app.Defer([&app] { app.GitCommit(); });
    y += 46;

    // Changes, with a tick each: what the next commit takes.
    ui.Text(n == 0 ? L"Changes" : L"Changes  (" + sqc::FormatCount(n) + L")", D2D1::RectF(x0, y, x0 + w - 90, y + 28),
            Font::BodyStrong, t.text);
    if (n > 0) {
        const wchar_t* all = ticked == n ? L"Untick all" : L"Tick all";
        const float aw = ui.ButtonWidth(all, 0);
        if (ui.Button(MakeId("git.all"), MakeRect(x0 + w - aw, y, aw, 28), all, 0, ButtonStyle::Subtle, idle)) {
            g.excluded.clear();
            if (ticked == n)
                for (const auto& ch : g.changes) g.excluded.push_back(ch.path);
        }
    }
    y += 32;
    if (n == 0) {
        const std::wstring none = L"Nothing to commit: the folder matches the last commit on " + g.BranchLabel() + L".";
        const float h = ui.MeasureHeight(none, Font::CaptionWrap, w);
        ui.Text(none, D2D1::RectF(x0, y, x0 + w, y + h + 2), Font::CaptionWrap, t.textSecondary, DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        y += h + 10;
    }
    const float rowH = 28;
    for (size_t i = 0; i < n; ++i, y += rowH) {
        const sqc::git::Change& ch = g.changes[i];
        const Rect row = D2D1::RectF(x0 - 6, y, x0 + w + 6, y + rowH);
        const Rect box = MakeRect(row.left + 8, y + 6, 16, 16);
        const Rect hit = MakeRect(row.left, y, 32, rowH);
        // The tick is its own control; the rest of the row is hover-only, so the two never
        // compete for the press (the Behavior/active rule that bit the message rows).
        const bool overRow = ui.layer == ui.inputLayer && Contains(row, ui.in.mouseX, ui.in.mouseY) && Contains(body, ui.in.mouseX, ui.in.mouseY) &&
                             ui.active == 0;
        if (overRow) ui.FillRound(row, 4, t.subtleHover);
        const bool on = !Excluded(g, ch.path);
        if (ui.Behavior(MakeId("git.tick", i), hit) && idle) {
            if (on)
                g.excluded.push_back(ch.path);
            else
                std::erase(g.excluded, ch.path);
        }
        ui.FillRound(box, 3, on ? t.accent : t.control);
        ui.StrokeRound(Inflate(box, -0.5f, -0.5f), 3, on ? t.accent : t.controlStroke);
        if (on) ui.Glyph(L'\uE73E', box, Rgb(0xFFFFFF), Font::IconSmall);

        const std::wstring what = ch.Describe();
        const Color tone = what == L"Deleted" ? t.danger : what == L"New" || what == L"Added" ? t.success : t.warning;
        const std::wstring shown = Shown(g, ch.path);
        std::wstring name, folder;
        SplitPath(shown, name, folder);
        const float textL = row.left + 34, textR = row.right - 26;
        const float nameW = std::min(std::ceil(ui.Measure(name, Font::Body)), textR - textL);
        ui.Text(name, D2D1::RectF(textL, y, textL + nameW + 2, y + rowH), Font::Body, what == L"Deleted" ? t.textSecondary : t.text);
        if (!folder.empty() && textL + nameW + 8 < textR - 20)
            ui.Text(folder, D2D1::RectF(textL + nameW + 8, y, textR, y + rowH), Font::Caption, t.textTertiary);
        ui.Text(std::wstring(1, what.empty() ? L'?' : what[0]), D2D1::RectF(row.right - 24, y, row.right - 6, y + rowH),
                Font::CaptionStrong, tone, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (overRow && !Contains(hit, ui.in.mouseX, ui.in.mouseY)) {
            ui.Tooltip(shown + L"\n" + what + (what == L"Deleted" ? L"" : L"  \u00B7  double-click to open it"));
            if (ui.in.doubleClick && what != L"Deleted") {
                const std::wstring path = ch.path;
                app.Defer([&app, path] { app.OpenRepoFile(path); });
            }
        }
    }
    y += 12;

    // Export from the database has its own page since issue #28 (export to a temporary folder,
    // compare with the branch, copy what is wanted); the panel keeps a way there.
    if (ui.Button(MakeId("git.export.page"), MakeRect(x0 - 6, y, w + 12, 32), L"Compare with the database\u2026", L'\uEDE1',
                  ButtonStyle::Subtle))
        app.Navigate(Page::Export);
    if (ui.Hovered(MakeId("git.export.page"), MakeRect(x0 - 6, y, w + 12, 32)))
        ui.Tooltip(L"Database export: export the code to a temporary folder, see how it differs from this branch, and copy what you want here");
    y += 40;
    // New branch was a section here until issue #29: the branch dropdown creates one from what
    // is typed in its box, so the name is typed where branches are already being looked at.

    const float contentH = y + g.scroll - body.top + 8;
    g.contentH = contentH;
    g.scroll = std::clamp(g.scroll, 0.0f, std::max(0.0f, contentH - RectHeight(body)));
    ui.PopClip();
}

// -------------------------------------------------------------------------------------------
// The branch dropdown (issue #29)
//
// It was a native menu (TrackPopupMenu) opened at the mouse. Two things were wrong with that:
// a menu at the cursor is what a right-click gives, so from a button it looked detached from
// it; and a menu can only list, so creating a branch needed a section of its own lower down.
// Drawn by the app it drops from the button at the button's width, looks like the panel, and
// its box both filters the branches and names a new one, as GitHub's branch picker does.
// What a native menu gave for free is done here: Up/Down/Enter/Escape (BranchFlyoutKey), and
// closing on a click elsewhere or when the window loses the focus.
//
// It is modal for the mouse: while it is open the page and title bar don't see the mouse
// (PaintFrame), so a click outside only closes it, as a click outside a menu does.

void App::ToggleBranchFlyout(const Rect& anchor) {
    BranchFlyout& f = branchFlyout_;
    if (f.open) {
        CloseBranchFlyout();
        return;
    }
    f = {};
    f.open = true;
    f.anchor = anchor;
    f.anchorSeen = true;
    f.lastMouseX = ui.in.mouseX;
    f.lastMouseY = ui.in.mouseY;
    // Start on the current branch, so Enter straight away changes nothing.
    const std::vector<BranchRow> rows = BranchRows(git, {});
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].kind == BranchRow::Kind::Local && rows[i].name == git.info.branch) f.hot = static_cast<int>(i);
    f.scrollToHot = true;
    ui.ClaimFocus(kBranchFilterId);
    Invalidate();
    UpdateTimers();  // the caret blinks
}

void App::CloseBranchFlyout() {
    if (!branchFlyout_.open) return;
    branchFlyout_.open = false;
    branchFlyout_.filter.clear();
    if (ui.IsFocused(kBranchFilterId)) ui.focus = 0;
    Invalidate();
}

bool App::BranchFlyoutKey(UINT key) {
    BranchFlyout& f = branchFlyout_;
    const std::vector<BranchRow> rows = BranchRows(git, f.filter);
    const int n = static_cast<int>(rows.size());
    switch (key) {
        case VK_ESCAPE:
            CloseBranchFlyout();
            return true;
        case VK_UP:
        case VK_DOWN:
            if (n > 0) f.hot = (std::clamp(f.hot, 0, n - 1) + (key == VK_DOWN ? 1 : n - 1)) % n;
            f.scrollToHot = true;
            Invalidate();
            return true;
        case VK_RETURN:
            if (n > 0) PickBranch(*this, rows[static_cast<size_t>(std::clamp(f.hot, 0, n - 1))]);
            return true;
        case VK_TAB:
        case VK_CANCEL:
            return true;
    }
    if (key >= VK_F1 && key <= VK_F24) return true;  // no running SQL from under the dropdown
    // Editing keys go on to the box; other Ctrl shortcuts (new tab, close tab) wait until it's closed.
    if (ui.in.ctrl && key != 'A' && key != 'C' && key != 'V' && key != 'X' && key != VK_LEFT && key != VK_RIGHT &&
        key != VK_BACK && key != VK_DELETE && key != VK_HOME && key != VK_END && key != VK_CONTROL && key != VK_SHIFT)
        return true;
    return false;
}

void App::PaintBranchFlyout(float w, float h) {
    BranchFlyout& f = branchFlyout_;
    const Theme& t = theme;
    if (!f.anchorSeen || !git.Ready() || !git.busy.empty()) {
        CloseBranchFlyout();
        return;
    }
    const std::vector<BranchRow> rows = BranchRows(git, f.filter);
    const int n = static_cast<int>(rows.size());
    f.hot = n == 0 ? 0 : std::clamp(f.hot, 0, n - 1);

    // The list: a heading before the first local and the first remote row; Create its own block.
    constexpr float kHead = 28, kRow = 32, kCreate = 48, kPad = 6, kBox = 32;
    struct Placed {
        float y;  // within the list
        float h;
    };
    std::vector<Placed> placed;
    std::vector<std::pair<float, const wchar_t*>> heads;
    float listH = 0;
    BranchRow::Kind last = BranchRow::Kind::Create;
    for (int i = 0; i < n; ++i) {
        const BranchRow::Kind k = rows[static_cast<size_t>(i)].kind;
        if (k != last && k != BranchRow::Kind::Create) {
            heads.push_back({listH, k == BranchRow::Kind::Local ? L"Local" : L"Remote"});
            listH += kHead;
        }
        if (k == BranchRow::Kind::Create && i > 0) listH += 9;  // a divider above it
        last = k;
        const float rh = k == BranchRow::Kind::Create ? kCreate : kRow;
        placed.push_back({listH, rh});
        listH += rh;
    }
    if (n == 0) listH = kRow;  // "No branch matches"

    // Under the button at least as wide as it; above it when there isn't room below.
    const float fw = std::min(std::max(RectWidth(f.anchor), 280.0f), w - 16);
    const float fx = std::clamp(f.anchor.left, 8.0f, w - 8 - fw);
    const float chrome = kPad + kBox + kPad + kPad;  // box above the list, padding below it
    const float below = h - 8 - (f.anchor.bottom + 4) - chrome, above = f.anchor.top - 4 - 48 - chrome;
    const bool up = below < std::min(listH, 160.0f) && above > below;
    const float viewH = std::max(kRow, std::min({listH, 360.0f, up ? above : below}));
    const float fh = chrome + viewH;
    const float fy = up ? f.anchor.top - 4 - fh : f.anchor.bottom + 4;
    f.rect = MakeRect(fx, fy, fw, fh);

    // A click anywhere else closes it, and does nothing else (the page can't see the mouse).
    if (ui.in.leftPressed && !Contains(f.rect, ui.in.mouseX, ui.in.mouseY)) {
        CloseBranchFlyout();
        return;
    }

    for (int i = 1; i <= 4; ++i) ui.FillRound(Inflate(f.rect, i * 2.0f, i * 2.0f), 8 + i * 2.0f, Rgb(0x000000, 0.03f));
    ui.FillRound(f.rect, 8, t.flyout);
    ui.StrokeRound(Inflate(f.rect, -0.5f, -0.5f), 8, t.cardStroke);

    const Rect box = MakeRect(fx + kPad, fy + kPad, fw - 2 * kPad, kBox);
    if (!ui.IsFocused(kBranchFilterId)) ui.ClaimFocus(kBranchFilterId);  // typing always filters
    if (ui.TextBox(kBranchFilterId, box, f.filter, f.filterState, L"Find or create a branch", L'\uE721')) {
        f.hot = 0;
        f.scroll = 0;
    }

    const Rect view = D2D1::RectF(fx + 1, box.bottom + kPad, fx + fw - 1, box.bottom + kPad + viewH);
    if (Contains(view, ui.in.mouseX, ui.in.mouseY)) f.scroll -= ui.in.wheel * 64;
    if (f.scrollToHot && n > 0) {
        const Placed& p = placed[static_cast<size_t>(f.hot)];
        if (p.y < f.scroll) f.scroll = p.y - (f.hot == 0 ? kHead : 0);
        if (p.y + p.h > f.scroll + viewH) f.scroll = p.y + p.h - viewH;
        f.scrollToHot = false;
    }
    f.scroll = std::clamp(f.scroll, 0.0f, std::max(0.0f, listH - viewH));
    const bool mouseMoved = ui.in.mouseX != f.lastMouseX || ui.in.mouseY != f.lastMouseY;
    f.lastMouseX = ui.in.mouseX;
    f.lastMouseY = ui.in.mouseY;

    ui.PushClip(view);
    const float top = view.top - f.scroll;
    const float ix = fx + kPad, iw = fw - 2 * kPad;
    for (const auto& [y, label] : heads)
        ui.Text(label, D2D1::RectF(ix + 10, top + y + 4, ix + iw, top + y + kHead), Font::CaptionStrong, t.textSecondary);
    if (n == 0)
        ui.Text(L"No branch matches.", D2D1::RectF(ix + 10, top, ix + iw, top + kRow), Font::Body, t.textSecondary);
    for (int i = 0; i < n; ++i) {
        const BranchRow& row = rows[static_cast<size_t>(i)];
        const Placed& p = placed[static_cast<size_t>(i)];
        const Rect r = MakeRect(ix, top + p.y, iw, p.h);
        if (row.kind == BranchRow::Kind::Create && i > 0) ui.Line(ix + 4, r.top - 5, ix + iw - 4, r.top - 5, t.divider);
        bool hov = false;
        const bool clicked = Contains(view, ui.in.mouseX, ui.in.mouseY) && ui.Behavior(MakeId("git.branch.row", static_cast<uint64_t>(i)), r, &hov);
        if (hov && mouseMoved) f.hot = i;
        if (i == f.hot) {
            ui.FillRound(r, 4, t.subtleHover);
            ui.FillRound(D2D1::RectF(r.left, r.top + 9, r.left + 3, r.bottom - 9), 1.5f, t.accent);
        }
        const bool onIt = row.kind == BranchRow::Kind::Local && row.name == git.info.branch;
        if (row.kind == BranchRow::Kind::Create) {
            ui.Glyph(L'\uE710', MakeRect(r.left + 10, r.top + 8, 16, 16), t.accent);
            ui.Text(L"Create branch " + row.name, D2D1::RectF(r.left + 36, r.top + 4, r.right - 8, r.top + 26), Font::Body, t.text);
            ui.Text(L"From " + git.BranchLabel() + L"  \u00B7  uncommitted changes come along",
                    D2D1::RectF(r.left + 36, r.top + 24, r.right - 8, r.bottom - 4), Font::Caption, t.textSecondary);
        } else {
            if (onIt)
                ui.Glyph(L'\uE73E', MakeRect(r.left + 10, r.top + 8, 16, 16), t.accent, Font::IconSmall);
            else if (row.kind == BranchRow::Kind::Remote)
                ui.Glyph(L'\uE753', MakeRect(r.left + 10, r.top + 8, 16, 16), t.textSecondary, Font::IconSmall);
            // The current branch says where it stands with the remote; the others aren't read.
            std::wstring right;
            if (onIt && !git.info.upstream.empty() && (git.info.ahead || git.info.behind))
                right = L"\u2191" + std::to_wstring(git.info.ahead) + L"  \u2193" + std::to_wstring(git.info.behind);
            else if (onIt && git.info.upstream.empty())
                right = L"not published";
            const float rw = right.empty() ? 0 : std::ceil(ui.Measure(right, Font::Caption)) + 4;
            if (!right.empty())
                ui.Text(right, D2D1::RectF(r.right - 10 - rw, r.top, r.right - 10, r.bottom), Font::Caption, t.textSecondary);
            ui.PushClip(D2D1::RectF(r.left + 36, r.top, r.right - 16 - rw, r.bottom));
            ui.Text(row.name, D2D1::RectF(r.left + 36, r.top, r.right - 16 - rw, r.bottom - 1), onIt ? Font::BodyStrong : Font::Body,
                    t.text);
            ui.PopClip();
        }
        if (clicked) {
            ui.PopClip();
            PickBranch(*this, row);
            return;
        }
    }
    ui.PopClip();
    if (listH > viewH) {
        float scroll = f.scroll;
        ui.ScrollBar(MakeId("git.branch.scroll"), D2D1::RectF(view.right - 8, view.top + 2, view.right - 2, view.bottom - 2), scroll, listH, viewH);
        f.scroll = scroll;
    }
}