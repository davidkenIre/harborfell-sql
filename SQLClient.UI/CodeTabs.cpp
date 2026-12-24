// Database code in git (issue #17): code tabs, the comparison with the database, sync, and
// the git operations behind the Source control page.
//
// A code tab is an editor tab with a CodeLink. Its text comes from the object's file on the
// current branch when there is one, otherwise from the database; either way the database's
// copy is fetched on the metadata connection and compared. The file is the source of truth -
// "sync" always means making the database match the file, never the reverse; taking the
// database's copy into the file is a separate, deliberate action (Use database version), and
// even that only changes the tab until it is saved.
//
// Git runs on one worker thread of its own, one operation at a time (two gits at once fight
// over index.lock). Its answers come back to the window through WM_APP_CALLBACK.

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include <shlobj.h>

#include "App.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace code = sqc::code;
namespace git = sqc::git;

struct App::GitWorker {
    std::mutex lock;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
};

namespace {

bool FileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring WithoutTrailingSlash(std::wstring s) {
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

std::wstring Join(const std::wstring& root, const std::wstring& rel) { return WithoutTrailingSlash(root) + L"\\" + rel; }

// path relative to root, or empty when it is not inside it. Windows paths: case-insensitive.
std::wstring RelativeTo(const std::wstring& path, const std::wstring& root) {
    const std::wstring r = WithoutTrailingSlash(root);
    if (r.empty() || path.size() <= r.size() + 1 || _wcsnicmp(path.c_str(), r.c_str(), r.size()) != 0) return {};
    if (path[r.size()] != L'\\' && path[r.size()] != L'/') return {};
    return path.substr(r.size() + 1);
}

std::wstring StripCarriageReturns(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s)
        if (c != L'\r') out += c;
    return out;
}

bool UsesLineFeedsOnly(const std::wstring& s) { return s.find(L"\r\n") == std::wstring::npos && s.find(L'\n') != std::wstring::npos; }

bool SameObject(const CodeLink& c, const sqc::ObjectInfo& o, code::Kind kind) {
    return c.kind == kind && c.object.schema == o.schema && c.object.name == o.name;
}

}  // namespace

// -------------------------------------------------------------------------------------------
// The git worker

void App::RunGit(std::wstring busy, std::function<std::function<void()>()> work) {
    if (!gitWorker_) {
        gitWorker_ = std::make_shared<GitWorker>();
        // Detached and never stopped: a push in flight at exit must not hold the window open,
        // and the process ending takes the thread (and any git child) with it.
        std::thread([w = gitWorker_] {
            for (;;) {
                std::function<void()> job;
                {
                    std::unique_lock l(w->lock);
                    w->wake.wait(l, [&] { return !w->jobs.empty(); });
                    job = std::move(w->jobs.front());
                    w->jobs.pop_front();
                }
                job();
            }
        }).detach();
    }
    if (!busy.empty()) git.busy = std::move(busy);
    const HWND hwnd = hwnd_;
    {
        std::lock_guard l(gitWorker_->lock);
        gitWorker_->jobs.push_back([hwnd, work = std::move(work)] {
            std::function<void()> done;
            try {
                done = work();
            } catch (const std::exception& ex) {
                const std::string what = ex.what();
                done = [what] { FileLog::Write(L"Git worker: %S", what.c_str()); };
            }
            auto* posted = new std::function<void()>(std::move(done));
            if (!PostMessageW(hwnd, WM_APP_CALLBACK, 0, reinterpret_cast<LPARAM>(posted))) delete posted;
        });
    }
    gitWorker_->wake.notify_one();
    Invalidate();
}

App::GitSnapshot App::TakeGitSnapshot(const std::wstring& folder) {
    GitSnapshot s;
    s.info = git::Inspect(folder);
    if (s.info.ok) {
        std::wstring error;
        s.changes = git::Status(folder, error);
        s.branches = git::ListBranches(folder, error);
    }
    return s;
}

