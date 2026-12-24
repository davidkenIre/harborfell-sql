#pragma once

// The connection's git working copy (issue #17), driven through the installed git.exe.
//
// Why the command line rather than libgit2: the user's git already knows their credentials
// (Git Credential Manager, SSH agent, a corporate proxy, LFS, hooks), and a second git
// implementation inside the app would know none of them - every push would need its own
// authentication story. git.exe is also what a developer machine already has. The price is a process
// per operation, which is nothing next to the network round trip a pull or push makes.
//
// Every call blocks: the UI runs them on its git worker thread, never on the window's.

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace sqc::git {

struct Result {
    bool started = false;  // git.exe ran (false: not installed, or could not start)
    int exitCode = -1;
    std::string out, err;  // UTF-8, as git wrote them
    bool Ok() const { return started && exitCode == 0; }
    // What to tell the user: git's own message (stderr, else stdout), trimmed.
    std::wstring Message() const;
};

// git.exe's full path, from PATH or Git for Windows' usual folders; empty if not found.
std::wstring Executable();

// Runs git with args in dir. stdinText, if any, is written to its standard input. Never asks
// for anything on a console (GIT_TERMINAL_PROMPT=0): a credential helper may show its own
// window, but a prompt nobody can see must not hang the worker. Stopped after timeoutMs.
Result Run(const std::wstring& dir, const std::vector<std::wstring>& args, const std::string& stdinText = {},
           unsigned long timeoutMs = 120000);

struct RepoInfo {
    bool ok = false;
    std::wstring error;     // why not, in words for the user
    std::wstring topLevel;  // the working copy's root, with backslashes
    std::wstring prefix;    // the instance folder relative to topLevel ("" or "db\\DBSERVER\\")
    std::wstring branch;    // empty when HEAD is detached
    std::wstring head;      // short commit id, for a detached HEAD
    std::wstring upstream;  // "origin/main", or empty when the branch tracks nothing
    int ahead = 0, behind = 0;
};
RepoInfo Inspect(const std::wstring& folder);

struct Change {
    std::wstring path;  // relative to the working copy's root, with backslashes
    wchar_t index = L' ', worktree = L' ';  // porcelain status letters
    bool Untracked() const { return index == L'?'; }
    std::wstring Describe() const;  // "Modified", "Added", "Deleted", "Renamed", "New", ...
};
// Changes under folder only: the instance's own files, not the rest of a shared repo.
std::vector<Change> Status(const std::wstring& folder, std::wstring& error);

struct Branches {
    std::vector<std::wstring> local, remote;  // remote: "origin/x", without origin/HEAD
};
Branches ListBranches(const std::wstring& folder, std::wstring& error);

// A local branch, or a remote one ("origin/x"), which creates a local branch tracking it.
Result Switch(const std::wstring& folder, const std::wstring& branch, bool remote);
Result CreateBranch(const std::wstring& folder, const std::wstring& name);
// A new repository in folder (which must exist), its first branch called main - git 2.18,
// the oldest git this has to work with, would call it master and has no --initial-branch.
Result Init(const std::wstring& folder);
// Stages exactly these paths (relative to the root; deletions included) and commits them.
// Works with git 2.18 and later, which is why it passes paths as arguments, not on stdin.
Result Commit(const std::wstring& topLevel, const std::wstring& message, const std::vector<std::wstring>& paths);
Result Fetch(const std::wstring& folder);
Result Pull(const std::wstring& folder);  // fast-forward only: a merge is a decision for a person
// Pushes the current branch; one that tracks nothing yet is published to origin and tracked.
Result Push(const std::wstring& folder, bool setUpstream);

// The files committed on HEAD under folder (issue #28): path relative to folder, with
// backslashes -> the file's bytes as committed. `want` (given that relative path) picks which
// are read. The committed copy, not the working copy's file: the Database export page
// compares the database with "the git version in the current branch", and a file edited but
// not committed is flagged on the page rather than taken as the branch's. One cat-file --batch
// reads them all; a process per file would take seconds on a schema of a few hundred objects.
// A repository with no commits yet has no files, which is not an error.
std::map<std::wstring, std::string> CommittedFiles(const std::wstring& folder, const std::function<bool(const std::wstring&)>& want,
                                                   std::wstring& error);

}  // namespace sqc::git
