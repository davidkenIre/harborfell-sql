// Change-request scripts (issue #71): how the assistant changes an Oracle database whose
// instance has a git folder.
//
// The user's rule is that a database changes only through scripts kept in git, so that what
// ran on Test is exactly what their DevOps runner later runs on Production with SQL*Plus. So
// on such a connection run_statement is not offered at all; instead:
//
//   set_change_request {id}      the change request the work belongs to (_Scripts\<Year>\<id>)
//   write_object_file            a code object's whole CREATE OR REPLACE, into its object file
//   write_step                   NN_<SCHEMA>_DDL.sql / NN_<SCHEMA>_DML.sql in that folder; code is
//                                never in a step, only "@@../../../ACME/function/X.fnc"
//   run_step {file}              the step run here, read exactly as SQL*Plus reads it (Core's
//                                ChangeScripts), with the chat's mode deciding whether it asks
//
// Writing files doesn't ask: nothing has changed in the database, and every write shows in the
// Source control page, where the user can look at it, revert it or commit it. What protects
// the user's own work is that a file they changed and haven't committed is never overwritten,
// nor one open with unsaved edits. Running a step goes through the same ApprovalReason as
// run_statement (AssistantWrites.cpp), over every statement the step runs, includes and all.
//
// Considered and rejected: letting run_step take SQL text and writing the file as it runs.
// Then the file and what ran could differ by the time the user looked, and the point of the
// design is that they can't.
//
// SQL Server (issue #124): the same tools, with sqlcmd as the runner - steps are GO-separated
// batches, code is included with ':r "schema/procedure/x.sql"' relative to the instance root,
// object files are CREATE OR ALTER with the schema in the name, every step opens with SET
// ANSI_NULLS / QUOTED_IDENTIFIER ON, and a DML step is one transaction. ChangeScripts.h says why.

#include <algorithm>
#include <ctime>
#include <cwctype>
#include <filesystem>

#include "App.h"
#include "AssistantGit.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace assistant = sqc::assistant;
namespace code = sqc::code;
namespace scripts = sqc::scripts;
namespace fs = std::filesystem;

namespace {

constexpr size_t kStepResultChars = 16000;

std::wstring Arg(const assistant::ToolCall& call, const char* name) { return Widen(call.input.Get(name).AsString()); }

bool KindFromName(const std::wstring& type, code::Kind& kind, std::wstring& header) {
    static const struct {
        const wchar_t* name;
        code::Kind kind;
        const wchar_t* header;
    } kinds[] = {
        {L"view", code::Kind::View, L"VIEW"},
        {L"procedure", code::Kind::Procedure, L"PROCEDURE"},
        {L"function", code::Kind::Function, L"FUNCTION"},
        {L"trigger", code::Kind::Trigger, L"TRIGGER"},
        {L"package_spec", code::Kind::PackageSpec, L"PACKAGE"},
        {L"package", code::Kind::PackageSpec, L"PACKAGE"},
        {L"package_body", code::Kind::PackageBody, L"PACKAGE BODY"},
        {L"type_spec", code::Kind::TypeSpec, L"TYPE"},
        {L"type", code::Kind::TypeSpec, L"TYPE"},
        {L"type_body", code::Kind::TypeBody, L"TYPE BODY"},
    };
    std::wstring t = sqc::ToUpperAscii(type);
    for (auto& ch : t)
        if (ch == L' ') ch = L'_';
    for (const auto& k : kinds)
        if (sqc::EqualsNoCase(t, k.name)) {
            kind = k.kind;
            header = k.header;
            return true;
        }
    return false;
}

std::wstring Join(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    return a.back() == L'\\' ? a + b : a + L"\\" + b;
}

std::string OneLine(const std::wstring& sql, size_t max) {
    std::wstring s;
    bool space = false;
    for (wchar_t ch : sql) {
        if (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n') {
            space = !s.empty();
            continue;
        }
        if (space) s += L' ';
        space = false;
        s += ch;
    }
    if (s.size() > max) s = s.substr(0, max - 1) + L"\u2026";
    return Narrow(s);
}

std::wstring WithCrLf(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size() + text.size() / 20);
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n') out += L'\r';
        out += c;
    }
    return out;
}

// The statements of a step's item to classify: a T-SQL batch holds several (issue #124).
std::vector<std::wstring> Pieces(const std::wstring& item, sqc::Dialect dialect) {
    if (dialect != sqc::Dialect::SqlServer) return {item};
    std::vector<std::wstring> out;
    for (const auto& s : sqc::SplitStatements(item, dialect)) out.push_back(item.substr(s.begin, s.end - s.begin));
    return out;
}