void App::ApplyGit(uint64_t generation, const GitSnapshot& s, const git::Result* op, const std::wstring& okText, bool reloadTabs) {
    // Generations are unique across connections, so the answer finds the workspace it was
    // asked for even when another is on screen now; dropping it would leave that workspace
    // saying "Pushing..." for ever. No match: its folder changed, or it was disconnected.
    Workspace* owner = nullptr;
    for (auto& w : workspaces)
        if (w->git.generation == generation) owner = w.get();
    if (!owner) return;
    WorkspaceScope scope(*this, *owner);
    const std::wstring previousError = git.info.ok ? std::wstring() : git.info.error;
    git.busy.clear();
    git.loading = false;
    git.info = s.info;
    git.changes = s.changes;
    git.branches = s.branches;
    std::erase_if(git.excluded, [&](const std::wstring& p) {
        for (const auto& c : git.changes)
            if (c.path == p) return false;
        return true;
    });
    if (op) {
        git.resultOk = op->Ok();
        git.result = op->Ok() ? okText : op->Message();
        FileLog::Write(L"Git %s: %s", op->Ok() ? L"ok" : L"failed", git.result.c_str());
    }
    // Once per distinct error, not on every refresh that finds the same one.
    if (!s.info.ok && s.info.error != previousError) FileLog::Write(L"Git folder %s: %s", git.folder.c_str(), s.info.error.c_str());
    if (reloadTabs) ReloadCodeTabs();
    BindCodeTabs();
    Invalidate();
}

void App::SetGitFolder(const std::wstring& folder) {
    const std::wstring f = WithoutTrailingSlash(std::wstring(sqc::TrimView(folder)));
    if (f == git.folder && (git.Ready() || git.loading)) return;
    const uint64_t generation = nextGitGeneration_++;
    const std::wstring message = git.commitMessage;
    git = GitState{};
    git.generation = generation;
    git.folder = f;
    git.commitMessage = message;  // a half-written message survives a reconnect
    for (auto& d : docs)
        if (d->code) EvaluateCode(*d);
    if (!f.empty()) RefreshGit(false);
}

void App::RefreshGit(bool fetch) {
    if (git.folder.empty() || !git.busy.empty()) return;
    const std::wstring folder = git.folder;
    const uint64_t generation = git.generation;
    git.loading = true;
    RunGit(fetch ? L"Fetching\u2026" : L"", [this, folder, generation, fetch]() -> std::function<void()> {
        git::Result fetched;
        if (fetch) fetched = git::Fetch(folder);
        GitSnapshot s = TakeGitSnapshot(folder);
        return [this, generation, fetch, fetched, s] { ApplyGit(generation, s, fetch ? &fetched : nullptr, L"Fetched from the remote.", false); };
    });
}

void App::GitCommit() {
    if (!git.Ready() || !git.busy.empty()) return;
    const std::wstring message(sqc::TrimView(git.commitMessage));
    if (message.empty()) {
        git.result = L"Write a commit message first.";
        git.resultOk = false;
        return;
    }
    std::vector<std::wstring> paths;
    for (const auto& c : git.changes)
        if (std::find(git.excluded.begin(), git.excluded.end(), c.path) == git.excluded.end()) paths.push_back(c.path);
    if (paths.empty()) {
        git.result = L"Tick the changes to commit.";
        git.resultOk = false;
        return;
    }
    auto commit = [this, message, paths] {
        const std::wstring folder = git.folder, top = git.info.topLevel;
        const uint64_t generation = git.generation;
        RunGit(L"Committing\u2026", [this, folder, top, generation, message, paths]() -> std::function<void()> {
            git::Result r = git::Commit(top, message, paths);
            GitSnapshot s = TakeGitSnapshot(folder);
            return [this, generation, r, s, n = paths.size()] {
                ApplyGit(generation, s, &r, L"Committed " + std::to_wstring(n) + (n == 1 ? L" file." : L" files."), false);
                if (r.Ok()) git.commitMessage.clear();
            };
        });
    };
    // A file with unsaved edits in a tab: the commit takes it as it is on disk.
    int unsaved = 0;
    for (const auto& d : docs)
        if (d->Dirty() && !d->path.empty())
            for (const auto& p : paths)
                if (_wcsicmp(Join(git.info.topLevel, p).c_str(), d->path.c_str()) == 0) ++unsaved;
    if (unsaved > 0)
        Confirm(L"Unsaved changes", std::to_wstring(unsaved) + (unsaved == 1 ? L" tab has" : L" tabs have") +
                                        L" edits that are not saved. The commit takes the files as they are on disk.",
                L"Commit anyway", false, commit);
    else
        commit();
}

