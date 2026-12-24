// Database export (issue #28): export the connected database's code to a temporary folder,
// compare it with the files committed on the git folder's current branch, and copy the
// differences the user ticks into the git folder.
//
// This used to be a section of the Source control panel that exported straight into the git
// folder. That had two problems. The export overwrote files before anyone saw what had
// changed, and its changes landed among whatever was being edited in the folder, so "what
// has drifted in the database" and "what I changed" came out as one list. Exporting
// elsewhere first separates them. The page shows only the drift, and copying is a choice made
// per file.
//
// The comparison is with the branch's commit (HEAD), not the working copy's files: "the git
// version in the current branch" is what was asked for, and what has been committed is what
// other people have. A file with uncommitted edits is flagged instead, because copying over
// it throws those edits away, and the confirmation says so.
//
// Copied files are ordinary changes in the folder: the Source control panel lists them, and
// committing them is done there as for any other change.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

#include "App.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "Text.h"

namespace fs = std::filesystem;
namespace code = sqc::code;
namespace git = sqc::git;
using sqc::Narrow;
using sqc::Widen;
using DiffState = code::ExportDifference::State;

namespace {

// %TEMP%\HarborfellSQL\Export: holds one folder per running copy of the app.
std::wstring ExportParent() {
    wchar_t buf[MAX_PATH + 1];
    const DWORD n = GetTempPathW(MAX_PATH + 1, buf);
    std::wstring root = n > 0 && n <= MAX_PATH ? std::wstring(buf, n) : std::wstring(L".\\");
    if (root.back() != L'\\') root += L'\\';
    return root + L"HarborfellSQL\\Export";
}

// ExportParent()\<process id>: per process, so two copies never clear each other's export.
std::wstring ExportRoot() { return ExportParent() + L"\\" + std::to_wstring(GetCurrentProcessId()); }

// True while the process with this id is still running.
bool ProcessRunning(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;  // running, but not ours to open
    const bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return running;
}

// Every file under root, by its path relative to root, with its bytes.
code::FileTexts ReadFolder(const std::wstring& root) {
    code::FileTexts out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::ifstream in(it->path(), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        out[fs::relative(it->path(), root, ec).wstring()] = std::move(bytes);
    }
    return out;
}

std::string WithoutCarriageReturns(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s)
        if (c != '\r') out += c;
    return out;
}