// A T-SQL block - DECLARE, IF, WHILE, BEGIN ... END - may hold anything, as a PL/SQL block may.
bool IsBlock(const std::wstring& statement, sqc::Dialect dialect) {
    if (dialect != sqc::Dialect::SqlServer) return sqc::IsPlSqlBlock(statement);
    const std::wstring first = sqc::FirstKeyword(statement);
    if (sqc::EqualsNoCase(first, L"BEGIN")) return sqc::Classify(statement) != sqc::StatementKind::Transaction;
    // EXEC too, as SQL*Plus's EXEC is a block: a procedure call may be either kind of change.
    for (const wchar_t* w : {L"DECLARE", L"IF", L"WHILE", L"EXEC", L"EXECUTE"})
        if (sqc::EqualsNoCase(first, w)) return true;
    return false;
}

bool IsSchemaLine(const std::wstring& statement) {
    const std::wstring u = sqc::ToUpperAscii(statement);
    return sqc::Classify(statement) == sqc::StatementKind::Session && u.find(L"CURRENT_SCHEMA") != std::wstring::npos;
}

int CurrentYear() {
    const std::time_t now = std::time(nullptr);
    std::tm t{};
    localtime_s(&t, &now);
    return t.tm_year + 1900;
}

// The change request's folder if it exists, in whichever year it was started; empty if none.
std::wstring FindChangeRequestFolder(const std::wstring& root, const std::wstring& id) {
    std::error_code ec;
    const fs::path base = fs::path(Join(root, scripts::kFolder));
    if (!fs::is_directory(base, ec)) return {};
    for (const auto& year : fs::directory_iterator(base, ec))
        if (year.is_directory(ec) && fs::is_directory(year.path() / id, ec))
            return scripts::ChangeRequestFolder(_wtoi(year.path().filename().c_str()), id);
    return {};
}

// The step files in a change request's folder, by name (so in the order they run).
std::vector<std::wstring> StepFiles(const std::wstring& root, const std::wstring& folder) {
    std::vector<std::wstring> out;
    std::error_code ec;
    const fs::path dir = fs::path(Join(root, folder));
    if (!fs::is_directory(dir, ec)) return out;
    for (const auto& f : fs::directory_iterator(dir, ec)) {
        int n = 0;
        std::wstring schema;
        scripts::StepKind kind;
        const std::wstring name = f.path().filename().wstring();
        if (f.is_regular_file(ec) && scripts::ParseStepFileName(name, n, schema, kind)) out.push_back(name);
    }
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return out;
}

// Every change request under _Scripts, newest year first, then by ID.
struct ChangeRequestEntry {
    int year = 0;
    std::wstring id;
};
std::vector<ChangeRequestEntry> ListChangeRequests(const std::wstring& root) {
    std::vector<ChangeRequestEntry> out;
    std::error_code ec;
    const fs::path base = fs::path(Join(root, scripts::kFolder));
    if (!fs::is_directory(base, ec)) return out;
    for (const auto& year : fs::directory_iterator(base, ec)) {
        const int y = _wtoi(year.path().filename().c_str());
        if (!year.is_directory(ec) || y <= 0) continue;
        for (const auto& cr : fs::directory_iterator(year.path(), ec)) {
            std::string why;
            const std::wstring id = cr.path().filename().wstring();
            if (cr.is_directory(ec) && scripts::CheckChangeRequestId(id, why)) out.push_back({y, id});
        }
    }
    std::sort(out.begin(), out.end(), [](const ChangeRequestEntry& a, const ChangeRequestEntry& b) {
        return a.year != b.year ? a.year > b.year : _wcsicmp(a.id.c_str(), b.id.c_str()) < 0;
    });
    return out;
}

}  // namespace

bool App::ActivateChangeRequest(const std::wstring& id) {
    std::wstring folder = FindChangeRequestFolder(git.folder, id);
    const bool resumed = !folder.empty();
    if (!resumed) folder = scripts::ChangeRequestFolder(CurrentYear(), id);
    if (!sqc::EqualsNoCase(changeRequest.id, id)) changeRequest.written.clear();
    changeRequest.id = id;
    changeRequest.folder = folder;
    Invalidate();
    return resumed;
}

std::string App::DescribeChangeRequest(bool resumed) const {
    std::wstring fwd = changeRequest.folder;
    std::replace(fwd.begin(), fwd.end(), L'\\', L'/');
    if (!resumed) return "Started change request " + Narrow(changeRequest.id) + ": its steps go in " + Narrow(fwd) + ".";
    std::string steps;
    for (const auto& f : StepFiles(git.folder, changeRequest.folder)) steps += "\n  " + Narrow(f);
    return "Resumed change request " + Narrow(changeRequest.id) + " in " + Narrow(fwd) + "." +
           (steps.empty() ? " It has no steps yet." : " Its steps:" + steps);
}