void App::GitPull() {
    if (!git.Ready() || !git.busy.empty()) return;
    const std::wstring folder = git.folder;
    const uint64_t generation = git.generation;
    RunGit(L"Pulling\u2026", [this, folder, generation]() -> std::function<void()> {
        git::Result r = git::Pull(folder);
        GitSnapshot s = TakeGitSnapshot(folder);
        return [this, generation, r, s] { ApplyGit(generation, s, &r, L"Up to date with the remote.", r.Ok()); };
    });
}

void App::GitPush() {
    if (!git.Ready() || !git.busy.empty()) return;
    const std::wstring folder = git.folder;
    const uint64_t generation = git.generation;
    const bool publish = git.info.upstream.empty();
    RunGit(L"Pushing\u2026", [this, folder, generation, publish]() -> std::function<void()> {
        git::Result r = git::Push(folder, publish);
        GitSnapshot s = TakeGitSnapshot(folder);
        return [this, generation, r, s, publish] {
            ApplyGit(generation, s, &r, publish ? L"Published the branch to origin." : L"Pushed.", false);
        };
    });
}

void App::GitSwitch(const std::wstring& branch, bool remote) {
    if (!git.Ready() || !git.busy.empty()) return;
    const std::wstring folder = git.folder;
    const uint64_t generation = git.generation;
    RunGit(L"Switching to " + branch + L"\u2026", [this, folder, generation, branch, remote]() -> std::function<void()> {
        git::Result r = git::Switch(folder, branch, remote);
        GitSnapshot s = TakeGitSnapshot(folder);
        return [this, generation, r, s] { ApplyGit(generation, s, &r, L"On " + s.info.branch + L".", r.Ok()); };
    });
}

void App::GitCreateBranch(const std::wstring& typed) {
    if (!git.Ready() || !git.busy.empty()) return;
    const std::wstring name(sqc::TrimView(typed));
    if (name.empty()) return;
    const std::wstring folder = git.folder;
    const uint64_t generation = git.generation;
    RunGit(L"Creating " + name + L"\u2026", [this, folder, generation, name]() -> std::function<void()> {
        git::Result r = git::CreateBranch(folder, name);
        GitSnapshot s = TakeGitSnapshot(folder);
        return [this, generation, r, s, name] { ApplyGit(generation, s, &r, L"Created " + name + L" and switched to it.", false); };
    });
}

// -------------------------------------------------------------------------------------------
// A repository for the connection (filling it from the database is ExportPage.cpp's, issue #28)

// The folder belongs to the connection's instance (issue #23), so every other connection to
// the same server picks it up too - the reason instances exist.
void App::SetProfileGitFolder(const std::wstring& folder) {
    const int i = FindInstance(current.instanceId);
    if (i < 0) return;
    sqc::InstanceProfile inst = instances[i];
    inst.gitFolder = folder;
    profileStore.SaveInstance(inst);
    ReloadProfiles();  // which hands the new folder to SetGitFolder, in every open workspace
    FileLog::Write(L"Git folder for instance %s: %s", inst.name.c_str(), folder.c_str());
}

void App::CreateRepository() {
    if (!Connected() || !git.busy.empty()) return;
    Defer([this] {
        const auto picked = shell::PickFolder(hwnd_, L"Choose a folder for this connection's code (use New folder for an empty one)");
        if (!picked) return;
        const std::wstring folder = WithoutTrailingSlash(*picked);
        RunGit(L"Creating the repository\u2026", [this, folder]() -> std::function<void()> {
            // A folder already inside a working copy is used as it is: a repository holding
            // several instances is a fine layout, and init inside one would nest a second.
            const git::RepoInfo existing = git::Inspect(folder);
            git::Result r;
            if (!existing.ok) r = git::Init(folder);
            const bool created = !existing.ok;
            return [this, folder, r, created] {
                git.busy.clear();
                if (created && !r.Ok()) {
                    git.resultOk = false;
                    git.result = L"Couldn't create a repository in " + folder + L": " + r.Message();
                    FileLog::Write(L"git init %s failed: %s", folder.c_str(), r.Message().c_str());
                    return;
                }
                SetProfileGitFolder(folder);
                git.resultOk = true;
                git.result = created ? L"Created a repository in " + folder + L". Fill it from the database on the Database export page."
                                     : folder + L" is already in a repository; using it. Fill it from the database on the Database export page.";
            };
        });
    });
}

