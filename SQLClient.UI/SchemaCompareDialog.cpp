// Schema compare (issue #95): a schema's tables against another schema's - on another open
// connection, or another schema of the same one - and the script that would make the target
// match. The comparing is sqc::compare's (Core, tested against SQLite and Oracle); this is
// the dialog.
//
// Unlike the other dialogs it belongs to no one workspace: its two sides may be two. Each side
// is read on its own connection's metadata session (Session::LoadDesigns), and the answer is
// taken by its request number whichever workspace it arrives on.
//
// Nothing runs from here. "Open script in editor" puts the script in a new tab on the target's
// connection, where it is read, changed and run the usual way - with the Production prompt and
// the change-request steps there if the user wants them. A compare that ran its own DDL would
// be a second, quieter way to change a live schema; the editor is the one way.
//
// The target can also be the git folder (issue #111): the table files the Database export page
// writes, <SCHEMA>\table\<NAME>.sql. Those are compared as text with what the designer would write
// for each table now (compare::CompareWithFiles), and give no script: making a table match a
// file would mean parsing the file, and a file is never deployed (Code.h). What it answers is
// "has this schema drifted from what is committed", and the diff shows where. The files are
// read from the working copy, as they are on disk, so an export copied in but not committed
// yet already counts.

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "App.h"
#include "FileLog.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace compare = sqc::compare;

namespace {

uint64_t g_compareRequest = 970000;  // above the table designer's
constexpr float kRowH = 30;
constexpr float kLineH = 19;

std::vector<std::string> Lines(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find('\n', start);
        if (end == std::string::npos) end = s.size();
        out.push_back(s.substr(start, end - start));
        start = end + 1;
    }
    return out;
}

}  // namespace

namespace {

// The schema folders under the instance root that hold table files (issue #111), decoded.
std::vector<std::string> GitTableSchemas(const std::wstring& root) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_directory(e2) || !std::filesystem::is_directory(it->path() / sqc::code::kTableFolder, e2)) continue;
        out.push_back(Narrow(sqc::code::DecodeFileName(it->path().filename().wstring())));
    }
    return out;
}

}  // namespace

std::wstring App::CompareSideLabel(uint64_t workspace, const std::string& schema) {
    Workspace* w = FindWorkspaceById(workspace);
    return (w ? w->current.name : std::wstring(L"(closed)")) + L"  \u00B7  " + Widen(schema);
}

void App::OpenCompare(const std::string& schema) {
    if (!Connected()) return;  // SQL Server too since issue #120
    CompareDialog& g = comparer_;
    g = CompareDialog{};
    g.open = true;
    g.openedAt = ui.now;
    g.sourceWs = ws_->id;
    g.sourceSchema = schema;
    if (git.Ready()) g.gitFolder = git.folder;
    // A first guess at the target: another connection of the same engine, at the schema of the
    // same name if it has one, else its own schema. Failing that, nothing: the user picks.
    const sqc::Dialect d = CurrentDialect();
    for (const auto& w : workspaces) {
        if (w->id == ws_->id || !w->connected || !w->session_ || w->session_->SqlDialect() != d) continue;
        g.targetWs = w->id;
        g.targetSchema = Narrow(w->schemaName);
        for (const auto& s : w->schemas)
            if (_stricmp(s.name.c_str(), schema.c_str()) == 0) g.targetSchema = s.name;
        break;
    }
    // No other connection, but a git folder: the schema's own table files (issue #111).
    if (g.targetWs == 0 && !g.gitFolder.empty()) {
        g.targetWs = g.sourceWs;
        g.targetGit = true;
        g.targetSchema = schema;
    }
    Invalidate();
}