void App::ShowChangeRequestMenu(const Rect& anchor) {
    // Issue #72: the change request's files a click away. Its steps in the order they run, then
    // the object files they include (read from the steps, so it holds after a restart), then the
    // other change requests in the folder, to make one the active one.
    if (!git.Ready()) return;
    const std::wstring root = git.folder;
    std::vector<MenuItem> items;
    auto open = [this](const std::wstring& rel) { return [this, rel] { OpenRepoFile(git.info.prefix + rel); }; };
    if (!changeRequest.id.empty()) {
        const auto steps = StepFiles(root, changeRequest.folder);
        std::vector<std::wstring> objects;
        for (const auto& step : steps) {
            const std::wstring rel = changeRequest.folder + L"\\" + step;
            items.push_back({step, L"step", false, true, open(rel)});
            std::wstring text, error;
            std::vector<scripts::Item> parsed;
            std::string why;
            if (!shell::ReadTextFile(Join(root, rel), text, error) || !scripts::ParseScript(text, CurrentDialect(), parsed, why))
                continue;
            for (const auto& it : parsed) {
                std::wstring target;
                // @@ from the step's folder; @ and sqlcmd's :r from the instance root (issue #124).
                if (it.type == scripts::Item::Type::Include &&
                    scripts::ResolveInclude(it.relativeToScript ? changeRequest.folder : std::wstring(), it.text, target) &&
                    std::none_of(objects.begin(), objects.end(), [&](const std::wstring& o) { return sqc::EqualsNoCase(o, target); }))
                    objects.push_back(target);
            }
        }
        if (steps.empty()) items.push_back({L"No steps yet", L"", false, false, nullptr});
        for (const auto& o : objects) {
            std::wstring label = o;
            std::replace(label.begin(), label.end(), L'\\', L'/');
            items.push_back({label, L"code", false, true, open(o)});
        }
        items.push_back({L"Open the folder", L"", false, true, [this, root] {
                             const std::wstring dir = Join(root, changeRequest.folder);
                             std::error_code ec;
                             if (fs::is_directory(fs::path(dir), ec))
                                 shell::Open(hwnd_, dir);
                             else
                                 ShowMessage(L"No folder yet", L"The change request's folder is made when its first step is written.");
                         }});
    }
    const auto all = ListChangeRequests(root);
    if (!all.empty()) {
        if (!items.empty()) items.push_back(MenuItem::Separator());
        size_t shown = 0;
        for (const auto& cr : all) {
            if (++shown > 12) break;
            const bool active = sqc::EqualsNoCase(cr.id, changeRequest.id);
            items.push_back({L"Change request " + cr.id, std::to_wstring(cr.year), active, true,
                             [this, id = cr.id] { ActivateChangeRequest(id); }});
        }
    } else if (items.empty()) {
        items.push_back({L"No change requests yet", L"", false, false, nullptr});
    }
    ShowMenu(std::move(items), &anchor);
}

bool App::ChangeScriptsReady() const {
    // Oracle, run by SQL*Plus, and SQL Server, by sqlcmd (issue #124). MySQL's client reads
    // scripts differently again (DELIMITER, "source"), and nobody has asked for it yet.
    return Connected() && (current.engine == sqc::EngineKind::Oracle || current.engine == sqc::EngineKind::SqlServer) &&
           git.Ready();
}