void App::UseExistingRepository() {
    if (!Connected()) return;
    Defer([this] {
        if (const auto picked = shell::PickFolder(hwnd_, L"Choose this instance's folder in a git working copy"))
            SetProfileGitFolder(WithoutTrailingSlash(*picked));
    });
}

// -------------------------------------------------------------------------------------------
// Code tabs

void App::OpenCode(const sqc::ObjectInfo& object, bool body) {
    const auto kind = code::KindOf(object.type, body);
    if (!kind) {
        ShowObject(object);
        return;
    }
    Navigate(Page::Editor);
    for (size_t i = 0; i < docs.size(); ++i)
        if (docs[i]->code && SameObject(*docs[i]->code, object, *kind)) {
            activeDoc = i;
            Invalidate();
            return;
        }
    auto link = std::make_unique<CodeLink>();
    link->object = object;
    link->kind = *kind;
    link->body = body;

    Document* d = nullptr;
    // A copy: CodeExtensions() is a temporary, and a reference into it dangles at the semicolon.
    const code::ExtensionList extensions = CodeExtensions()[*kind];
    if (git.Ready() && !extensions.empty()) {
        // The first listed extension that exists wins; a new file gets the first one.
        const auto candidates = code::CandidatePaths(Widen(object.schema), *kind, Widen(object.name), extensions);
        std::wstring found;
        for (const auto& c : candidates)
            if (FileExists(Join(git.folder, c))) {
                found = Join(git.folder, c);
                break;
            }
        std::wstring text, error;
        if (!found.empty() && shell::ReadTextFile(found, text, error)) {
            d = &NewDocument(StripCarriageReturns(text), shell::FileName(found));
            d->path = found;
            d->lineFeeds = UsesLineFeedsOnly(text);
        } else {
            const std::wstring path = Join(git.folder, candidates.front());
            d = &NewDocument(L"", shell::FileName(path));
            d->path = path;
            link->fill = true;
            if (!error.empty()) link->message = L"Couldn't read " + found + L": " + error;
        }
    } else {
        std::wstring title = Widen(object.name);
        if (code::HasBody(object.type)) title += body ? L" (body)" : L" (spec)";
        d = &NewDocument(L"", title);
        link->fill = true;
    }
    d->code = std::move(link);
    RequestSource(*d);
    FileLog::Write(L"Opened %s %S.%S%s", code::KindName(*kind), object.schema.c_str(), object.name.c_str(),
                   d->path.empty() ? L" (no git folder)" : (L" from " + d->path).c_str());
}

void App::RequestSource(Document& doc) {
    if (!doc.code) return;
    CodeLink& c = *doc.code;
    if (!Connected()) {
        c.state = CodeLink::State::Failed;
        c.message = L"Not connected: connect to compare it with the database.";
        return;
    }
    c.request = nextSourceRequest_++;
    c.state = CodeLink::State::Loading;
    session_->LoadSource(c.request, c.object, c.body);
}

void App::OnSourceLoaded(const sqc::SessionEvent& e) {
    for (auto& d : docs) {
        if (!d->code || d->code->request != e.run) continue;
        CodeLink& c = *d->code;
        if (e.error) {
            c.state = CodeLink::State::Failed;
            c.message = Widen(e.message);
            c.fill = false;
            return;
        }
        c.state = CodeLink::State::NoRepo;  // anything but Loading: EvaluateCode decides which
        c.dbScript = StripCarriageReturns(Widen(e.ddl));
        c.dbNormalized = c.dbScript.empty() ? std::wstring() : code::Normalize(c.dbScript, CurrentDialect());
        if (c.fill) {
            c.fill = false;
            if (!c.dbScript.empty()) {
                d->buffer.SetText(c.dbScript);
                d->buffer.MarkSaved();
                // In a repo, the tab is a file that does not exist yet: unsaved, so Save is the
                // obvious next step and closing asks.
                d->restoredDirty = !d->path.empty();
            }
        }
        EvaluateCode(*d);
        return;
    }
}