// The export writes CRLF. A file the git folder has with LF only gets LF, or every line of it
// would show as changed (the same reason the editor's Save keeps a file's line ends, issue
// #17). Decided by the file on disk, not the committed copy: with core.autocrlf, which Git for
// Windows sets by default, every committed copy is LF while the files on disk are CRLF.
std::string InTheFilesLineEnds(const std::string& exported, const std::wstring& target) {
    std::ifstream in(fs::path(target), std::ios::binary);
    if (!in) return exported;  // a new file: CRLF, as the editor writes
    const std::string existing((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const bool lfOnly = existing.find("\r\n") == std::string::npos && existing.find('\n') != std::string::npos;
    return lfOnly ? WithoutCarriageReturns(exported) : exported;
}

std::wstring Slashes(std::wstring s) {
    for (auto& c : s)
        if (c == L'/') c = L'\\';
    return s;
}

const wchar_t* StateLabel(DiffState s) {
    switch (s) {
        case DiffState::New: return L"Only in the database";
        case DiffState::Changed: return L"Changed";
        case DiffState::NotInDatabase: return L"Only in git";
    }
    return L"";
}

std::wstring Note(const ExportEntry& e) {
    if (e.copied)
        return e.diff.state == DiffState::NotInDatabase ? L"Deleted from the git folder: commit it in Source control"
                                                        : L"Copied: commit it in Source control";
    if (e.localEdits) return L"The git folder's file has uncommitted edits";
    if (e.diff.state == DiffState::NotInDatabase) return L"Dropped from the database, or never created there";
    return {};
}

void Sort(ExportState& x) {
    const int col = x.table.sortColumn;
    const bool desc = x.table.sortDescending;
    auto key = [&](const ExportEntry& a, const ExportEntry& b) {
        switch (col) {
            case 1: return a.diff.state < b.diff.state;
            case 2: return _wcsicmp(a.schema.c_str(), b.schema.c_str()) < 0;
            case 3: return a.type < b.type;
            case 4: return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
            case 5: return Note(a) < Note(b);
            default: return _wcsicmp(a.diff.path.c_str(), b.diff.path.c_str()) < 0;
        }
    };
    std::stable_sort(x.entries.begin(), x.entries.end(), [&](const auto& a, const auto& b) { return desc ? key(b, a) : key(a, b); });
    x.sortedBy = col;
    x.sortedDesc = desc;
}

}  // namespace

// Removes this process's folder, and any left by a copy that ended without getting here (killed
// or crashed): otherwise every crash would leave a full export in %TEMP%. A folder whose id now
// belongs to an unrelated process is kept until that process ends; it costs only disk.
void RemoveExportFolders() {
    std::error_code ec;
    fs::remove_all(ExportRoot(), ec);
    const DWORD self = GetCurrentProcessId();
    for (fs::directory_iterator it(ExportParent(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().wstring();
        if (name.empty() || name.size() > 10 || name.find_first_not_of(L"0123456789") != std::wstring::npos)
            continue;  // not one of ours
        const DWORD pid = static_cast<DWORD>(std::wcstoul(name.c_str(), nullptr, 10));
        std::error_code rec;
        if (pid != self && !ProcessRunning(pid)) fs::remove_all(it->path(), rec);
    }
}

// -------------------------------------------------------------------------------------------
// Export, compare, copy

std::wstring NewExportFolder(std::wstring& error) {
    static uint64_t nextFolder = 1;
    const std::wstring folder = ExportRoot() + L"\\" + std::to_wstring(nextFolder++);
    std::error_code ec;
    fs::remove_all(folder, ec);
    ec.clear();
    fs::create_directories(folder, ec);
    if (!ec) return folder;
    error = L"Couldn't create the temporary folder " + folder + L": " + Widen(ec.message());
    return {};
}

void App::StartDatabaseExport() {
    ExportState& x = dbExport;
    if (!Connected() || !git.Ready() || x.exporting || x.comparing || x.schemas.empty()) return;
    std::error_code ec;
    if (!x.tempFolder.empty()) fs::remove_all(x.tempFolder, ec);
    std::wstring folderError;
    x.tempFolder = NewExportFolder(folderError);
    if (x.tempFolder.empty()) {
        x.resultOk = false;
        x.result = folderError;
        return;
    }
    x.exporting = true;
    x.done = x.total = 0;
    x.current.clear();
    x.request = nextSourceRequest_++;
    x.cancel = std::make_shared<std::atomic<bool>>(false);
    x.result.clear();
    x.resultOk = true;
    x.compared = false;
    x.entries.clear();
    x.same = 0;
    FileLog::Write(L"Database export from %s into %s: %zu schema(s)", current.name.c_str(), x.tempFolder.c_str(), x.schemas.size());
    // The git folder is where each object's existing file is looked for, so the temporary copy
    // has the same name and extension and the two line up.
    // Tables too (issue #111): their files are what schema compare sets a schema against.
    session_->ExportCode(x.request, x.schemas, x.tempFolder, CodeExtensions(), x.cancel, git.folder, true);
    Invalidate();
}

void App::CancelDatabaseExport() {
    if (dbExport.exporting && dbExport.cancel) dbExport.cancel->store(true);
}

void App::OnExportEvent(const sqc::SessionEvent& e) {
    ExportState& x = dbExport;
    if (!x.exporting || e.run != x.request) return;
    if (e.type == sqc::SessionEvent::Type::ExportProgress) {
        x.done = e.count;
        x.total = static_cast<size_t>(std::max<int64_t>(0, e.affected));
        x.current = Widen(e.message);
        return;
    }
    x.exporting = false;
    x.cancel.reset();
    FileLog::Write(L"Database export finished: %zu file(s)%s%s", static_cast<size_t>(e.count), e.cancelled ? L", cancelled" : L"",
                   e.error ? L", failed" : L"");
    for (const auto& n : e.names) FileLog::Write(L"Database export: %S", n.c_str());
    if (e.error) {
        x.resultOk = false;
        x.result = L"The export failed: " + Widen(e.message);
        return;
    }
    if (e.cancelled) {
        // Half an export would make everything not yet reached look dropped from the database.
        x.resultOk = false;
        x.result = L"Export cancelled. Nothing was compared or copied.";
        return;
    }
    CompareDatabaseExport(e.count, e.names);
}

void App::CompareDatabaseExport(size_t written, std::vector<std::string> failed) {
    ExportState& x = dbExport;
    if (!git.Ready()) {
        x.resultOk = false;
        x.result = L"The git folder isn't usable any more, so the export couldn't be compared.";
        return;
    }
    x.comparing = true;
    x.branch = git.BranchLabel();
    const std::wstring folder = git.folder, temp = x.tempFolder, prefix = git.info.prefix, branch = x.branch;
    const uint64_t workspaceId = ws_->id;
    const sqc::Dialect dialect = CurrentDialect();
    const sqc::EngineKind engine = current.engine;
    const code::Extensions extensions = CodeExtensions();
    std::vector<std::wstring> wanted;
    for (const auto& s : x.schemas) wanted.push_back(Widen(s));
    const size_t schemaCount = wanted.size();

    RunGit(L"Comparing the export with " + branch + L"\u2026", [=, this]() -> std::function<void()> {
        const code::FileTexts exported = ReadFolder(temp);
        // Only the branch's files for the schemas exported, and only code and table files in
        // the layout (issue #111): a README or a hand-written script is none of the export's business.
        auto want = [&](const std::wstring& rel) {
            std::wstring schema;
            if (const auto p = code::ParsePath(rel, engine, extensions)) schema = p->schema;
            else if (const auto t = code::ParseTablePath(rel)) schema = t->schema;
            else return false;
            for (const auto& s : wanted)
                if (_wcsicmp(s.c_str(), schema.c_str()) == 0) return true;
            return false;
        };
        std::wstring error;
        const code::FileTexts committed = git::CommittedFiles(folder, want, error);
        size_t same = 0;
        const auto diffs = code::CompareExport(exported, committed, dialect, &same);
        std::wstring statusError;
        const auto changes = git::Status(folder, statusError);

        std::vector<ExportEntry> entries;
        for (const auto& d : diffs) {
            ExportEntry e;
            e.diff = d;
            const std::wstring path = Slashes(d.path);
            e.diff.path = path;
            if (const auto p = code::ParsePath(path, engine, extensions)) {
                e.schema = p->schema;
                e.type = code::KindName(p->kind);
                e.name = p->name;
                // An object the export couldn't read has no file for that reason alone: not
                // evidence that it was dropped, so no offer to delete its file.
                if (d.state == DiffState::NotInDatabase) {
                    const std::string label = Narrow(p->schema) + "." + Narrow(p->name) + (code::IsBody(p->kind) ? " (body)" : "");
                    const bool unreadable = std::any_of(failed.begin(), failed.end(), [&](const std::string& f) {
                        return f.size() > label.size() && _strnicmp(f.c_str(), label.c_str(), label.size()) == 0 && f[label.size()] == ':';
                    });
                    if (unreadable) continue;
                }
            } else if (const auto t = code::ParseTablePath(path)) {
                e.schema = t->schema;
                e.type = L"Table";
                e.name = t->name;
                if (d.state == DiffState::NotInDatabase) {
                    const std::string label = Narrow(t->schema) + "." + Narrow(t->name);
                    const bool unreadable = std::any_of(failed.begin(), failed.end(), [&](const std::string& f) {
                        return f.size() > label.size() && _strnicmp(f.c_str(), label.c_str(), label.size()) == 0 && f[label.size()] == ':';
                    });
                    if (unreadable) continue;
                }
            } else {
                e.name = path;
            }
            // Deleting is the one copy that loses something, so it waits to be asked for.
            e.ticked = d.state != DiffState::NotInDatabase;
            const std::wstring top = prefix + path;
            e.localEdits = std::any_of(changes.begin(), changes.end(),
                                       [&](const git::Change& c) { return _wcsicmp(c.path.c_str(), top.c_str()) == 0; });
            entries.push_back(std::move(e));
        }

        return [this, workspaceId, entries = std::move(entries), same, error, written, failed, branch, schemaCount] {
            Workspace* w = FindWorkspaceById(workspaceId);
            if (!w) return;
            WorkspaceScope scope(*this, *w);
            git.busy.clear();
            ExportState& x = dbExport;
            x.comparing = false;
            if (!error.empty()) {
                x.resultOk = false;
                x.result = L"The export worked, but the branch couldn't be read: " + error;
                FileLog::Write(L"Database export: reading %s failed: %s", branch.c_str(), error.c_str());
                Invalidate();
                return;
            }
            x.entries = entries;
            x.same = same;
            x.compared = true;
            x.sortedBy = -2;
            x.table.selected = -1;
            x.table.scroll = 0;
            const size_t n = entries.size();
            x.resultOk = failed.empty();
            x.result = L"Exported " + sqc::FormatCount(written) + (written == 1 ? L" file" : L" files") + L" from " +
                       std::to_wstring(schemaCount) + (schemaCount == 1 ? L" schema" : L" schemas") + L" and compared with " + branch +
                       L": " + (n == 0 ? std::wstring(L"no differences") : sqc::FormatCount(n) + (n == 1 ? L" difference" : L" differences")) +
                       L", " + sqc::FormatCount(same) + L" the same.";
            if (!failed.empty()) {
                x.result += L"\n" + std::to_wstring(failed.size()) + (failed.size() == 1 ? L" object" : L" objects") +
                            L" couldn't be read, so " + (failed.size() == 1 ? L"it isn't" : L"they aren't") + L" compared:";
                for (size_t i = 0; i < failed.size() && i < 5; ++i) x.result += L"\n  " + Widen(failed[i]);
                if (failed.size() > 5) x.result += L"\n  \u2026 and " + std::to_wstring(failed.size() - 5) + L" more (see the log)";
            }
            FileLog::Write(L"Database export compared with %s: %zu difference(s), %zu the same", branch.c_str(), n, same);
            Invalidate();
        };
    });
}

void App::CopyExportedFiles() {
    ExportState& x = dbExport;
    if (!git.Ready() || x.exporting || x.comparing) return;
    size_t writes = 0, deletes = 0, overwrites = 0;
    for (const auto& e : x.entries) {
        if (!e.ticked || e.copied) continue;
        (e.diff.state == DiffState::NotInDatabase ? deletes : writes)++;
        overwrites += e.localEdits;
    }
    if (writes + deletes == 0) return;
    const uint64_t workspaceId = ws_->id;
    auto copy = [this, workspaceId] {
        Workspace* w = FindWorkspaceById(workspaceId);
        if (!w) return;
        WorkspaceScope scope(*this, *w);
        ExportState& x = dbExport;
        size_t copied = 0, deleted = 0;
        std::vector<std::wstring> problems;
        for (auto& e : x.entries) {
            if (!e.ticked || e.copied) continue;
            const std::wstring target = git.folder + L"\\" + e.diff.path;
            std::wstring error;
            if (e.diff.state == DiffState::NotInDatabase) {
                if (!DeleteFileW(target.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
                    problems.push_back(e.diff.path + L": couldn't delete it (" + std::to_wstring(GetLastError()) + L")");
                    continue;
                }
                ++deleted;
            } else {
                std::error_code ec;
                fs::create_directories(fs::path(target).parent_path(), ec);
                if (!shell::WriteBytes(target, InTheFilesLineEnds(e.diff.exported, target), error)) {
                    problems.push_back(e.diff.path + L": " + error);
                    continue;
                }
                ++copied;
            }
            e.copied = true;
            e.ticked = false;
            e.localEdits = false;
        }
        x.resultOk = problems.empty();
        x.result = L"Copied " + sqc::FormatCount(copied) + (copied == 1 ? L" file" : L" files") + L" into the git folder";
        if (deleted > 0) x.result += L" and deleted " + sqc::FormatCount(deleted);
        x.result += L". Review and commit them in the Source control panel (Ctrl+Shift+G).";
        for (const auto& p : problems) x.result += L"\n" + p;
        FileLog::Write(L"Database export: copied %zu, deleted %zu, %zu problem(s) into %s", copied, deleted, problems.size(),
                       git.folder.c_str());
        for (const auto& p : problems) FileLog::Write(L"Database export: %s", p.c_str());
        // Open code tabs on those files show the new text (unless edited), and the panel lists them.
        ReloadCodeTabs();
        RefreshGit(false);
        Invalidate();
    };
    if (deletes == 0 && overwrites == 0) {
        copy();
        return;
    }
    std::wstring message;
    if (overwrites > 0)
        message += sqc::FormatCount(overwrites) + (overwrites == 1 ? L" file has" : L" files have") +
                   L" uncommitted edits in the git folder, which copying replaces with the database's version.\n\n";
    if (deletes > 0)
        message += sqc::FormatCount(deletes) + (deletes == 1 ? L" file isn't" : L" files aren't") +
                   L" in the database and will be deleted from the git folder. The branch still has " +
                   std::wstring(deletes == 1 ? L"it" : L"them") + L" until the deletion is committed.\n\n";
    message += L"Copy " + sqc::FormatCount(writes + deletes) + (writes + deletes == 1 ? L" change?" : L" changes?");
    Confirm(L"Copy into the git folder?", message, L"Copy", true, copy);
}

void App::ShowExportDifference(const ExportEntry& e) {
    const std::wstring branch = dbExport.branch.empty() ? std::wstring(L"git") : L"git  (" + dbExport.branch + L")";
    const std::wstring database = L"database  (" + current.name + L")";
    switch (e.diff.state) {
        case DiffState::Changed: {
            const std::wstring diff = code::LineDiff(Widen(WithoutCarriageReturns(e.diff.committed)),
                                                     Widen(WithoutCarriageReturns(e.diff.exported)), branch, database);
            ShowValue(L"Differences: " + e.diff.path,
                      diff.empty() ? L"Only line endings or trailing blanks differ." : diff);
            break;
        }
        case DiffState::New:
            ShowValue(L"Only in the database: " + e.diff.path, Widen(WithoutCarriageReturns(e.diff.exported)));
            break;
        case DiffState::NotInDatabase:
            ShowValue(L"Only in git: " + e.diff.path, Widen(WithoutCarriageReturns(e.diff.committed)));
            break;
    }
}

// -------------------------------------------------------------------------------------------
// The page

void PaintExportPage(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ExportState& x = app.dbExport;
    const GitState& g = app.git;
    const bool busy = x.exporting || x.comparing;

    // The session's own schema is ticked to start with: an Oracle server lists every system
    // schema too, and exporting SYS is nobody's intention.
    if (!x.schemasChosen && !app.schemas.empty()) {
        x.schemasChosen = true;
        const std::string own = Narrow(app.schemaName);
        for (const auto& s : app.schemas)
            if (s.name == own) x.schemas = {own};
        if (x.schemas.empty() && app.schemas.size() == 1) x.schemas = {app.schemas.front().name};
    }

    size_t ticked = 0;
    for (const auto& e : x.entries) ticked += e.ticked && !e.copied;
    const bool canExport = app.Connected() && g.Ready() && !busy && !x.schemas.empty();
    const std::wstring copyLabel = ticked == 0 ? std::wstring(L"Copy to git folder")
                                               : L"Copy " + sqc::FormatCount(ticked) + (ticked == 1 ? L" file" : L" files");
    std::error_code ec;
    const bool haveTemp = !x.tempFolder.empty() && fs::exists(x.tempFolder, ec);
    const Command commands[] = {
        {MakeId("export.run"), L"Export and compare", L'\uEDE1', canExport, x.compared ? ButtonStyle::Standard : ButtonStyle::Accent,
         L"Export the ticked schemas' code and table definitions to a temporary folder and compare them with this branch"},
        {MakeId("export.copy"), copyLabel, L'\uE8C8', !busy && ticked > 0 && g.Ready(),
         x.compared ? ButtonStyle::Accent : ButtonStyle::Standard, L"Copy the ticked differences into the git folder"},
        {MakeId("export.folder"), L"Open export folder", L'\uE838', haveTemp, ButtonStyle::Subtle, L"The temporary folder the last export went to"},
    };
    std::wstring caption;
    if (!app.Connected())
        caption = L"Not connected";
    else if (g.folder.empty())
        caption = L"No git folder for this instance";
    else
        caption = L"Compares with " + (g.Ready() ? g.BranchLabel() : std::wstring(L"the branch")) + L" in " + g.folder;
    int clicked = -1;
    const float top = PageHeader(app, c, L"Database export", caption, commands, &clicked);
    if (clicked == 0) app.Defer([&app] { app.StartDatabaseExport(); });
    if (clicked == 1) app.Defer([&app] { app.CopyExportedFiles(); });
    if (clicked == 2) shell::Open(app.Hwnd(), x.tempFolder);

    const Rect area = D2D1::RectF(c.left + 20, top, c.right - 20, c.bottom - 16);
    if (!app.Connected()) {
        const float y = EmptyState(app, area, L'\uEDE1', L"Not connected",
                                   L"The export reads the code from the database, and compares it with the instance's git folder.");
        const float bw = ui.ButtonWidth(L"Connect\u2026", 0) + 16;
        if (ui.Button(MakeId("export.connect"), MakeRect((area.left + area.right - bw) / 2, y, bw, 32), L"Connect\u2026", 0,
                      ButtonStyle::Accent))
            app.Defer([&app] { app.OpenConnections(); });
        return;
    }
    if (!g.Ready()) {
        const bool none = g.folder.empty();
        const float y = EmptyState(app, area, L'\uE895', none ? L"No git folder" : g.loading ? L"Reading the git folder\u2026" : L"The git folder isn't usable",
                                   none ? L"The export is compared with the instance's git folder. Create or choose one in the Source "
                                          L"control panel first."
                                        : g.info.error);
        if (!g.loading) {
            const float bw = ui.ButtonWidth(L"Source control", 0) + 16;
            if (ui.Button(MakeId("export.git"), MakeRect((area.left + area.right - bw) / 2, y, bw, 32), L"Source control", 0,
                          ButtonStyle::Accent))
                app.Defer([&app] { app.ShowSourceControl(); });
        }
        return;
    }

    const float x0 = c.left + 28, w = RectWidth(c) - 56;
    float y = top;

    // Schemas, as chips.
    {
        ui.Text(L"Schemas", D2D1::RectF(x0, y, x0 + 120, y + 28), Font::BodyStrong, t.text);
        if (app.schemas.size() > 1 && !busy) {
            const bool all = x.schemas.size() == app.schemas.size();
            const wchar_t* tl = all ? L"Untick all" : L"Tick all";
            const float tw = ui.ButtonWidth(tl, 0);
            if (ui.Button(MakeId("export.all.schemas"), MakeRect(x0 + w - tw, y, tw, 28), tl, 0, ButtonStyle::Subtle)) {
                x.schemas.clear();
                if (!all)
                    for (const auto& s : app.schemas) x.schemas.push_back(s.name);
            }
        }
        y += 34;
        if (app.schemas.empty()) {
            ui.Text(L"Loading the schemas\u2026", D2D1::RectF(x0, y, x0 + w, y + 24), Font::Caption, t.textSecondary);
            y += 30;
        }
        const float chipH = 28;
        float cx = x0;
        // At most four rows of chips: a server with hundreds of schemas scrolls in the tree,
        // not here; the ones beyond are still reachable with Tick all.
        int rows = 1;
        for (size_t i = 0; i < app.schemas.size(); ++i) {
            const std::string& schema = app.schemas[i].name;
            const float cw = std::min(w, std::ceil(ui.Measure(Widen(schema), Font::BodyStrong) + 28));
            if (cx + cw > x0 + w && cx > x0) {
                if (++rows > 4) break;
                cx = x0;
                y += chipH + 6;
            }
            const Rect cr = MakeRect(cx, y, cw, chipH);
            cx += cw + 6;
            const bool on = std::find(x.schemas.begin(), x.schemas.end(), schema) != x.schemas.end();
            bool hov = false, pr = false;
            if (ui.Behavior(MakeId("export.schema", i), cr, &hov, &pr) && !busy) {
                if (on)
                    std::erase(x.schemas, schema);
                else
                    x.schemas.push_back(schema);
            }
            const Color fill = on ? WithAlpha(t.accent, t.dark ? 0.22f : 0.12f) : pr ? t.controlPressed : hov ? t.controlHover : t.control;
            ui.FillRound(cr, 14, fill);
            ui.StrokeRound(Inflate(cr, -0.5f, -0.5f), 13.5f, on ? t.accent : t.controlStroke, on ? 1.5f : 1.0f);
            ui.Text(Widen(schema), D2D1::RectF(cr.left + 14, cr.top, cr.right - 8, cr.bottom), on ? Font::BodyStrong : Font::Body, t.text);
        }
        if (!app.schemas.empty()) y += chipH + 14;
    }

    // Progress, or what the last step said.
    if (x.exporting) {
        const double fraction = x.total ? static_cast<double>(x.done) / x.total : -1.0;
        const std::wstring status = x.total ? L"Exporting " + std::to_wstring(x.done + 1) + L" of " + std::to_wstring(x.total) +
                                                  L"  \u00B7  " + x.current
                                            : L"Listing the objects\u2026";
        const float cw = ui.ButtonWidth(L"Cancel", 0);
        ui.Text(status, D2D1::RectF(x0, y, x0 + w - cw - 12, y + 20), Font::Caption, t.textSecondary);
        ui.ProgressBar(D2D1::RectF(x0, y + 26, x0 + w - cw - 12, y + 30), fraction);
        if (ui.Button(MakeId("export.cancel"), MakeRect(x0 + w - cw, y, cw, 32), L"Cancel")) app.CancelDatabaseExport();
        ui.RequestAnimationFrame();
        y += 44;
    } else if (x.comparing) {
        ui.Text(L"Comparing with " + x.branch + L"\u2026", D2D1::RectF(x0, y, x0 + w, y + 20), Font::Caption, t.textSecondary);
        ui.ProgressBar(D2D1::RectF(x0, y + 26, x0 + w, y + 30), -1.0);
        ui.RequestAnimationFrame();
        y += 44;
    } else if (!x.result.empty()) {
        const Color tone = x.resultOk ? t.success : t.danger;
        const float th = std::max(20.0f, ui.MeasureHeight(x.result, Font::CaptionWrap, w - 48));
        const Rect sr = MakeRect(x0, y, w, th + 16);
        ui.FillRound(sr, 6, WithAlpha(tone, t.dark ? 0.12f : 0.07f));
        ui.StrokeRound(Inflate(sr, -0.5f, -0.5f), 6, WithAlpha(tone, 0.35f));
        ui.Glyph(x.resultOk ? L'\uE930' : L'\uEA39', MakeRect(sr.left + 6, sr.top + 6, 24, 24), tone);
        ui.Text(x.result, D2D1::RectF(sr.left + 36, sr.top + 8, sr.right - 10, sr.bottom - 6), Font::CaptionWrap, t.text,
                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        y += RectHeight(sr) + 12;
    }

    const Rect rest = D2D1::RectF(c.left + 20, y, c.right - 20, c.bottom - 16);
    if (!x.compared) {
        if (!busy)
            EmptyState(app, rest, L'\uEDE1', L"Export and compare",
                       L"Exports every view, procedure, function, trigger, package and type in the ticked schemas, and each "
                       L"table's definition, to a temporary folder, and lists how it differs from " + g.BranchLabel() +
                           L". Nothing in the git folder changes until you copy the differences you choose.");
        return;
    }
    if (x.entries.empty()) {
        EmptyState(app, rest, L'\uE930', L"No differences",
                   L"The database and " + x.branch + L" agree on all " + sqc::FormatCount(x.same) + L" files.");
        return;
    }

    // The differences: a tick each, then what and where.
    const size_t n = x.entries.size();
    size_t pending = 0;
    for (const auto& e : x.entries) pending += !e.copied;
    ui.Text(sqc::FormatCount(n) + (n == 1 ? L" difference" : L" differences") + L"  \u00B7  " + sqc::FormatCount(x.same) +
                L" the same  \u00B7  double-click one to see it",
            D2D1::RectF(x0, y, x0 + w - 120, y + 28), Font::Caption, t.textSecondary);
    if (pending > 0) {
        const wchar_t* all = ticked == pending ? L"Untick all" : L"Tick all";
        const float aw = ui.ButtonWidth(all, 0);
        if (ui.Button(MakeId("export.all"), MakeRect(x0 + w - aw, y, aw, 28), all, 0, ButtonStyle::Subtle, !busy)) {
            const bool on = ticked != pending;
            for (auto& e : x.entries)
                if (!e.copied) e.ticked = on;
        }
    }
    y += 34;

    if (x.sortedBy != x.table.sortColumn || x.sortedDesc != x.table.sortDescending) Sort(x);
    const Rect table = D2D1::RectF(c.left + 20, y, c.right - 20, c.bottom - 16);
    ui.FillRound(table, 6, t.card);
    ui.StrokeRound(Inflate(table, -0.5f, -0.5f), 6, t.cardStroke);
    static const TableColumn columns[] = {{L"", 0.3f},       {L"Difference", 1.3f}, {L"Schema", 1.0f},
                                          {L"Type", 1.3f},   {L"Name", 2.4f},       {L"Note", 2.6f}};
    float tickRight = 0;
    const TableEvents ev = ui.Table(
        MakeId("export.table"), Inflate(table, -4, -4), columns, static_cast<int>(n), x.table, [&](int row, int col, const Rect& cell, bool) {
            const ExportEntry& e = x.entries[static_cast<size_t>(row)];
            const Color dim = e.copied ? t.textTertiary : t.text;
            switch (col) {
                case 0: {
                    tickRight = cell.right;
                    const float cy = (cell.top + cell.bottom) / 2;
                    const Rect box = MakeRect(cell.left + 4, cy - 8, 16, 16);
                    if (e.copied) {
                        ui.Glyph(L'\uE73E', box, t.success, Font::IconSmall);
                        break;
                    }
                    ui.FillRound(box, 3, e.ticked ? t.accent : t.control);
                    ui.StrokeRound(Inflate(box, -0.5f, -0.5f), 3, e.ticked ? t.accent : t.controlStroke);
                    if (e.ticked) ui.Glyph(L'\uE73E', box, Rgb(0xFFFFFF), Font::IconSmall);
                    break;
                }
                case 1: {
                    const Color tone = e.copied ? t.textTertiary
                                       : e.diff.state == DiffState::NotInDatabase ? t.danger
                                       : e.diff.state == DiffState::New           ? t.success
                                                                                  : t.warning;
                    ui.Text(StateLabel(e.diff.state), cell, Font::BodyStrong, tone);
                    break;
                }
                case 2: ui.Text(e.schema, cell, Font::Body, dim); break;
                case 3: ui.Text(e.type, cell, Font::Body, e.copied ? t.textTertiary : t.textSecondary); break;
                case 4: ui.Text(e.name, cell, Font::Body, dim); break;
                case 5: ui.Text(Note(e), cell, Font::Caption, e.localEdits && !e.copied ? t.warning : t.textSecondary); break;
            }
        });
    // A click in the tick column ticks; anywhere else only selects, as in the result grid.
    if (ev.clicked >= 0 && tickRight > 0 && ui.in.mouseX <= tickRight && !busy) {
        ExportEntry& e = x.entries[static_cast<size_t>(ev.clicked)];
        if (!e.copied) e.ticked = !e.ticked;
    }
    if (ev.activated >= 0) {
        const ExportEntry e = x.entries[static_cast<size_t>(ev.activated)];
        app.Defer([&app, e] { app.ShowExportDifference(e); });
    }
    if (ev.contextRow >= 0) {
        const ExportEntry e = x.entries[static_cast<size_t>(ev.contextRow)];
        std::vector<MenuItem> items;  // issue #30: app-drawn
        items.push_back({e.diff.state == DiffState::Changed ? L"Show the differences" : L"Show the file", {}, false, true,
                         [&app, e] { app.ShowExportDifference(e); }});
        if (e.diff.state != DiffState::NotInDatabase)
            items.push_back({L"Open the database's version in a new tab", {}, false, true, [&app, e] {
                                 // A scratch tab, not the file: what is in it decides nothing until it is saved.
                                 app.NewDocument(Widen(WithoutCarriageReturns(e.diff.exported)),
                                                 e.name.empty() ? shell::FileName(e.diff.path) : e.name);
                                 app.Navigate(Page::Editor);
                             }});
        if (e.diff.state != DiffState::New)
            items.push_back({L"Open the git folder's file", {}, false, true,
                             [&app, e] { app.OpenRepoFile(app.git.info.prefix + e.diff.path); }});
        app.ShowMenu(std::move(items));
    }
}