void App::StartCompare() {
    CompareDialog& g = comparer_;
    Workspace* s = FindWorkspaceById(g.sourceWs);
    Workspace* t = FindWorkspaceById(g.targetWs);
    g.error.clear();
    g.entries.clear();
    g.diffFor = -1;
    if (g.targetGit) {  // issue #111
        if (!s || !s->connected || !s->session_) {
            g.error = L"The connection needs to be open.";
            return;
        }
        namespace fs = std::filesystem;
        g.files.clear();
        const fs::path dir = fs::path(g.gitFolder) / sqc::code::EncodeFileName(Widen(g.targetSchema)) / sqc::code::kTableFolder;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const auto p = sqc::code::ParseTablePath(sqc::code::EncodeFileName(Widen(g.targetSchema)) + L"\\" + sqc::code::kTableFolder +
                                                     L"\\" + it->path().filename().wstring());
            std::error_code e2;
            if (!p || !it->is_regular_file(e2)) continue;
            std::ifstream in(it->path(), std::ios::binary);
            g.files[Narrow(p->name)] = std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        g.source.clear();
        g.sourceRequest = g_compareRequest++;
        g.targetRequest = 0;
        g.loading = 1;
        s->session_->LoadDesigns(g.sourceRequest, g.sourceSchema);
        FileLog::Write(L"Schema compare: %s against the git folder (%zu table file(s) for %S)", CompareSideLabel(g.sourceWs, g.sourceSchema).c_str(),
                       g.files.size(), g.targetSchema.c_str());
        Invalidate();
        return;
    }
    if (!s || !t || !s->connected || !t->connected || !s->session_ || !t->session_) {
        g.error = L"Both connections need to be open.";
        return;
    }
    if (s->session_->SqlDialect() != t->session_->SqlDialect()) {
        g.error = L"The two connections are different engines; a script for one would not run on the other.";
        return;
    }
    if (g.sourceWs == g.targetWs && g.sourceSchema == g.targetSchema) {
        g.error = L"Pick a different schema to compare with.";
        return;
    }
    g.source.clear();
    g.target.clear();
    g.sourceRequest = g_compareRequest++;
    g.targetRequest = g_compareRequest++;
    g.loading = 2;
    s->session_->LoadDesigns(g.sourceRequest, g.sourceSchema);
    t->session_->LoadDesigns(g.targetRequest, g.targetSchema);
    FileLog::Write(L"Schema compare: %s against %s", CompareSideLabel(g.sourceWs, g.sourceSchema).c_str(),
                   CompareSideLabel(g.targetWs, g.targetSchema).c_str());
    Invalidate();
}

bool App::OnCompareDesigns(const sqc::SessionEvent& e) {
    CompareDialog& g = comparer_;
    if (!g.open || g.loading == 0 || (e.run != g.sourceRequest && e.run != g.targetRequest)) return false;
    if (e.error) g.error = L"The tables of " + Widen(e.schema) + L" could not be read: " + Widen(e.message);
    (e.run == g.sourceRequest ? g.source : g.target) = e.designs;
    (e.run == g.sourceRequest ? g.sourceRequest : g.targetRequest) = 0;
    if (--g.loading == 0 && g.error.empty()) {
        g.dialect = CurrentDialect();  // the workspace it came on: both are the same engine
        g.entries = g.targetGit ? compare::CompareWithFiles(g.source, g.files, g.dialect)
                                : compare::Compare(g.source, g.target, g.targetSchema, g.dialect);
        g.selected = 0;
        // Start on the first table that differs: the identical ones are hidden to begin with.
        for (size_t i = 0; i < g.entries.size(); ++i)
            if (g.entries[i].status != compare::Status::Same) {
                g.selected = static_cast<int>(i);
                break;
            }
        g.listScroll = g.diffScroll = 0;
        g.diffFor = -1;
    }
    Invalidate();
    return true;
}

void App::OpenCompareScript() {
    CompareDialog& g = comparer_;
    Workspace* t = FindWorkspaceById(g.targetWs);
    if (!t) return;
    const std::string script = compare::Script(g.entries, Narrow(CompareSideLabel(g.sourceWs, g.sourceSchema)),
                                               Narrow(CompareSideLabel(g.targetWs, g.targetSchema)), g.dialect);
    // Named for what tells the two apart: the schemas on one connection, else the connections.
    Workspace* s = FindWorkspaceById(g.sourceWs);
    const std::wstring title = g.sourceWs == g.targetWs || !s ? L"Compare " + Widen(g.sourceSchema) + L" to " + Widen(g.targetSchema)
                                                              : L"Compare " + s->current.name + L" to " + t->current.name;
    g.open = false;
    ui.focus = 0;
    SwitchWorkspace(*t);  // the script belongs to the target's connection
    NewDocument(Widen(script), title);
}