void App::EvaluateCode(Document& doc) {
    if (!doc.code) return;
    CodeLink& c = *doc.code;
    c.comparedRevision = doc.buffer.Revision();
    if (c.state == CodeLink::State::Loading || c.state == CodeLink::State::Failed) return;
    const bool inRepo = git.Ready() && !doc.path.empty() && !RelativeTo(doc.path, git.folder).empty();
    if (!inRepo) {
        c.state = c.dbScript.empty() ? CodeLink::State::NotInDatabase : CodeLink::State::NoRepo;
        return;
    }
    if (!FileExists(doc.path)) {
        c.state = c.dbScript.empty() ? CodeLink::State::NotInDatabase : CodeLink::State::NotInRepo;
        return;
    }
    if (c.dbScript.empty()) {
        c.state = CodeLink::State::NotInDatabase;
        return;
    }
    c.state = code::Normalize(doc.buffer.GetText(), CurrentDialect()) == c.dbNormalized ? CodeLink::State::Same
                                                                                         : CodeLink::State::Differs;
}

void App::CompareCode(Document& doc) {
    if (!doc.code) return;
    const CodeLink& c = *doc.code;
    const std::wstring mine = code::Normalize(doc.buffer.GetText(), CurrentDialect());
    const std::wstring branch = git.BranchLabel();
    const std::wstring diff = code::LineDiff(c.dbNormalized, mine, L"database  (" + current.name + L")",
                                             branch.empty() ? L"this tab" : L"git  (" + branch + L")");
    ShowValue(L"Differences: " + doc.title,
              diff.empty() ? L"No differences."
                           : L"Compared without the CREATE header, line endings and trailing blanks, which the database "
                             L"rewrites.\n\n" + diff);
}

void App::UseDatabaseVersion(Document& doc) {
    if (!doc.code || doc.code->dbScript.empty()) return;
    // One undoable edit, so Ctrl+Z brings the file's text back.
    doc.buffer.SelectAll();
    doc.buffer.Insert(doc.code->dbScript);
    doc.view.revealCaret = true;
    EvaluateCode(doc);
    Navigate(Page::Editor);
}

void App::SyncCode(Document& doc) {
    if (!doc.code) return;
    if (!Connected()) {
        OpenConnections();
        return;
    }
    Document* d = &doc;
    auto deploy = [this, d] {
        for (auto& o : docs) {
            if (o.get() != d) continue;
            std::wstring text, error;
            if (!shell::ReadTextFile(d->path, text, error)) {
                ShowMessage(L"Couldn't sync", d->path + L"\n\n" + error);
                return;
            }
            auto statements = code::DeployStatements(StripCarriageReturns(text), CurrentDialect(), Widen(d->code->object.schema),
                                                     d->code->kind);
            if (statements.empty()) {
                ShowMessage(L"Nothing to sync", L"The file has no statements.");
                return;
            }
            FileLog::Write(L"Sync %s from %s (%s)", d->title.c_str(), git.BranchLabel().c_str(), current.name.c_str());
            d->code->syncing = true;
            // The ordinary run path: the Production confirmation, Messages and History all apply.
            StartRun(*d, std::move(statements), false);
            return;
        }
    };
    // Sync means "the branch's version", which is the file as saved - not unsaved edits.
    if (doc.Dirty())
        Confirm(L"Save and sync?",
                L"This tab has changes that are not saved. Sync makes the database match the file in git, so it saves the "
                L"tab first.",
                L"Save and sync", false, [this, d, deploy] {
                    for (auto& o : docs)
                        if (o.get() == d && SaveDocument(*d, false)) deploy();
                });
    else
        deploy();
}