void App::StartChangeScriptTool(const AssistantWrite& w) {
    const uint64_t id = w.tool;
    const std::string& name = w.call.name;
    auto answer = [this, id](const std::string& message, const std::string& summary, bool error) {
        AnswerTool(id, message, summary, error);
    };
    auto refuse = [&](const std::string& why) { answer(why, "Refused " + name + ": " + why, true); };
    const std::wstring root = git.folder;
    const sqc::Dialect dialect = CurrentDialect();
    const bool tsql = dialect == sqc::Dialect::SqlServer;
    // Oracle's schema names are upper case; SQL Server's are as the server has them.
    auto schemaArg = [&] { return tsql ? Arg(w.call, "schema") : sqc::ToUpperAscii(Arg(w.call, "schema")); };

    // Whose a file is: never overwrite what the user changed and hasn't committed, nor a file
    // open with unsaved edits. A file the assistant wrote itself on this connection it may rewrite.
    auto mayWrite = [this](const std::wstring& rel, std::string& why) {
        const std::wstring path = Join(git.folder, rel);
        for (const auto& d : docs)
            if (!d->path.empty() && _wcsicmp(d->path.c_str(), path.c_str()) == 0 && d->Dirty()) {
                why = Narrow(rel) + " is open in a tab with unsaved edits. Ask the user to save or close it first.";
                return false;
            }
        if (changeRequest.written.count(sqc::ToUpperAscii(rel))) return true;
        for (const auto& c : git.changes) {
            std::wstring p = Widen(sqc::FolderRelative(c, git.info.prefix));
            std::replace(p.begin(), p.end(), L'/', L'\\');
            if (sqc::EqualsNoCase(p, rel)) {
                why = Narrow(rel) + " has uncommitted changes the assistant didn't make. Ask the user to commit or revert "
                                    "them first; the app doesn't overwrite their work.";
                return false;
            }
        }
        return true;
    };
    auto write = [this, &root](const std::wstring& rel, const std::wstring& text, std::string& why) {
        const std::wstring path = Join(root, rel);
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        std::wstring error;
        if (!shell::WriteTextFile(path, WithCrLf(text), error)) {
            why = "Couldn't write " + Narrow(rel) + ": " + Narrow(error);
            return false;
        }
        changeRequest.written.insert(sqc::ToUpperAscii(rel));
        FileLog::Write(L"%s: the assistant wrote %s", current.name.c_str(), rel.c_str());
        return true;
    };
    auto afterWrite = [this] {
        ReloadCodeTabs();  // an open, unmodified tab of the file shows the new text
        RefreshGit(false);
    };

    if (name == "set_change_request") {
        const std::wstring cr = Arg(w.call, "id");
        std::string why;
        if (!scripts::CheckChangeRequestId(cr, why)) return refuse(why);
        // Answered once the branch question (issue #72) is settled, so that every file the
        // following calls write lands on the branch the user chose.
        auto finish = [this, id, cr](const std::string& branchNote) {
            assistantAsking = false;
            if (ToolWaiting(id)) {
                const bool resumed = ActivateChangeRequest(cr);
                AnswerTool(id, DescribeChangeRequest(resumed) + branchNote,
                           (resumed ? "Resumed change request " : "Change request ") + Narrow(cr), false);
            }
            NextAssistantWrite();
        };
        const std::wstring branch = scripts::BranchName(cr);
        const std::wstring here = git.BranchLabel();
        const bool onIt = sqc::EqualsNoCase(git.info.branch, branch);
        const bool declined = changeRequest.branchDeclined.count(sqc::ToUpperAscii(cr)) > 0;
        if (onIt || declined || !git.busy.empty()) {
            finish(onIt ? "\nThe work is on its branch, " + Narrow(branch) + "." : "");
            return;
        }
        // A branch per change request (issue #72): offered, never imposed. The user's runner
        // deploys from whatever they merge, so the branch is their choice, and once declined
        // it isn't asked again for that change request on this connection.
        const bool local = std::any_of(git.branches.local.begin(), git.branches.local.end(),
                                       [&](const std::wstring& b) { return sqc::EqualsNoCase(b, branch); });
        const std::wstring remoteName = L"origin/" + branch;
        const bool remote = !local && std::any_of(git.branches.remote.begin(), git.branches.remote.end(),
                                                  [&](const std::wstring& b) { return sqc::EqualsNoCase(b, remoteName); });
        const bool exists = local || remote;
        auto go = [this, branch, exists, remote, remoteName, finish] {
            if (!git.Ready() || !git.busy.empty()) {
                finish("\nThe branch wasn't changed: git was busy. The work stays on " + Narrow(git.BranchLabel()) + ".");
                return;
            }
            const std::wstring folder = git.folder;
            const uint64_t generation = git.generation;
            RunGit(exists ? L"Switching to " + branch + L"\u2026" : L"Creating " + branch + L"\u2026",
                   [this, folder, generation, branch, exists, remote, remoteName, finish]() -> std::function<void()> {
                       const sqc::git::Result r = exists ? sqc::git::Switch(folder, remote ? remoteName : branch, remote)
                                                    : sqc::git::CreateBranch(folder, branch);
                       GitSnapshot s = TakeGitSnapshot(folder);
                       return [this, generation, r, s, branch, exists, finish] {
                           ApplyGit(generation, s, &r, exists ? L"On " + branch + L"." : L"Created " + branch + L" and switched to it.",
                                    true);
                           finish(r.Ok() ? "\nThe work is on its own branch, " + Narrow(branch) +
                                               (exists ? " (switched to it)." : " (created from where HEAD was).")
                                         : "\nSwitching to " + Narrow(branch) + " failed, so the work stays on " +
                                               Narrow(git.BranchLabel()) + ": " + Narrow(r.Message()));
                       };
                   });
        };
        auto stay = [this, cr, here, finish] {
            changeRequest.branchDeclined.insert(sqc::ToUpperAscii(cr));
            finish("\nThe user chose to keep working on " + Narrow(here) + ".");
        };
        assistantAsking = true;
        Confirm(L"Change request " + cr,
                exists ? L"Switch to its branch, " + branch + L"? Open tabs of files that differ are reloaded; uncommitted "
                                                            L"changes come along."
                       : L"Start it on a branch of its own, " + branch + L", made from " + here +
                             L"? Uncommitted changes come along.",
                exists ? L"Switch to " + branch : L"Create " + branch, false, go, L"Stay on " + here, stay);
        return;
    }

    if (name == "write_object_file") {
        code::Kind kind;
        std::wstring headerKind;
        if (!KindFromName(Arg(w.call, "type"), kind, headerKind) || (tsql && !code::EngineHas(current.engine, kind)))
            return refuse("Unknown type \"" + w.call.input.Get("type").AsString() +
                          (tsql ? "\": use view, procedure, function or trigger."
                                : "\": use view, procedure, function, trigger, package_spec, package_body, type_spec or type_body."));
        const std::wstring schema = schemaArg();
        const std::wstring object = Arg(w.call, "name");
        const std::wstring text = Arg(w.call, "code");
        if (schema.find_first_of(L"\\/:.\"") != std::wstring::npos) return refuse("The schema is a plain name, like SALES.");
        const code::Header h = code::ParseHeader(text, dialect);
        if (!h.found) return refuse(tsql ? "The code must be one CREATE OR ALTER statement." : "The code must be one CREATE OR REPLACE statement.");
        if (h.kind != headerKind)
            return refuse("The code creates a " + Narrow(h.kind) + ", not a " + Narrow(headerKind) + ".");
        if (!sqc::EqualsNoCase(h.name, object))
            return refuse("The code creates " + Narrow(h.name) + ", not " + Narrow(object) + ".");
        if (tsql) {
            // T-SQL has no session schema to set, so the file says which (issue #124).
            if (!h.qualified || !sqc::EqualsNoCase(h.schema, schema))
                return refuse("Name the object with its schema, " + Narrow(schema) + "." + Narrow(h.name) +
                              ": SQL Server has no session schema for the step to set, so the file says where it goes.");
            if (!h.orReplace) return refuse("Use CREATE OR ALTER, so the step can be run again.");
        } else {
            if (h.qualified)
                return refuse("Leave the name unqualified (no schema prefix): the step's ALTER SESSION SET CURRENT_SCHEMA "
                              "decides the schema, so the same file deploys anywhere.");
            if (!h.orReplace) return refuse("Use CREATE OR REPLACE, so the step can be run again.");
        }
        // The file the object already has, if any, else a new one with the first extension.
        const code::Extensions extensions = CodeExtensions();
        if (extensions[kind].empty()) return refuse("No file extension is set for this kind of object.");
        std::wstring rel;
        std::error_code ec;
        for (const auto& c : code::CandidatePaths(schema, kind, h.name, extensions[kind]))
            if (fs::exists(fs::path(Join(root, c)), ec)) {
                rel = c;
                break;
            }
        if (rel.empty()) rel = code::RelativePath(schema, kind, h.name, extensions[kind].front());
        std::string why;
        if (!mayWrite(rel, why) || !write(rel, scripts::ObjectFileText(text, kind, dialect), why)) return refuse(why);
        afterWrite();
        std::wstring fwd = rel;
        std::replace(fwd.begin(), fwd.end(), L'\\', L'/');
        answer("Wrote " + Narrow(fwd) + ". The database hasn't changed. In a DDL step, run it with:\n" +
                   Narrow(scripts::IncludeLine(rel, dialect)),
               "Wrote " + Narrow(fwd), false);
        return;
    }

    if (changeRequest.id.empty())
        return refuse("No change request is active. Ask the user for its ID, then call set_change_request.");

    if (name == "write_step") {
        const std::wstring numberText = Arg(w.call, "number");
        const int number = _wtoi(numberText.c_str());
        if (number < 1 || number > 99) return refuse("The step number is 1 to 99.");
        const std::wstring schema = schemaArg();
        if (schema.empty() || schema.find_first_of(L"\\/:.\" ") != std::wstring::npos) return refuse("The schema is a plain name, like SALES.");
        const std::wstring kindText = sqc::ToUpperAscii(Arg(w.call, "kind"));
        if (kindText != L"DDL" && kindText != L"DML") return refuse("The kind is DDL or DML.");
        const scripts::StepKind kind = kindText == L"DDL" ? scripts::StepKind::Ddl : scripts::StepKind::Dml;
        std::wstring content;
        for (wchar_t c : Arg(w.call, "content"))
            if (c != L'\r') content += c;
        while (!content.empty() && (content.back() == L'\n' || content.back() == L' ')) content.pop_back();

        std::vector<scripts::Item> items;
        std::string why;
        if (!scripts::ParseScript(content, dialect, items, why))
            return refuse(std::string("The step isn't valid as ") + (tsql ? "sqlcmd" : "SQL*Plus") + " reads it: " + why);
        bool transaction = false;  // the step handles its own transaction (T-SQL)
        const scripts::Item* firstStatement = nullptr;
        const scripts::Item* lastStatement = nullptr;
        for (const auto& it : items) {
            const std::string at = "Line " + std::to_string(it.line) + ": ";
            if (it.type == scripts::Item::Type::Exit) return refuse(at + "leave EXIT out; the runner ends the script.");
            if (it.type == scripts::Item::Type::Include) {
                std::wstring target;
                if (!scripts::ResolveInclude(it.relativeToScript ? changeRequest.folder : std::wstring(), it.text, target))
                    return refuse(at + Narrow(it.text) + " is outside the instance folder.");
                if (!code::ParsePath(target, current.engine, CodeExtensions()))
                    return refuse(at + "a step includes only object files (from write_object_file), not " + Narrow(it.text) + ".");
                std::error_code ec;
                if (!fs::exists(fs::path(Join(root, target)), ec))
                    return refuse(at + Narrow(it.text) + " doesn't exist. Write it with write_object_file first.");
                if (kind == scripts::StepKind::Dml) return refuse(at + "code belongs in a DDL step.");
                continue;
            }
            if (it.type != scripts::Item::Type::Statement) continue;
            if (!firstStatement) firstStatement = &it;
            lastStatement = &it;
            // A T-SQL batch holds several statements: each is checked (issue #124).
            for (const std::wstring& piece : Pieces(it.text, dialect)) {
                const code::Header h = code::ParseHeader(piece, dialect);
                std::wstring ignore;
                code::Kind codeKind;
                std::wstring lower = h.kind;
                for (auto& ch : lower) ch = ch == L' ' ? L'_' : static_cast<wchar_t>(std::towlower(ch));
                if (h.found && (KindFromName(lower, codeKind, ignore) || lower == L"package" || lower == L"type"))
                    return refuse(at + "code (" + Narrow(h.kind) + " " + Narrow(h.name) +
                                  ") never goes in a step. Write it with write_object_file and run it here with its " +
                                  (tsql ? ":r" : "@@") + " line.");
                const sqc::StatementKind k = sqc::Classify(piece);
                const bool block = IsBlock(piece, dialect);
                if (tsql && sqc::EqualsNoCase(sqc::FirstKeyword(piece), L"USE"))
                    return refuse(at + "leave USE out: the database is the one the runner connects to.");
                transaction = transaction || k == sqc::StatementKind::Transaction;
                if (kind == scripts::StepKind::Ddl && (k == sqc::StatementKind::Dml || k == sqc::StatementKind::Query) && !block)
                    return refuse(at + "data changes go in a DML step, not a DDL step.");
                if (kind == scripts::StepKind::Ddl && k == sqc::StatementKind::Transaction)
                    return refuse(at + (tsql ? std::string("a DDL step doesn't begin, commit or roll back a transaction.")
                                             : std::string("a DDL step doesn't commit or roll back: DDL commits by itself.")));
                if (kind == scripts::StepKind::Dml && k == sqc::StatementKind::Ddl)
                    return refuse(at + "structure changes go in a DDL step, not a DML step.");
            }
        }
        if (!firstStatement && kind == scripts::StepKind::Dml) return refuse("The step has no statements.");
        std::wstring text;
        if (tsql) {
            text = scripts::SqlServerStep(content, kind, transaction);  // issue #124
        } else {
            if (!firstStatement || !IsSchemaLine(firstStatement->text)) text = scripts::SchemaLine(schema) + L"\n\n";
            text += content + L"\n";
            if (kind == scripts::StepKind::Dml && !(lastStatement && sqc::EqualsNoCase(sqc::FirstKeyword(lastStatement->text), L"COMMIT")))
                text += L"\nCOMMIT;\n";
        }

        const std::wstring file = scripts::StepFileName(number, schema, kind);
        // Another step with the same number would leave the order to chance.
        std::error_code ec;
        const fs::path folderPath = fs::path(Join(root, changeRequest.folder));
        if (fs::is_directory(folderPath, ec))
            for (const auto& f : fs::directory_iterator(folderPath, ec)) {
                int n = 0;
                std::wstring s;
                scripts::StepKind k;
                const std::wstring other = f.path().filename().wstring();
                if (scripts::ParseStepFileName(other, n, s, k) && n == number && !sqc::EqualsNoCase(other, file))
                    return refuse("Step " + std::to_string(number) + " is already " + Narrow(other) +
                                  ". Rewrite that file, or use another number.");
            }
        const std::wstring rel = changeRequest.folder + L"\\" + file;
        if (!mayWrite(rel, why) || !write(rel, text, why)) return refuse(why);
        afterWrite();
        std::wstring fwd = rel;
        std::replace(fwd.begin(), fwd.end(), L'\\', L'/');
        answer("Wrote " + Narrow(fwd) + ". The database hasn't changed; run it with run_step. Its text:\n" + Narrow(text),
               "Wrote " + Narrow(fwd), false);
        return;
    }

    // run_step
    const std::wstring file = Arg(w.call, "file");
    int n = 0;
    std::wstring stepSchema;
    scripts::StepKind stepKind;
    if (!scripts::ParseStepFileName(file, n, stepSchema, stepKind))
        return refuse("Name a step file of the change request, like 01_SALES_DDL.sql.");
    const std::wstring rel = changeRequest.folder + L"\\" + file;
    std::vector<scripts::ExpandedStatement> statements;
    std::vector<std::wstring> files;
    std::string why;
    const scripts::Reader reader = [&root](const std::wstring& r, std::wstring& text, std::string& error) {
        std::wstring e;
        if (shell::ReadTextFile(Join(root, r), text, e)) return true;
        error = Narrow(e);
        return false;
    };
    if (!scripts::ExpandScript(rel, reader, statements, files, why, dialect)) return refuse(why);
    std::vector<std::wstring> sql;
    for (const auto& s : statements) sql.push_back(s.sql);
    assistant::StatementCheck check;
    if (!assistant::CheckScript(sql, session_->SqlDialect(), check, why)) return refuse(why);
    if (session_->Busy() || objectAction.runId != 0 || assistantRestoreRun != 0)
        return answer("A statement the user started is still running on this connection. Tell the user, and try again "
                      "once it has finished.",
                      "Skipped run_step: the editor is busy", true);

    const uint64_t workspace = ws_->id;
    auto run = [this, id, statements, rel, workspace] {
        assistantAsking = false;
        if (!ToolWaiting(id)) {
            NextAssistantWrite();
            return;
        }
        if (!Connected() || ws_->id != workspace || session_->Busy() || objectAction.runId != 0) {
            AnswerTool(id, "The connection was busy or had changed by the time the user approved; nothing ran. Try again.",
                       "Not run: the connection was busy", true);
            NextAssistantWrite();
            return;
        }
        assistantRun = {};
        assistantRun.tool = id;
        assistantRun.step = true;
        assistantRun.stepFile = rel;
        assistantRun.script = statements;
        assistantRun.schemaBefore = schemaName;
        std::vector<std::string> sql;
        for (const auto& s : statements) sql.push_back(Narrow(s.sql));
        sqc::RunOptions options;
        options.fetchLimit = 50;
        options.stopOnError = true;  // as WHENEVER SQLERROR EXIT would: nothing runs after a failure
        assistantRun.runId = session_->Run(sql, options);
        FileLog::Write(L"%s: the assistant ran %s (%zu statements)", current.name.c_str(), rel.c_str(), statements.size());
        UpdateTimers();
        Invalidate();
    };
    const std::wstring reason = assistant::ApprovalReason(check, AssistantMode(), false, pendingChanges, autocommit);
    if (reason.empty()) {
        run();
        return;
    }
    std::wstring text, readError;
    shell::ReadTextFile(Join(root, rel), text, readError);
    std::wstring included;
    for (size_t i = 1; i < files.size(); ++i) included += L"\n    " + files[i];
    std::wstring fwd = rel;
    std::replace(fwd.begin(), fwd.end(), L'\\', L'/');
    assistantAsking = true;
    const bool destructive = check.change == assistant::Change::Destructive;
    auto declined = [this, id] {
        assistantAsking = false;
        AnswerTool(id, "The user declined. Nothing ran. Don't try this again unless the user asks.", "Declined run_step", false);
        NextAssistantWrite();
    };
    Confirm(L"Claude asks to run " + file, text, L"Run", destructive, run, L"Open the step",
            [this, id, rel, declined] {
                // Look at it first; nothing runs. The file is in git: they can change it or run it themselves.
                std::wstring top = git.info.prefix + rel;
                OpenRepoFile(top);
                assistantAsking = false;
                if (ToolWaiting(id))
                    AnswerTool(id, "The user opened the step to look at it. It has not run; don't run it again unless they ask.",
                               "Opened the step, not run", false);
                NextAssistantWrite();
            });
    dialog_.monospace = true;
    dialog_.note = reason + L"\n\n" + fwd + L", " + std::to_wstring(statements.size()) +
                   (statements.size() == 1 ? L" statement" : L" statements") +
                   (included.empty() ? L"." : L", including:" + included);
    dialog_.tertiary = L"Decline";
    dialog_.onTertiary = declined;
}

