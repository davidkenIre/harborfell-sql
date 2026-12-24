// The assistant's git tools (issue #63), for the instance's git folder: the one the Source
// control panel shows.
//
// Reads (status, log, diff, a file at a commit, fetch) run on the git worker straight away;
// SQLClient.Data/AssistantGit.cpp has them. Anything that changes the repository (commit, push,
// pull, create or switch a branch) waits for the user to approve a dialog that says exactly
// what will happen. It then goes through the same git:: calls as the panel's buttons, and the
// panel is refreshed the same way. Declining is an answer, not an error: Claude is told the
// user said no, and the system prompt tells it not to try again unasked.
//
// What is deliberately missing: force-push, reset, rebase, merge, deleting a branch. Each of
// those can lose work, and the cost of asking the user to do them in their own git is small.
//
// Every answer arrives later, through AnswerTool, never before RunAssistantGitTool returns: the
// caller adds the call to the pending list after asking for it.

#include <algorithm>
#include <filesystem>

#include "App.h"
#include "AssistantGit.h"
#include "FileLog.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace assistant = sqc::assistant;
namespace git = sqc::git;

namespace {

std::string Arg(const assistant::ToolCall& call, const char* name) {
    const sqc::json::Value* v = call.input.Find(name);
    return v && v->IsString() ? v->AsString() : std::string();
}

std::string Plural(size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

}  // namespace

void App::RunAssistantGitTool(uint64_t id, const assistant::ToolCall& call, assistant::Access access) {
    // The answer finds the workspace that asked, even if another is on screen by then.
    Workspace* owner = ws_;
    auto answer = [this, owner, id](std::string message, std::string summary, bool error) {
        for (auto& w : workspaces)
            if (w.get() == owner) {
                WorkspaceScope scope(*this, *w);
                AnswerTool(id, message, summary, error);
                return;
            }
    };
    auto answerLater = [this, answer](std::string message, std::string summary, bool error) {
        Defer([answer, message, summary, error] { answer(message, summary, error); });
    };

    std::string why;
    if (!git.Ready()) {
        answerLater("This connection's instance has no usable git folder. The user sets one on the Connections page's Instances tab or in the "
                    "Source control panel.",
                    "Skipped " + call.name + ": no git folder", true);
        return;
    }
    if (!assistant::ValidateToolInput(call, access, why, true)) {
        answerLater(why, "Refused " + call.name + ": " + why, true);
        return;
    }

    if (call.name == "git_compare_database") {
        StartAssistantCompare(id, call, answer);  // needs the database too (issue #67)
        return;
    }
    if (assistant::GroupOf(call.name) == assistant::ToolGroup::GitRead) {
        const std::wstring folder = git.folder;
        const uint64_t generation = git.generation;
        const bool fetch = call.name == "git_fetch";
        RunGit(L"", [this, folder, generation, call, access, answer, fetch]() -> std::function<void()> {
            sqc::ToolOutcome o = sqc::RunGitReadTool(folder, call, access);
            if (!fetch) return [answer, o] { answer(o.content, o.summary, o.error); };
            // A fetch moves what the panel shows (ahead/behind): refresh it like the panel's own.
            GitSnapshot s = TakeGitSnapshot(folder);
            return [this, answer, o, s, generation] {
                ApplyGit(generation, s, nullptr, L"", false);
                answer(o.content, o.summary, o.error);
            };
        });
        return;
    }

    // Changes: the folder is read again first. The panel's view of it is only as fresh as its
    // last refresh, and a file changed outside the app since then would be missing from the
    // commit, or make it "nothing to commit" while git_status says otherwise. The screen test
    // found exactly that.
    const std::wstring folder = git.folder;
    const uint64_t generation = git.generation;
    RunGit(L"", [this, folder, generation, owner, id, call, answer]() -> std::function<void()> {
        GitSnapshot s = TakeGitSnapshot(folder);
        return [this, generation, owner, id, call, answer, s] {
            ApplyGit(generation, s, nullptr, L"", false);
            for (auto& w : workspaces) {
                if (w.get() != owner) continue;
                WorkspaceScope scope(*this, *w);
                if (!ToolWaiting(id)) return;
                // One approval at a time. A second dialog would replace the first, and whatever
                // waited on the first would never be answered.
                if (dialog_.open)
                    answer("Another dialog is waiting for the user. Ask for one git change at a time.",
                           "Skipped " + call.name + ": a dialog is open", true);
                else if (!git.busy.empty())
                    answer("The Source control panel is busy (" + Narrow(git.busy) + "). Try again when it has finished.",
                           "Skipped " + call.name + ": source control is busy", true);
                else if (!git.Ready())
                    answer("The git folder isn't usable: " + Narrow(git.info.error), "Skipped " + call.name, true);
                else
                    ConfirmAssistantGitWrite(id, call, answer);
                return;
            }
        };
    });
}

void App::ConfirmAssistantGitWrite(uint64_t id, const assistant::ToolCall& call, std::function<void(std::string, std::string, bool)> answer) {
    const std::string& name = call.name;
    const int pi = FindProfile(current.id);
    const bool production = (pi >= 0 ? profiles[pi] : current).environment == sqc::Environment::Production;
    const std::wstring branch = git.BranchLabel();
    const std::wstring folder = git.folder, top = git.info.topLevel;

    auto declined = [answer, name] {
        answer("The user declined. Nothing was changed. Do not try this again unless the user asks.", "Declined " + name, false);
    };
    // Runs the approved operation, unless the question was given up meanwhile (the turn was
    // stopped, the tab closed): an approval that arrives too late does nothing.
    auto run = [this, id, answer](std::wstring busy, std::function<std::pair<git::Result, std::string>()> work, std::wstring okText,
                                  bool reloadTabs, std::string summary) {
        if (!ToolWaiting(id)) return;
        const std::wstring folder = git.folder;
        const uint64_t generation = git.generation;
        RunGit(std::move(busy), [this, folder, generation, work, okText, reloadTabs, summary, answer]() -> std::function<void()> {
            auto [r, said] = work();
            GitSnapshot s = TakeGitSnapshot(folder);
            return [this, generation, r, said, s, okText, reloadTabs, summary, answer] {
                ApplyGit(generation, s, &r, okText, reloadTabs);
                if (r.Ok())
                    answer(said.empty() ? Narrow(okText) : said, summary, false);
                else
                    answer(Narrow(r.Message()), summary + " failed", true);
            };
        });
    };
    const std::wstring where = production ? L" This is a Production connection." : L"";
    // Issue #64: the user may let Claude go ahead without the dialog, for local changes only
    // (commit, branches) or for everything. Never on Production. The operation still shows in
    // the chat as a line, with exactly what was done.
    const int level = settings.assistantGitApproval;
    const bool local = name == "git_commit" || name == "git_create_branch" || name == "git_switch_branch";
    const bool skip = !production && (level >= 2 || (level == 1 && local));

    if (name == "git_commit") {
        const std::wstring message(sqc::TrimView(Widen(Arg(call, "message"))));
        // Claude names files relative to the git folder; the commit wants the changes' own
        // paths. Only changed files can be named, so nothing outside the folder can be.
        std::vector<std::wstring> paths;
        std::string list;
        const auto wanted = assistant::SplitPaths(Arg(call, "paths"));
        for (const auto& c : git.changes) {
            const std::string rel = sqc::FolderRelative(c, git.info.prefix);
            const bool take = wanted.empty() || std::any_of(wanted.begin(), wanted.end(), [&](std::string w) {
                                                    std::string error;
                                                    return assistant::CheckRepoPath(w, error) && _stricmp(w.c_str(), rel.c_str()) == 0;
                                                });
            if (!take) continue;
            paths.push_back(c.path);
            list += "  " + Narrow(c.Describe()) + "  " + rel + "\n";
        }
        for (std::string w : wanted) {
            std::string error;
            assistant::CheckRepoPath(w, error);
            const bool found = std::any_of(git.changes.begin(), git.changes.end(),
                                           [&](const git::Change& c) { return _stricmp(sqc::FolderRelative(c, git.info.prefix).c_str(), w.c_str()) == 0; });
            if (!found) {
                Defer([answer, w] {
                    answer("\"" + w + "\" is not a changed file. git_status lists the files that can be committed.", "Commit refused", true);
                });
                return;
            }
        }
        if (paths.empty()) {
            Defer([answer] { answer("There is nothing to commit: the folder matches the last commit.", "Nothing to commit", true); });
            return;
        }
        int unsaved = 0;
        for (const auto& d : docs)
            if (d->Dirty() && !d->path.empty())
                for (const auto& p : paths)
                    if (_wcsicmp((top + L"\\" + p).c_str(), d->path.c_str()) == 0) ++unsaved;
        std::wstring body = message + L"\n\n" + std::to_wstring(paths.size()) + (paths.size() == 1 ? L" file on " : L" files on ") +
                            branch + L":\n" + Widen(list);
        if (unsaved > 0)
            body += L"\n" + std::to_wstring(unsaved) + (unsaved == 1 ? L" tab has" : L" tabs have") +
                    L" unsaved edits: the commit takes the files as they are on disk.";
        if (production) body += L"\nThis is a Production connection.";
        const size_t n = paths.size();
        auto approve = [run, top, message, paths, n] {
                    run(L"Committing\u2026",
                        [top, message, paths]() -> std::pair<git::Result, std::string> {
                            git::Result r = git::Commit(top, message, paths);
                            std::string said;
                            if (r.Ok()) {
                                const git::Result head = git::Run(top, {L"rev-parse", L"--short", L"HEAD"});
                                said = "Committed " + Plural(paths.size(), "file", "files") + " as " + Narrow(std::wstring(sqc::TrimView(Widen(head.out)))) + ".";
                            }
                            return {r, said};
                        },
                        L"Committed " + std::to_wstring(n) + (n == 1 ? L" file." : L" files."), false, "Committed " + Plural(n, "file", "files"));
        };
        // Unsaved edits ask even so: the commit would take the files as they are on disk, which
        // is not what the user is looking at.
        if (skip && unsaved == 0) {
            approve();
            return;
        }
        Confirm(std::wstring(AssistantName()) + L" asks to commit", body, L"Commit", false, approve,
                L"Edit first",
                // Into the panel's commit box, with just these files ticked, for the user to
                // finish. The message must survive there: it is the reason for this button.
                [this, id, answer, message, paths] {
                    if (!ToolWaiting(id)) return;
                    git.commitMessage = message;
                    git.commitState.caret = git.commitState.anchor = git.commitMessage.size();
                    git.excluded.clear();
                    for (const auto& c : git.changes)
                        if (std::find(paths.begin(), paths.end(), c.path) == paths.end()) git.excluded.push_back(c.path);
                    ShowSourceControl();
                    answer("The user took the message to the Source control panel to edit it and commit themselves. Nothing is "
                           "committed yet.",
                           "Commit handed to the Source control panel", false);
                });
        dialog_.monospace = true;  // the message and the file list, as they will be committed
        dialog_.tertiary = L"Cancel";
        dialog_.onTertiary = declined;
        return;
    }

    if (name == "git_push") {
        const bool publish = git.info.upstream.empty();
        const std::wstring body =
            publish ? std::wstring(AssistantName()) + L" asks to publish " + branch + L" to origin. It tracks no remote branch yet." + where
                    : std::wstring(AssistantName()) + L" asks to push " + branch + L" to " + git.info.upstream + L": " + std::to_wstring(git.info.ahead) +
                          (git.info.ahead == 1 ? L" commit." : L" commits.") + where;
        auto approve = [run, folder, publish] {
                    run(L"Pushing\u2026", [folder, publish]() -> std::pair<git::Result, std::string> { return {git::Push(folder, publish), ""}; },
                        publish ? L"Published the branch to origin." : L"Pushed.", false, publish ? "Published the branch" : "Pushed");
        };
        if (skip) {
            approve();
            return;
        }
        Confirm(publish ? L"Publish the branch?" : L"Push?", body, publish ? L"Publish" : L"Push", false, approve, L"Cancel", declined);
        return;
    }

    if (name == "git_pull") {
        const std::wstring body = git.info.upstream.empty()
                                      ? std::wstring(AssistantName()) + L" asks to pull " + branch + L", which tracks no remote branch, so this will fail." + where
                                      : std::wstring(AssistantName()) + L" asks to pull " + branch + L" from " + git.info.upstream +
                                            L", fast-forward only. Open tabs of changed files are reloaded." + where;
        auto approve = [run, folder] {
                    run(L"Pulling\u2026", [folder]() -> std::pair<git::Result, std::string> { return {git::Pull(folder), ""}; },
                        L"Up to date with the remote.", true, "Pulled");
        };
        if (skip) {
            approve();
            return;
        }
        Confirm(L"Pull?", body, L"Pull", false, approve, L"Cancel", declined);
        return;
    }

    if (name == "git_create_branch" || name == "git_switch_branch") {
        const std::wstring target(sqc::TrimView(Widen(Arg(call, "name"))));
        const bool create = name == "git_create_branch";
        const bool remote = !create && std::find(git.branches.remote.begin(), git.branches.remote.end(), target) != git.branches.remote.end();
        const std::wstring body = create ? std::wstring(AssistantName()) + L" asks to create the branch " + target + L" from " + branch + L" and switch to it." + where
                                         : std::wstring(AssistantName()) + L" asks to switch from " + branch + L" to " + target +
                                               (remote ? L" (a local branch tracking it is created)" : L"") +
                                               L". Open tabs of files that differ are reloaded." + where;
        auto approve = [run, folder, target, create, remote] {
                    run(create ? L"Creating " + target + L"\u2026" : L"Switching to " + target + L"\u2026",
                        [folder, target, create, remote]() -> std::pair<git::Result, std::string> {
                            return {create ? git::CreateBranch(folder, target) : git::Switch(folder, target, remote), ""};
                        },
                        create ? L"Created " + target + L" and switched to it." : L"On " + target + L".", !create,
                        (create ? "Created branch " : "Switched to ") + Narrow(target));
        };
        if (skip) {
            approve();
            return;
        }
        Confirm(create ? L"Create a branch?" : L"Switch branch?", body, create ? L"Create" : L"Switch", false, approve, L"Cancel", declined);
        return;
    }

    Defer([answer, name] { answer("Unknown git tool: " + name + ".", "Unknown tool", true); });
}

// -------------------------------------------------------------------------------------------
// git_compare_database (issue #67)
//
// Two workers in turn. The session's metadata connection exports the schema into a temporary
// folder, exactly as the Database export page does (the git folder is lookIn, so each object's
// file comes out under the name and extension the folder already uses). Then the git worker
// compares that with the branch. The export is one schema at most: Oracle's "all schemas"
// would be every system schema too, and a tool call that takes minutes helps nobody.

void App::StartAssistantCompare(uint64_t id, const assistant::ToolCall& call, std::function<void(std::string, std::string, bool)> answer) {
    auto answerLater = [this, answer](std::string message, std::string summary, bool error) {
        Defer([answer, message, summary, error] { answer(message, summary, error); });
    };
    if (!Connected() || !session_) {
        answerLater("The connection isn't open, so the database can't be read.", "Couldn't compare with git: not connected", true);
        return;
    }
    AssistantCompare c;
    c.tool = id;
    c.schema = Widen(Arg(call, "schema"));
    if (c.schema.empty()) c.schema = schemaName;
    c.object = Widen(Arg(call, "object"));
    c.answer = std::move(answer);
    if (c.schema.empty()) {
        answerLater("The connection has no default schema: name one, as list_schemas gives it.",
                    "Couldn't compare with git: no schema", true);
        return;
    }
    std::wstring error;
    c.folder = NewExportFolder(error);
    if (c.folder.empty()) {
        answerLater(Narrow(error), "Couldn't compare with git", true);
        return;
    }
    const uint64_t request = nextSourceRequest_++;
    FileLog::Write(L"Assistant: comparing %s%s%s with git, exporting into %s", c.schema.c_str(), c.object.empty() ? L"" : L".",
                   c.object.c_str(), c.folder.c_str());
    const std::wstring folder = c.folder;
    const std::string schema = Narrow(c.schema);
    assistantCompares.emplace(request, std::move(c));
    session_->ExportCode(request, {schema}, folder, CodeExtensions(), std::make_shared<std::atomic<bool>>(false), git.folder);
}

bool App::OnAssistantCompareEvent(const sqc::SessionEvent& e) {
    const auto it = assistantCompares.find(e.run);
    if (it == assistantCompares.end()) return false;
    if (e.type == sqc::SessionEvent::Type::ExportProgress) return true;
    AssistantCompare c = std::move(it->second);
    assistantCompares.erase(it);
    auto removeFolder = [folder = c.folder] {
        std::error_code ec;
        std::filesystem::remove_all(folder, ec);
    };
    if (!ToolWaiting(c.tool)) {  // the turn was stopped meanwhile
        removeFolder();
        return true;
    }
    if (e.error || e.cancelled) {
        removeFolder();
        c.answer("The database's code couldn't be read: " + (e.message.empty() ? std::string("the export stopped") : e.message),
                 "Couldn't compare with git", true);
        return true;
    }
    if (!git.Ready()) {
        removeFolder();
        c.answer("The git folder isn't usable any more.", "Couldn't compare with git", true);
        return true;
    }
    sqc::CodeComparison in;
    in.folder = git.folder;
    in.exported = c.folder;
    in.schema = c.schema;
    in.object = c.object;
    in.engine = current.engine;
    in.dialect = CurrentDialect();
    in.extensions = CodeExtensions();
    in.failed = e.names;
    RunGit(L"", [in, answer = c.answer, removeFolder]() -> std::function<void()> {
        const sqc::ToolOutcome o = sqc::CompareCodeWithGit(in);
        removeFolder();
        return [answer, o] { answer(o.content, o.summary, o.error); };
    });
    return true;
}