bool App::CompareKey(UINT key) {
    CompareDialog& g = comparer_;
    if (key == VK_ESCAPE) {
        g.open = false;
        ui.focus = 0;
        return true;
    }
    if (key == VK_UP || key == VK_DOWN) {  // through the tables shown
        std::vector<int> shown;
        for (size_t i = 0; i < g.entries.size(); ++i)
            if (g.showSame || g.entries[i].status != compare::Status::Same) shown.push_back(static_cast<int>(i));
        auto at = std::find(shown.begin(), shown.end(), g.selected);
        if (shown.empty()) return true;
        if (at == shown.end())
            g.selected = shown.front();
        else if (key == VK_UP && at != shown.begin())
            g.selected = *(at - 1);
        else if (key == VK_DOWN && at + 1 != shown.end())
            g.selected = *(at + 1);
        g.diffScroll = 0;
        Invalidate();
        return true;
    }
    return false;
}

void App::PaintCompare(float w, float h) {
    CompareDialog& g = comparer_;
    if (!FindWorkspaceById(g.sourceWs)) {  // its connection was closed under it
        g.open = false;
        return;
    }
    const Theme& t = theme;
    const float age = static_cast<float>(ui.now - g.openedAt);
    const float a = std::clamp(age / 0.15f, 0.0f, 1.0f);
    if (a < 1) ui.RequestAnimationFrame();
    ui.Fill(D2D1::RectF(0, 0, w, h), WithAlpha(t.overlay, t.overlay.a * a));
    const float dw = std::min(1240.0f, w - 48), dh = std::min(820.0f, h - 48);
    const Rect d = MakeRect(std::round((w - dw) / 2), std::round((h - dh) / 2 + (1 - a) * 12), dw, dh);
    const float footerH = 72;
    for (int i = 1; i <= 6; ++i)
        ui.FillRound(Inflate(D2D1::RectF(d.left, d.top + 4, d.right, d.bottom + 4), i * 2.5f, i * 2.5f), 8 + i * 2.5f,
                     Rgb(0x000000, 0.035f * a));
    ui.FillRound(d, 8, WithAlpha(t.dialog, a));
    ui.PushClip(D2D1::RectF(d.left, d.bottom - footerH, d.right, d.bottom));
    ui.FillRound(d, 8, WithAlpha(t.dialogFooter, a));
    ui.PopClip();
    ui.Line(d.left, d.bottom - footerH, d.right, d.bottom - footerH, t.divider);
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);
    const float L = d.left + 24, R = d.right - 24;
    ui.Text(L"Compare schema", D2D1::RectF(L, d.top + 18, R, d.top + 46), Font::Subtitle, t.text);
    float y = d.top + 58;

    // The two sides. The source is where the menu was opened; the target is picked.
    ui.Text(L"Source", D2D1::RectF(L, y + 6, L + 60, y + 28), Font::Body, t.textSecondary);
    ui.Text(CompareSideLabel(g.sourceWs, g.sourceSchema), D2D1::RectF(L + 60, y + 6, L + 420, y + 28), Font::BodyStrong, t.text);
    const float tx = L + 440;
    ui.Text(L"Target", D2D1::RectF(tx, y + 6, tx + 56, y + 28), Font::Body, t.textSecondary);
    const Rect pick = MakeRect(tx + 56, y, 380, 32);
    const std::wstring picked = g.targetGit  ? L"Git folder  \u00B7  " + Widen(g.targetSchema)
                                : g.targetWs ? CompareSideLabel(g.targetWs, g.targetSchema)
                                             : std::wstring(L"Pick a connection and schema");
    if (ui.Button(MakeId("compare.target"), pick, picked + L"  \u25BE", 0, ButtonStyle::Standard, g.loading == 0)) {
        std::vector<MenuItem> items;
        Workspace* source = FindWorkspaceById(g.sourceWs);
        const sqc::Dialect dialect = source && source->session_ ? source->session_->SqlDialect() : sqc::Dialect::MySql;
        for (const auto& ws : workspaces) {
            if (!ws->connected || !ws->session_ || ws->session_->SqlDialect() != dialect) continue;
            std::vector<std::string> names;
            for (const auto& s : ws->schemas) names.push_back(s.name);
            if (names.empty()) names.push_back(Narrow(ws->schemaName));
            for (const auto& n : names) {
                if (ws->id == g.sourceWs && n == g.sourceSchema) continue;  // itself
                const uint64_t id = ws->id;
                items.push_back({ws->current.name + L"  \u00B7  " + Widen(n), {}, id == g.targetWs && n == g.targetSchema, true,
                                 [this, id, n] {
                                     comparer_.targetWs = id;
                                     comparer_.targetGit = false;
                                     comparer_.targetSchema = n;
                                     comparer_.entries.clear();
                                     comparer_.error.clear();
                                 }});
            }
        }
        // The git folder's table files (issue #111): this schema's first, then any other schema
        // folder that has them (a file committed from DEV compared with TEST).
        if (!g.gitFolder.empty()) {
            std::vector<std::string> names = {g.sourceSchema};
            for (const auto& n : GitTableSchemas(g.gitFolder))
                if (_stricmp(n.c_str(), g.sourceSchema.c_str()) != 0) names.push_back(n);
            for (const auto& n : names)
                items.push_back({L"Git folder  \u00B7  " + Widen(n), {}, g.targetGit && n == g.targetSchema, true, [this, n] {
                                     comparer_.targetWs = comparer_.sourceWs;
                                     comparer_.targetGit = true;
                                     comparer_.targetSchema = n;
                                     comparer_.entries.clear();
                                     comparer_.error.clear();
                                 }});
        }
        if (items.empty()) items.push_back({L"No other schema of this engine is open", {}, false, false, [] {}});
        ShowMenu(std::move(items), &pick);
    }
    if (ui.Button(MakeId("compare.go"), MakeRect(pick.right + 10, y, 120, 32), L"Compare", L'\uE8AB', ButtonStyle::Accent,
                  g.targetWs != 0 && g.loading == 0))
        Defer([this] { StartCompare(); });
    bool showSame = g.showSame;
    ui.Text(L"Show identical", D2D1::RectF(R - 170, y + 6, R - 54, y + 28), Font::Body, t.textSecondary);
    if (ui.Toggle(MakeId("compare.same"), MakeRect(R - 50, y + 1, 50, 30), showSame)) g.showSame = showSame;
    y += 48;

    // The tables, left; the selected one's difference, right.
    const Rect body = D2D1::RectF(L, y, R, d.bottom - footerH - 14);
    const float listW = 280;
    const Rect lr = D2D1::RectF(body.left, body.top, body.left + listW, body.bottom);
    const Rect dr = D2D1::RectF(lr.right + 12, body.top, body.right, body.bottom);
    for (const Rect& r : {lr, dr}) {
        ui.FillRound(r, 4, t.card);
        ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 4, t.cardStroke);
    }
    if (g.loading > 0 || g.entries.empty()) {
        std::wstring note = g.loading > 0     ? (g.targetGit ? L"Reading the schema's tables\u2026" : L"Reading the tables of both schemas\u2026")
                            : !g.error.empty() ? g.error
                            : g.targetWs == 0  ? L"Open the other connection in a workspace of its own, then pick it as the target."
                            : g.targetGit      ? L"Compare sets the schema's tables against their files in the git folder, which the "
                                                 L"Database export page writes. Nothing is changed."
                                               : L"Compare reads both schemas' tables. Nothing is changed.";
        if (g.loading == 0 && g.error.empty() && g.targetWs != 0 && g.sourceRequest == 0 && !g.source.empty() && g.entries.empty())
            note = L"Neither schema has any tables.";
        ui.Text(note, Inflate(dr, -16, -12), Font::BodyWrap, g.error.empty() ? t.textTertiary : t.danger, DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (g.loading > 0) ui.RequestAnimationFrame();
    }
    // The list.
    std::vector<int> shown;
    size_t counts[4] = {};
    for (size_t i = 0; i < g.entries.size(); ++i) {
        ++counts[static_cast<int>(g.entries[i].status)];
        if (g.showSame || g.entries[i].status != compare::Status::Same) shown.push_back(static_cast<int>(i));
    }
    const Rect li = D2D1::RectF(lr.left + 1, lr.top + 4, lr.right - 12, lr.bottom - 4);
    const float listH = shown.size() * kRowH;
    if (ui.Hovered(MakeId("compare.list"), li)) g.listScroll -= ui.in.wheel * kRowH * 2;
    g.listScroll = std::clamp(g.listScroll, 0.0f, std::max(0.0f, listH - RectHeight(li)));
    ui.PushClip(li);
    for (size_t k = 0; k < shown.size(); ++k) {
        const int i = shown[k];
        const compare::Entry& e = g.entries[static_cast<size_t>(i)];
        const Rect row = D2D1::RectF(li.left + 4, li.top + k * kRowH - g.listScroll, li.right - 2, li.top + (k + 1) * kRowH - g.listScroll);
        if (row.bottom < li.top || row.top > li.bottom) continue;
        bool hovered = false;
        if (ui.Behavior(MakeId("compare.row", static_cast<uint64_t>(i)), row, &hovered)) {
            g.selected = i;
            g.diffScroll = 0;
        }
        if (i == g.selected)
            ui.FillRound(row, 4, t.navSelected);
        else if (hovered)
            ui.FillRound(row, 4, t.subtleHover);
        const wchar_t glyph = e.status == compare::Status::OnlySource   ? L'\uE710'   // add
                              : e.status == compare::Status::OnlyTarget ? L'\uE738'   // remove
                              : e.status == compare::Status::Differs    ? L'\uE70F'   // edit
                                                                        : L'\uE73E';  // check
        const Color c = e.status == compare::Status::Same       ? t.textTertiary
                        : e.status == compare::Status::OnlyTarget ? t.textSecondary
                        : !e.error.empty()                        ? t.danger
                        : e.status == compare::Status::OnlySource ? t.success
                                                                  : t.warning;
        ui.Glyph(glyph, D2D1::RectF(row.left + 8, row.top, row.left + 28, row.bottom), c, Font::IconSmall);
        ui.Text(Widen(e.name), D2D1::RectF(row.left + 34, row.top, row.right - 6, row.bottom), Font::Body,
                e.status == compare::Status::Same ? t.textSecondary : t.text);
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("compare.lscroll"), D2D1::RectF(lr.right - 12, li.top, lr.right, li.bottom), g.listScroll, listH, RectHeight(li));

    // The selected table: what differs, in words, then both definitions side by side.
    if (g.loading == 0 && g.selected >= 0 && static_cast<size_t>(g.selected) < g.entries.size()) {
        const compare::Entry& e = g.entries[static_cast<size_t>(g.selected)];
        if (g.diffFor != g.selected) {
            g.diffFor = g.selected;
            g.left = Lines(e.sourceDdl);
            g.right = Lines(e.targetDdl);
            g.diff = compare::DiffLines(g.left, g.right);
        }
        float dy = dr.top + 12;
        const float DL = dr.left + 16, DR = dr.right - 16;
        std::wstring words;
        for (const auto& s : e.differences) words += (words.empty() ? L"" : L"\n") + Widen(s);
        if (!e.error.empty()) words += L"\nNot scripted: " + Widen(e.error);
        if (e.rebuild) words += L"\nSQLite rebuilds the table for this.";
        if (words.empty()) words = L"The same in both.";
        const float wh = std::min(ui.MeasureHeight(words, Font::BodyWrap, DR - DL), 5 * 20.0f);
        ui.PushClip(D2D1::RectF(DL, dy, DR, dy + wh));
        ui.Text(words, D2D1::RectF(DL, dy, DR, dy + wh + 40), Font::BodyWrap, e.error.empty() ? t.text : t.danger, DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        ui.PopClip();
        dy += wh + 12;
        const float half = (DR - DL - 12) / 2;
        ui.Text(g.targetGit ? L"Database" : L"Source", D2D1::RectF(DL, dy, DL + half, dy + 18), Font::CaptionStrong, t.textSecondary);
        ui.Text(g.targetGit ? L"Git folder" : L"Target", D2D1::RectF(DL + half + 12, dy, DR, dy + 18), Font::CaptionStrong, t.textSecondary);
        dy += 22;
        ui.Line(dr.left, dy, dr.right, dy, t.divider);
        const Rect view = D2D1::RectF(dr.left + 1, dy + 1, dr.right - 12, dr.bottom - 2);
        const float contentH = g.diff.size() * kLineH + 12;
        if (ui.Hovered(MakeId("compare.diff"), view)) g.diffScroll -= ui.in.wheel * kLineH * 3;
        g.diffScroll = std::clamp(g.diffScroll, 0.0f, std::max(0.0f, contentH - RectHeight(view)));
        ui.PushClip(view);
        const Color added = WithAlpha(t.success, 0.14f), removed = WithAlpha(t.danger, 0.12f);
        for (size_t k = 0; k < g.diff.size(); ++k) {
            const float ly = view.top + 6 + k * kLineH - g.diffScroll;
            if (ly + kLineH < view.top || ly > view.bottom) continue;
            const auto [si, ti] = g.diff[k];
            const Rect ls = D2D1::RectF(DL - 6, ly, DL + half, ly + kLineH), rs = D2D1::RectF(DL + half + 6, ly, DR, ly + kLineH);
            if (si >= 0 && ti < 0) ui.Fill(ls, added);    // the script brings it
            if (ti >= 0 && si < 0) ui.Fill(rs, removed);  // the script takes it away (or leaves the table be)
            ui.PushClip(ls);
            if (si >= 0) ui.Text(Widen(g.left[static_cast<size_t>(si)]), D2D1::RectF(DL, ly, DL + 4000, ly + kLineH), Font::Mono, t.text);
            ui.PopClip();
            ui.PushClip(rs);
            if (ti >= 0)
                ui.Text(Widen(g.right[static_cast<size_t>(ti)]), D2D1::RectF(DL + half + 12, ly, DL + half + 4000, ly + kLineH), Font::Mono, t.text);
            ui.PopClip();
        }
        ui.PopClip();
        ui.Line(DL + half + 6, view.top, DL + half + 6, view.bottom, t.divider);
        ui.ScrollBar(MakeId("compare.dscroll"), D2D1::RectF(dr.right - 12, view.top, dr.right, view.bottom), g.diffScroll, contentH,
                     RectHeight(view));
    }

    // Footer.
    const float by = d.bottom - footerH + 20;
    std::wstring status;
    if (!g.entries.empty() && g.targetGit)
        status = std::to_wstring(counts[static_cast<int>(compare::Status::Differs)]) + L" differ  \u00B7  " +
                 std::to_wstring(counts[static_cast<int>(compare::Status::OnlySource)]) + L" not in git  \u00B7  " +
                 std::to_wstring(counts[static_cast<int>(compare::Status::OnlyTarget)]) + L" only in git  \u00B7  " +
                 std::to_wstring(counts[static_cast<int>(compare::Status::Same)]) + L" the same";
    else if (!g.entries.empty())
        status = std::to_wstring(counts[static_cast<int>(compare::Status::OnlySource)]) + L" to create  \u00B7  " +
                 std::to_wstring(counts[static_cast<int>(compare::Status::Differs)]) + L" to change  \u00B7  " +
                 std::to_wstring(counts[static_cast<int>(compare::Status::OnlyTarget)]) + L" only in the target  \u00B7  " +
                 std::to_wstring(counts[static_cast<int>(compare::Status::Same)]) + L" the same";
    if (ui.Button(MakeId("compare.close"), MakeRect(R - 110, by, 110, 32), L"Close")) {
        g.open = false;
        ui.focus = 0;
    }
    const bool anything = counts[static_cast<int>(compare::Status::OnlySource)] + counts[static_cast<int>(compare::Status::Differs)] +
                              counts[static_cast<int>(compare::Status::OnlyTarget)] > 0;
    const Id openId = MakeId("compare.open");
    const Rect openR = MakeRect(R - 110 - 8 - 220, by, 220, 32);
    if (g.targetGit) {  // no script from a file (issue #111): the way to update the files is the export
        if (ui.Button(openId, openR, L"Database export\u2026", L'\uEDE1', ButtonStyle::Standard, g.loading == 0)) {
            g.open = false;
            ui.focus = 0;
            // The Database export page (issue #28), with only this schema ticked, as the schema
            // menu's Export code to git opens it.
            Defer([this, schema = g.sourceSchema] {
                dbExport.schemas = {schema};
                dbExport.schemasChosen = true;
                Navigate(Page::Export);
            });
        }
        if (ui.Hovered(openId, openR)) ui.Tooltip(L"Export the schema and copy the table files you choose into the git folder.");
    } else {
        if (ui.Button(openId, openR, L"Open script in editor", L'\uE8A7', ButtonStyle::Accent, anything && g.loading == 0))
            Defer([this] { OpenCompareScript(); });
        if (ui.Hovered(openId, openR)) ui.Tooltip(L"A new tab on the target's connection. Nothing is run.");
    }
    ui.Text(status, D2D1::RectF(L, by + 4, openR.left - 12, by + 28), Font::Body, t.textSecondary);
}
