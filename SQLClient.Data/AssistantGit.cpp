#include "AssistantGit.h"

#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>

#include <windows.h>

#include "Text.h"

namespace sqc {

namespace {

using assistant::Access;
using assistant::ToolCall;

std::string Arg(const ToolCall& call, const char* name) {
    const json::Value* v = call.input.Find(name);
    return v && v->IsString() ? v->AsString() : std::string();
}

// The path argument again, made relative (ValidateToolInput checked a copy). "." is the whole
// folder. Without a pathspec, log and diff would cover the whole repository.
std::wstring PathSpec(const ToolCall& call, const char* name) {
    std::string path = Arg(call, name), error;
    if (!assistant::CheckRepoPath(path, error)) path = ".";
    return Widen(path);
}

std::string Cap(std::string s) {
    if (s.size() <= kToolMaxChars) return s;
    size_t cut = kToolMaxChars;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    s.resize(cut);
    s += "\n[truncated: the result was longer than " + std::to_string(kToolMaxChars) + " characters]";
    return s;
}

size_t Lines(const std::string& s) {
    if (s.empty()) return 0;
    return static_cast<size_t>(std::count(s.begin(), s.end(), '\n')) + (s.back() == '\n' ? 0 : 1);
}

ToolOutcome Failed(const git::Result& r, const std::string& what) {
    ToolOutcome o;
    o.error = true;
    o.content = Narrow(r.Message());
    if (o.content.empty()) o.content = "git failed (exit code " + std::to_string(r.exitCode) + ").";
    o.summary = what + " failed";
    return o;
}

// Arguments that keep git from running anything configured in the repository on its output:
// an external diff tool or a textconv filter (a program named in .gitattributes).
const std::vector<std::wstring> kNoPrograms = {L"--no-color", L"--no-ext-diff", L"--no-textconv"};

}  // namespace

std::string FolderRelative(const git::Change& change, const std::wstring& prefix) {
    std::wstring p = change.path;
    if (!prefix.empty() && p.size() > prefix.size() && _wcsnicmp(p.c_str(), prefix.c_str(), prefix.size()) == 0)
        p = p.substr(prefix.size());
    std::replace(p.begin(), p.end(), L'\\', L'/');
    return Narrow(p);
}

std::string DescribeGitStatus(const git::RepoInfo& info, const std::vector<git::Change>& changes) {
    std::string s = "Branch: " + (info.branch.empty() ? "(detached at " + Narrow(info.head) + ")" : Narrow(info.branch)) + "\n";
    if (info.upstream.empty())
        s += "Remote: none (the branch tracks nothing; git_push publishes it to origin)\n";
    else
        s += "Remote: " + Narrow(info.upstream) + ", " + std::to_string(info.ahead) + " commit(s) ahead, " +
             std::to_string(info.behind) + " behind (as of the last fetch)\n";
    if (changes.empty()) return s + "No changes: the folder matches the last commit.";
    s += std::to_string(changes.size()) + " changed file(s):\n";
    for (const auto& c : changes) s += Narrow(c.Describe()) + "\t" + FolderRelative(c, info.prefix) + "\n";
    return s;
}

ToolOutcome RunGitReadTool(const std::wstring& folder, const ToolCall& call, Access access) {
    ToolOutcome o;
    const std::string& name = call.name;

    if (name == "git_status") {
        const git::RepoInfo info = git::Inspect(folder);
        if (!info.ok) {
            o.error = true;
            o.content = Narrow(info.error);
            o.summary = "Git status failed";
            return o;
        }
        std::wstring error;
        const auto changes = git::Status(folder, error);
        if (!error.empty()) {
            o.error = true;
            o.content = Narrow(error);
            o.summary = "Git status failed";
            return o;
        }
        o.content = DescribeGitStatus(info, changes);
        o.summary = "Read the git status (" + std::to_string(changes.size()) + (changes.size() == 1 ? " change)" : " changes)");
        return o;
    }

    if (name == "git_log") {
        // Author names are personal data: they go to Claude only where the user allows data.
        // Email addresses never do; nothing here needs them.
        const std::wstring format = access >= Access::SchemaAndData ? L"--format=%h%x09%ad%x09%an%x09%s" : L"--format=%h%x09%ad%x09%s";
        const std::wstring path = PathSpec(call, "path");
        const git::Result r = git::Run(folder, {L"log", L"-n", L"30", L"--date=short", format, L"--", path});
        if (!r.Ok()) return Failed(r, "Git log");
        const size_t n = Lines(r.out);
        o.content = n == 0 ? "No commits." : Cap(r.out);
        o.summary = "Read " + std::to_string(n) + (n == 1 ? " commit" : " commits") + " of history" +
                    (path == L"." ? "" : " for `" + Narrow(path) + "`");
        return o;
    }

    if (name == "git_diff") {
        std::string from = Arg(call, "from"), to = Arg(call, "to");
        if (from.empty() && !to.empty()) from = "HEAD";
        std::vector<std::wstring> args = {L"diff"};
        args.insert(args.end(), kNoPrograms.begin(), kNoPrograms.end());
        args.push_back(from.empty() ? L"HEAD" : Widen(from));
        if (!to.empty()) args.push_back(Widen(to));
        args.push_back(L"--");
        args.push_back(PathSpec(call, "path"));
        const git::Result r = git::Run(folder, args);
        if (!r.Ok()) return Failed(r, "Git diff");
        o.content = r.out.empty() ? "No differences." : Cap(r.out);
        o.summary = r.out.empty() ? "Read the diff: no differences" : "Read the diff (" + std::to_string(Lines(r.out)) + " lines)";
        return o;
    }

    if (name == "git_show_file") {
        const std::wstring path = PathSpec(call, "path");
        const std::string revision = Arg(call, "revision");
        if (revision.empty()) {
            // As it is now, from disk: also a file never committed, which git show can't give.
            // The path was checked to stay inside the folder (no "..", no drive).
            std::wstring file = folder + L"\\" + path;
            std::replace(file.begin(), file.end(), L'/', L'\\');
            const DWORD attributes = GetFileAttributesW(file.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
                o.error = true;
                o.content = "There is no file " + Narrow(path) + " in the git folder.";
                o.summary = "Reading the file failed";
                return o;
            }
            std::ifstream in(std::filesystem::path(file), std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            o.content = Cap(std::move(text));
            o.summary = "Read `" + Narrow(path) + "` as it is now";
            return o;
        }
        // "rev:./path" is relative to the folder git runs in, not to the repository's root.
        const git::Result r = git::Run(folder, {L"show", L"--no-textconv", Widen(revision) + L":./" + path});
        if (!r.Ok()) return Failed(r, "Reading the file");
        o.content = Cap(r.out);
        o.summary = "Read `" + Narrow(path) + "` at " + revision;
        return o;
    }

    if (name == "git_fetch") {
        const git::Result r = git::Fetch(folder);
        if (!r.Ok()) return Failed(r, "Fetch");
        const git::RepoInfo info = git::Inspect(folder);
        o.content = "Fetched. " + (info.upstream.empty() ? std::string("The branch tracks no remote branch.")
                                                         : "Now " + std::to_string(info.ahead) + " commit(s) ahead of " +
                                                               Narrow(info.upstream) + " and " + std::to_string(info.behind) + " behind.");
        o.summary = "Fetched from the remote";
        return o;
    }

    o.error = true;
    o.content = "Unknown git tool: " + name + ".";
    o.summary = "Unknown tool";
    return o;
}


// --- git_compare_database (issue #67) -------------------------------------------------------

namespace {

// Every file under root, by its path relative to root, with its bytes (as the export page reads
// its temporary folder).
code::FileTexts ReadTree(const std::wstring& root) {
    namespace fs = std::filesystem;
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

std::wstring Backslashes(std::wstring s) {
    std::replace(s.begin(), s.end(), L'/', L'\\');
    return s;
}

std::string ForwardSlashes(const std::wstring& s) {
    std::string out = Narrow(s);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

// CompareExport's notion of the same file, for the working copy's file against the export.
bool SameText(const std::string& a, const std::string& b, Dialect dialect) {
    return code::SameFileText(a, b) || code::SameCode(Widen(a), Widen(b), dialect);
}

}  // namespace

ToolOutcome CompareCodeWithGit(const CodeComparison& c) {
    ToolOutcome o;
    const git::RepoInfo info = git::Inspect(c.folder);
    if (!info.ok) {
        o.error = true;
        o.content = "The git folder can't be read: " + Narrow(info.error);
        o.summary = "Comparing with git failed";
        return o;
    }
    const std::string branch = info.branch.empty() ? "the detached commit " + Narrow(info.head) : Narrow(info.branch);

    // Code in the layout, in this schema, and the one object if asked: a README, a table script
    // or another schema's folder is none of the comparison's business.
    auto want = [&](const std::wstring& rel) {
        const auto p = code::ParsePath(rel, c.engine, c.extensions);
        return p && EqualsNoCase(p->schema, c.schema) && (c.object.empty() || EqualsNoCase(p->name, c.object));
    };
    code::FileTexts exported;
    for (auto& [path, text] : ReadTree(c.exported))
        if (want(path)) exported.emplace(path, std::move(text));
    std::wstring error;
    const code::FileTexts committed = git::CommittedFiles(c.folder, want, error);
    if (!error.empty()) {
        o.error = true;
        o.content = "The branch's files can't be read: " + Narrow(error);
        o.summary = "Comparing with git failed";
        return o;
    }
    const auto diffs = code::CompareExport(exported, committed, c.dialect);

    // Uncommitted edits, by path relative to the folder (lower case, backslashes).
    std::wstring statusError;
    std::vector<std::wstring> edited;
    for (const auto& change : git::Status(c.folder, statusError))
        edited.push_back(Backslashes(Widen(FolderRelative(change, info.prefix))));
    auto isEdited = [&](const std::wstring& path) {
        return std::any_of(edited.begin(), edited.end(), [&](const std::wstring& e) { return EqualsNoCase(e, path); });
    };
    auto label = [&](const code::PathInfo& p) {
        return Narrow(p.schema) + "." + Narrow(p.name) + (code::IsBody(p.kind) ? " (body)" : "");
    };
    auto unreadable = [&](const code::PathInfo& p) {
        const std::string l = label(p);
        return std::any_of(c.failed.begin(), c.failed.end(), [&](const std::string& f) {
            return f.size() > l.size() && _strnicmp(f.c_str(), l.c_str(), l.size()) == 0 && f[l.size()] == ':';
        });
    };
    // A file with uncommitted edits: its copy in the folder against the database. Spelled out in
    // full, with what it means, because the screen test showed Claude reading a bare "the
    // folder's copy matches the database" on a file whose commit matched too as "the commit is
    // out of date". *diffOut receives the folder's copy against the database when they differ.
    using DiffState = code::ExportDifference::State;
    size_t edits = 0;
    auto workingCopy = [&](const std::wstring& path, const std::string& database, std::optional<DiffState> state, std::string* diffOut) -> std::string {
        ++edits;
        std::ifstream in(std::filesystem::path(c.folder) / path, std::ios::binary);
        if (!in) return "uncommitted: deleted from the folder";
        const std::string disk((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (state == DiffState::NotInDatabase) return "uncommitted edits in the folder";
        const bool same = SameText(disk, database, c.dialect);
        if (!same && diffOut) *diffOut = Narrow(code::LineDiff(Widen(disk), Widen(database), L"folder (uncommitted)", L"database"));
        // No state: the commit matches the database.
        switch (state.value_or(DiffState::NotInDatabase)) {
            case DiffState::New:
                return same ? "new in the folder, not committed: it matches the database"
                            : "new in the folder, not committed: it differs from the database";
            case DiffState::Changed:
                return same ? "uncommitted edits: the folder's copy matches the database, so the database has the edit and the "
                              "commit doesn't"
                            : "uncommitted edits: the folder's copy differs from the database too";
            default:  // the commit matches the database
                return same ? "uncommitted edits that don't change the code (the comparison ignores them): the folder's copy "
                              "matches the database too"
                            : "uncommitted edits: the folder's copy differs from the database, so the edit is in neither the "
                              "database nor the commit";
        }
    };

    std::string lines, diffText;
    size_t differ = 0, onlyDb = 0, onlyGit = 0, matched = 0, skipped = 0;
    auto addWorkingDiff = [&](const std::string& d) {
        if (!c.object.empty() && !d.empty())
            diffText += "\nThe folder's uncommitted copy against the database (\"- \" only in the folder):\n" + d;
    };
    for (const auto& d : diffs) {
        const auto p = code::ParsePath(d.path, c.engine, c.extensions);
        if (!p) continue;
        // An object whose source couldn't be read has no export for that reason alone: not
        // evidence that it was dropped (the export page skips it the same way).
        if (d.state == DiffState::NotInDatabase && unreadable(*p)) {
            ++skipped;
            continue;
        }
        const char* state = d.state == DiffState::Changed ? "differs" : d.state == DiffState::New ? "only in the database" : "only in git";
        (d.state == DiffState::Changed ? differ : d.state == DiffState::New ? onlyDb : onlyGit)++;
        lines += std::string(state) + "\t" + Narrow(code::KindName(p->kind)) + "\t" + Narrow(p->name) + "\t" + ForwardSlashes(d.path);
        std::string working;
        if (isEdited(d.path)) lines += "\t" + workingCopy(d.path, d.exported, d.state, &working);
        lines += "\n";
        // Asked about one object: show how, git's text first, so "+" is what the database has.
        if (!c.object.empty() && d.state == DiffState::Changed)
            diffText += "\nThe last commit against the database (\"- \" only in git, \"+ \" only in the database):\n" +
                        Narrow(code::LineDiff(Widen(d.committed), Widen(d.exported), Widen("git (" + branch + ")"), L"database"));
        addWorkingDiff(working);
    }
    // Matching the commit but edited since: still worth a line, the edit may not be deployed.
    for (const auto& [path, text] : exported) {
        const bool inDiffs = std::any_of(diffs.begin(), diffs.end(), [&](const code::ExportDifference& d) { return EqualsNoCase(d.path, path); });
        if (inDiffs) continue;
        ++matched;
        if (!isEdited(path)) continue;
        const auto p = code::ParsePath(path, c.engine, c.extensions);
        if (!p) continue;
        std::string working;
        lines += "matches the commit\t" + Narrow(code::KindName(p->kind)) + "\t" + Narrow(p->name) + "\t" + ForwardSlashes(path) +
                 "\t" + workingCopy(path, text, std::nullopt, &working) + "\n";
        addWorkingDiff(working);
    }

    const size_t total = matched + differ + onlyDb + onlyGit;
    const std::string where = Narrow(c.schema) + (c.object.empty() ? "" : "." + Narrow(c.object));
    if (total == 0 && skipped == 0) {
        o.content = c.object.empty()
                        ? "Schema " + Narrow(c.schema) + " has no code objects, in the database or in the git folder."
                        : "No code object named " + Narrow(c.object) + " in schema " + Narrow(c.schema) +
                              ", in the database or in the git folder. Only views, procedures, functions, triggers, packages, "
                              "types and events are compared; tables are not code.";
        o.summary = "Compared " + where + " with git: nothing to compare";
        return o;
    }
    std::string head = "Compared " + where + " in the database with the last commit on " + branch + " (" +
                       std::to_string(total) + (total == 1 ? " file" : " files") + "): " + std::to_string(matched) + " match, " +
                       std::to_string(differ) + " differ, " + std::to_string(onlyDb) + " only in the database, " +
                       std::to_string(onlyGit) + " only in git.";
    if (skipped)
        head += " " + std::to_string(skipped) + " couldn't be read from the database, so they aren't listed as only in git.";
    head += "\n";
    if (!lines.empty()) head += "state\ttype\tname\tfile\n" + lines;
    head += diffText;
    o.content = Cap(head);
    o.summary = "Compared " + where + " with git: " +
                (differ + onlyDb + onlyGit == 0 ? std::string("all match")
                                                : std::to_string(differ + onlyDb + onlyGit) + " differ");
    if (edits) o.summary += ", " + std::to_string(edits) + (edits == 1 ? " file" : " files") + " with uncommitted edits";
    return o;
}

}  // namespace sqc