void App::BindCodeTabs() {
    if (!git.Ready()) return;
    const code::Extensions extensions = CodeExtensions();
    for (auto& d : docs) {
        if (d->code) {
            // Its state may have hung on the repo (opened before git answered).
            if (d->code->state != CodeLink::State::Loading) EvaluateCode(*d);
            continue;
        }
        if (d->path.empty()) continue;
        const std::wstring rel = RelativeTo(d->path, git.folder);
        if (rel.empty()) continue;
        const auto p = code::ParsePath(rel, current.engine, extensions);
        if (!p) continue;
        auto link = std::make_unique<CodeLink>();
        link->kind = p->kind;
        link->body = code::IsBody(p->kind);
        link->object.type = code::ObjectTypeOf(p->kind);
        link->object.schema = Narrow(p->schema);
        link->object.name = Narrow(p->name);
        // Oracle folds unquoted names to upper case, and people name files in lower case: the
        // object do_it.prc holds is DO_IT, unless only a quoted name could be "do_it".
        if (current.engine == sqc::EngineKind::Oracle) {
            for (std::string* s : {&link->object.schema, &link->object.name}) {
                const std::wstring up = sqc::ToUpperAscii(Widen(*s));
                if (code::Identifier(up, sqc::Dialect::Oracle) == up) *s = Narrow(up);
            }
        }
        d->code = std::move(link);
        RequestSource(*d);
    }
}

void App::ReloadCodeTabs() {
    int skipped = 0;
    for (auto& d : docs) {
        if (!d->code || d->path.empty() || RelativeTo(d->path, git.folder).empty()) continue;
        if (d->Dirty()) {
            ++skipped;
            continue;
        }
        std::wstring text, error;
        if (FileExists(d->path) && shell::ReadTextFile(d->path, text, error)) {
            const std::wstring clean = StripCarriageReturns(text);
            if (clean != d->buffer.GetText()) {
                d->buffer.SetText(clean);
                d->buffer.MarkSaved();
            }
            d->lineFeeds = UsesLineFeedsOnly(text);
        } else {
            d->code->fill = true;  // not on this branch: show the database's copy, unsaved
        }
        RequestSource(*d);
    }
    if (skipped > 0)
        git.result += L" " + std::to_wstring(skipped) + (skipped == 1 ? L" tab has" : L" tabs have") +
                      L" unsaved edits and kept them: save or close to see the branch's version.";
}

void App::OpenRepoFile(const std::wstring& relativeToTop) {
    if (!git.Ready()) return;
    const std::wstring path = Join(git.info.topLevel, relativeToTop);
    for (size_t i = 0; i < docs.size(); ++i)
        if (_wcsicmp(docs[i]->path.c_str(), path.c_str()) == 0) {
            activeDoc = i;
            Navigate(Page::Editor);
            return;
        }
    std::wstring text, error;
    if (!shell::ReadTextFile(path, text, error)) {
        ShowMessage(L"Couldn't open", path + L"\n\n" + error);  // a deleted file, for one
        return;
    }
    Document& d = NewDocument(StripCarriageReturns(text), shell::FileName(path));
    d.path = path;
    d.lineFeeds = UsesLineFeedsOnly(text);
    BindCodeTabs();
    Navigate(Page::Editor);
}

// -------------------------------------------------------------------------------------------
// A code tab's status, in the tab row (issue #65). It was a banner above the editor, 44-80 px
// tall, that appeared the moment typing made the tab differ from the database. The editor moved
// down under the caret and the user lost their place. Now it is a chip at the right of the tab
// row: a mark, a short title (dropped when the row is narrow) and small buttons. The full
// explanation is the chip's tooltip, and each button's name is its own tooltip. Nothing below
// it ever moves. The tabs themselves carry a coloured mark for their status (CodeTabMark).