void App::FinishAssistantStep(const sqc::SessionEvent& e) {
    using T = sqc::SessionEvent::Type;
    AssistantRun& r = assistantRun;
    if (e.type == T::StatementFinished) {
        const size_t i = e.statement >= 0 ? static_cast<size_t>(e.statement) : r.finished;
        r.finished = i + 1;
        if (i < r.script.size()) {
            const auto& s = r.script[i];
            std::wstring f = s.file;
            std::replace(f.begin(), f.end(), L'\\', L'/');
            std::string line = (e.error ? "FAILED " : "ok     ") + Narrow(f) + ":" + std::to_string(s.line) + "  " +
                               OneLine(s.sql, 60);
            if (e.error)
                line += "\n" + e.message;
            else if (e.affected >= 0 && !IsSchemaLine(s.sql))
                line += "  (" + std::to_string(e.affected) + (e.affected == 1 ? " row)" : " rows)");
            r.log += line + "\n";
            r.error = r.error || e.error;
            sqc::HistoryEntry h;
            h.when = static_cast<int64_t>(std::time(nullptr));
            h.connection = current.name;
            h.sql = s.sql;
            h.seconds = e.elapsed;
            h.ok = !e.error;
            h.message = Widen(e.message);
            h.rows = e.affected;
            history.Add(h);
            ++historyRevision;
        }
        return;
    }
    if (e.type != T::RunFinished) return;

    pendingChanges = e.pendingChanges;
    pendingLocksOnly = e.locksOnly;
    const AssistantRun done = std::move(assistantRun);
    assistantRun = {};
    std::wstring fwd = done.stepFile;
    std::replace(fwd.begin(), fwd.end(), L'\\', L'/');
    const size_t name = fwd.find_last_of(L'/');
    const std::string file = Narrow(name == std::wstring::npos ? fwd : fwd.substr(name + 1));
    std::string message = done.log;
    if (e.cancelled)
        message += "Cancelled before the step finished. Check what it did before running anything else.\n";
    else if (done.error)
        message += "The step stopped at the failure; " + std::to_string(done.script.size() - done.finished) +
                   " statements after it did not run. Fix the object file or the step, and run the step again.\n";
    else
        message += "The step ran: " + std::to_string(done.script.size()) + " statements.\n";
    if (!e.cancelled && pendingChanges)
        message += "The session's transaction has uncommitted changes; they are not permanent until committed.\n";
    if (message.size() > kStepResultChars) message = message.substr(0, kStepResultChars) + "\n[cut short]";
    const bool failed = e.cancelled || done.error;
    AnswerTool(done.tool, message, (failed ? "Ran " + file + ": failed" : "Ran " + file), failed);

    // The step's ALTER SESSION SET CURRENT_SCHEMA leaves the user's session pointed at the step's
    // schema; put it back, so their next query lands where it did before.
    // Oracle only: a SQL Server step sets no schema (issue #124), and its session's default
    // schema is not the one the user is browsing.
    const std::wstring now = e.schema.empty() ? schemaName : Widen(e.schema);
    if (current.engine != sqc::EngineKind::Oracle) {
    } else if (!done.schemaBefore.empty() && !sqc::EqualsNoCase(now, done.schemaBefore) && session_) {
        sqc::RunOptions options;
        options.stopOnError = true;
        assistantRestoreRun = session_->Run({"ALTER SESSION SET CURRENT_SCHEMA = \"" + Narrow(done.schemaBefore) + "\""}, options);
    } else if (!e.schema.empty()) {
        schemaName = Widen(e.schema);
    }
    RefreshTree();
    Defer([this] { NextAssistantWrite(); });
    Invalidate();
}