float PaintCodeStatus(App& app, Document& doc, float right, const Rect& row) {
    if (!doc.code) return 0;
    CodeLink& c = *doc.code;
    // Typing changes the answer: work it out again when the text has changed.
    if (c.comparedRevision != doc.buffer.Revision() &&
        (c.state == CodeLink::State::Same || c.state == CodeLink::State::Differs))
        app.EvaluateCode(doc);
    if (c.state == CodeLink::State::Same && !c.uncommitted) return 0;

    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const std::wstring branch = app.git.BranchLabel();
    const std::wstring onBranch = branch.empty() ? L"" : L" on " + branch;
    std::wstring title, text;
    Color tone = t.textSecondary;
    bool neutral = true;
    wchar_t glyph = L'\uE946';
    struct Action {
        const char* id;
        std::wstring label;
        wchar_t glyph;
        bool primary;  // drawn with its name, in the accent colour; the rest are icons
        bool enabled;
    };
    std::vector<Action> actions;
    const bool canRun = app.Connected() && !doc.running;
    const bool waiting = c.uncommitted && (c.state == CodeLink::State::Differs || c.state == CodeLink::State::NotInDatabase);
    switch (waiting ? CodeLink::State::Same : c.state) {
        case CodeLink::State::Same:  // here only as "waiting for Commit"
            title = L"Not committed yet";
            text = L"The change is in this session's open transaction. Commit keeps it (and compares again); Rollback undoes it.";
            actions = {{"code.commit", L"Commit", L'\uE8FB', true, app.Connected()},
                       {"code.rollback", L"Rollback", L'\uE7A7', false, app.Connected()}};
            break;
        case CodeLink::State::Loading:
            title = L"Comparing\u2026";
            text = L"Comparing the file with the database.";
            break;
        case CodeLink::State::Differs:
            title = L"Differs from the database";
            text = L"The file" + onBranch + L" and " + app.current.name + L" don't say the same thing.";
            tone = t.warning;
            neutral = false;
            glyph = L'\uE7BA';
            actions = {{"code.compare", L"Compare with the database", L'\uE8AB', false, true},
                       {"code.usedb", L"Use the database's version", L'\uE896', false, !c.dbScript.empty()},
                       {"code.sync", L"Sync database", L'\uE898', true, canRun}};
            break;
        case CodeLink::State::NotInRepo:
            title = L"Not in git yet";
            text = L"This is the database's copy. Save writes it to " + doc.path + L".";
            actions = {{"code.save", L"Save to git", L'\uE74E', true, true}};
            break;
        case CodeLink::State::NotInDatabase:
            title = L"Not in the database";
            text = doc.path.empty() ? L"No such object on " + app.current.name + L"."
                                    : L"Sync creates it on " + app.current.name + L" from the file" + onBranch + L".";
            tone = t.warning;
            neutral = false;
            glyph = L'\uE7BA';
            if (!doc.path.empty()) actions = {{"code.sync", L"Sync database", L'\uE898', true, canRun}};
            break;
        case CodeLink::State::NoRepo:
            title = L"Database copy";
            text = app.git.folder.empty() ? L"This connection has no git folder; set one in its settings to keep code in git."
                                          : L"The git folder isn't usable: " + app.git.info.error;
            actions = {{"code.settings", L"Connection settings", L'\uE713', false, true}};
            break;
        case CodeLink::State::Failed:
            title = L"Couldn't read it";
            text = c.message;
            tone = t.danger;
            neutral = false;
            glyph = L'\uEA39';
            actions = {{"code.retry", L"Try again", L'\uE72C', false, app.Connected()}};
            break;
    }

    // Laid out right to left: the buttons, then the title if there is room, then the mark.
    const float h = 28, top = row.top + (RectHeight(row) - h) / 2;
    // It gives way to the tabs in steps: first the title goes, then the main button's name, so
    // that at least one tab stays readable. The screen test, with both side panels open, had the
    // full chip take the whole row and no tab left to see.
    const float tabsNeed = std::min(200.0f, 120.0f * static_cast<float>(app.docs.size()));
    const float room = right - row.left - tabsNeed;
    const float titleW = ui.Measure(title, Font::Caption) + 10;
    auto buttonsWidth = [&](bool named) {
        float w = 0;
        for (const auto& a : actions) w += (a.primary && named ? ui.ButtonWidth(a.label, a.glyph) - 6 : 28.0f) + 2;
        return w;
    };
    // What a button (or the narrow chip's menu) does, once the frame is over.
    Document* d = &doc;
    auto perform = [&app, d](std::string id) {
        app.Defer([&app, d, id] {
            for (auto& o : app.docs) {
                if (o.get() != d) continue;
                if (id == "code.compare") app.CompareCode(*d);
                if (id == "code.usedb") app.UseDatabaseVersion(*d);
                if (id == "code.sync") app.SyncCode(*d);
                if (id == "code.save") app.SaveDocument(*d, false);
                if (id == "code.retry") app.RequestSource(*d);
                if (id == "code.settings") app.OpenConnections();
                if (id == "code.commit") app.Commit();
                if (id == "code.rollback") app.Rollback();
            }
        });
    };

    // Narrowest of all: only the mark, as a button that lists the actions in a menu.
    if (30 + buttonsWidth(false) > room) {
        const Rect chip = D2D1::RectF(right - 30, top, right, top + h);
        ui.FillRound(chip, 6, WithAlpha(tone, t.dark ? 0.14f : 0.09f));
        const Id id = MakeId("code.status.menu");
        bool hov = false;
        if (ui.Behavior(id, chip, &hov, nullptr) && !actions.empty()) {
            std::vector<MenuItem> items;
            for (const auto& a : actions) items.push_back({a.label, {}, false, a.enabled, [perform, a] { perform(a.id); }});
            app.ShowMenu(std::move(items), &chip);
        }
        if (c.state == CodeLink::State::Loading)
            ui.ProgressRing(chip.left + 15, top + h / 2, 5, t.accent);
        else
            ui.Glyph(glyph, chip, neutral ? t.text : tone, Font::IconSmall);
        if (hov) ui.Tooltip(title + L". " + text + (actions.empty() ? L"" : L" Click for what you can do."));
        return 30;
    }

    const bool named = 30 + buttonsWidth(true) <= room;
    const float buttonsW = buttonsWidth(named);
    const bool showTitle = 30 + buttonsW + titleW <= room;
    const float chipW = 26 + (showTitle ? titleW : 0) + buttonsW + 4;
    const Rect chip = D2D1::RectF(right - chipW, top, right, top + h);
    ui.FillRound(chip, 6, WithAlpha(tone, t.dark ? 0.14f : 0.09f));
    const Rect markR = MakeRect(chip.left + 4, top, 20, h);
    if (c.state == CodeLink::State::Loading)
        ui.ProgressRing(markR.left + 10, top + h / 2, 5, t.accent);
    else
        ui.Glyph(glyph, markR, neutral ? t.text : tone, Font::IconSmall);
    const Rect infoR = D2D1::RectF(chip.left, top, chip.left + 26 + (showTitle ? titleW : 0), top + h);
    if (showTitle) ui.Text(title, D2D1::RectF(chip.left + 26, top, infoR.right, top + h), Font::Caption, t.text);
    if (ui.Hovered(MakeId("code.status.info"), infoR)) ui.Tooltip(title + L". " + text);

    float bx = infoR.right;
    for (const auto& a : actions) {
        const bool withName = a.primary && named;
        const float w = withName ? ui.ButtonWidth(a.label, a.glyph) - 6 : 28.0f;
        const Rect br = MakeRect(bx, top + 1, w, h - 2);
        bx += w + 2;
        if (ui.Button(MakeId(a.id), br, withName ? a.label : L"", a.glyph, a.primary ? ButtonStyle::Accent : ButtonStyle::Subtle,
                      a.enabled))
            perform(a.id);
        if (ui.Hovered(MakeId(a.id), br)) ui.Tooltip(a.label);
    }
    return chipW;
}

// The mark a code tab carries in the tab strip: its status colour. show is false for no mark.
Color CodeTabMark(const App& app, const Document& doc, bool& show) {
    show = false;
    if (!doc.code) return {};
    const CodeLink& c = *doc.code;
    show = true;
    if (c.uncommitted) return app.theme.accent;
    switch (c.state) {
        case CodeLink::State::Differs:
        case CodeLink::State::NotInDatabase: return app.theme.warning;
        case CodeLink::State::Failed: return app.theme.danger;
        case CodeLink::State::NotInRepo: return app.theme.accent;
        default: break;
    }
    show = false;
    return {};
}
