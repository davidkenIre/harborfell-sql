#include "Git.h"

#include <windows.h>

#include <cstdlib>
#include <thread>

#include "Text.h"

namespace sqc::git {

namespace {

// CommandLineToArgvW's rules in reverse: quotes around anything with a blank or a quote,
// backslashes doubled only where they precede a quote.
std::wstring QuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

// The parent's environment plus the variables that keep git non-interactive and its output
// parseable whatever the user's own config says.
std::vector<wchar_t> ChildEnvironment() {
    std::vector<wchar_t> env;
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
            const std::wstring_view var(p);
            // Ours win: drop the parent's copies.
            if (_wcsnicmp(p, L"GIT_TERMINAL_PROMPT=", 20) == 0 || _wcsnicmp(p, L"LC_ALL=", 7) == 0) continue;
            env.insert(env.end(), var.begin(), var.end());
            env.push_back(0);
        }
        FreeEnvironmentStringsW(block);
    }
    for (const wchar_t* add : {L"GIT_TERMINAL_PROMPT=0", L"LC_ALL=C"}) {
        env.insert(env.end(), add, add + wcslen(add));
        env.push_back(0);
    }
    env.push_back(0);
    return env;
}

std::string ReadAll(HANDLE h) {
    std::string out;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) out.append(buf, n);
    return out;
}

std::wstring Trim(std::wstring s) {
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == L'\n' || s[i] == L'\r' || s[i] == L' ')) ++i;
    return s.substr(i);
}

std::wstring Backslashes(std::wstring s) {
    for (auto& c : s)
        if (c == L'/') c = L'\\';
    return s;
}

std::wstring FirstLine(const std::string& utf8) {
    std::wstring s = Widen(utf8);
    const size_t nl = s.find(L'\n');
    return Trim(nl == std::wstring::npos ? s : s.substr(0, nl));
}

std::vector<std::wstring> Lines(const std::string& utf8) {
    std::vector<std::wstring> out;
    std::wstring s = Widen(utf8), cur;
    for (wchar_t c : s) {
        if (c == L'\n') {
            if (!Trim(cur).empty()) out.push_back(Trim(cur));
            cur.clear();
        } else if (c != L'\r') {
            cur += c;
        }
    }
    if (!Trim(cur).empty()) out.push_back(Trim(cur));
    return out;
}

}  // namespace

std::wstring Result::Message() const {
    if (!started) return Widen(err);
    std::wstring m = Trim(Widen(err));
    if (m.empty()) m = Trim(Widen(out));
    return m;
}

std::wstring Executable() {
    static const std::wstring path = [] {
        wchar_t buf[MAX_PATH];
        if (SearchPathW(nullptr, L"git.exe", nullptr, MAX_PATH, buf, nullptr)) return std::wstring(buf);
        // Not on PATH (an install that chose "Git Bash only"): Git for Windows' own folders.
        for (const wchar_t* var : {L"ProgramW6432", L"ProgramFiles", L"LOCALAPPDATA"}) {
            wchar_t root[MAX_PATH];
            if (!GetEnvironmentVariableW(var, root, MAX_PATH)) continue;
            for (const wchar_t* tail : {L"\\Git\\cmd\\git.exe", L"\\Programs\\Git\\cmd\\git.exe"}) {
                const std::wstring candidate = std::wstring(root) + tail;
                if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) return candidate;
            }
        }
        return std::wstring();
    }();
    return path;
}

Result Run(const std::wstring& dir, const std::vector<std::wstring>& args, const std::string& stdinText, unsigned long timeoutMs) {
    Result r;
    const std::wstring exe = Executable();
    if (exe.empty()) {
        r.err = "Git isn't installed, or git.exe isn't on PATH. Install Git for Windows (git-scm.com) and restart the app.";
        return r;
    }
    // quotepath off: file names come back as UTF-8, not octal escapes.
    std::wstring cmd = QuoteArg(exe) + L" -c core.quotepath=off";
    for (const auto& a : args) cmd += L" " + QuoteArg(a);

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE outRead = nullptr, outWrite = nullptr, errRead = nullptr, errWrite = nullptr, inRead = nullptr, inWrite = nullptr;
    if (!CreatePipe(&outRead, &outWrite, &sa, 0) || !CreatePipe(&errRead, &errWrite, &sa, 0) ||
        !CreatePipe(&inRead, &inWrite, &sa, 0)) {
        r.err = "Could not create pipes for git.";
        for (HANDLE h : {outRead, outWrite, errRead, errWrite, inRead, inWrite})
            if (h) CloseHandle(h);
        return r;
    }
    // Our ends must not be inherited, or git's children keep the pipes open after git exits.
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inRead;
    si.hStdOutput = outWrite;
    si.hStdError = errWrite;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> env = ChildEnvironment();
    std::vector<wchar_t> line(cmd.begin(), cmd.end());
    line.push_back(0);
    const BOOL created = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                        env.data(), dir.empty() ? nullptr : dir.c_str(), &si, &pi);
    CloseHandle(outWrite);
    CloseHandle(errWrite);
    CloseHandle(inRead);
    if (!created) {
        r.err = "Could not start git (" + std::to_string(GetLastError()) + ").";
        CloseHandle(outRead);
        CloseHandle(errRead);
        CloseHandle(inWrite);
        return r;
    }
    r.started = true;
    // Both streams at once: a git that fills one pipe while we wait on the other would block.
    std::string err;
    std::thread errReader([&] { err = ReadAll(errRead); });
    std::thread inWriter([&] {
        DWORD written = 0;
        if (!stdinText.empty()) WriteFile(inWrite, stdinText.data(), static_cast<DWORD>(stdinText.size()), &written, nullptr);
        CloseHandle(inWrite);
    });
    std::thread outReader([&] { r.out = ReadAll(outRead); });
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        r.exitCode = -1;
        err += "\ngit did not finish in " + std::to_string(timeoutMs / 1000) + " seconds and was stopped.";
    } else {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        r.exitCode = static_cast<int>(code);
    }
    inWriter.join();
    outReader.join();
    errReader.join();
    r.err = std::move(err);
    CloseHandle(outRead);
    CloseHandle(errRead);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return r;
}

std::wstring Change::Describe() const {
    const wchar_t c = index != L' ' && index != L'?' ? index : worktree;
    switch (c) {
        case L'?': return L"New";
        case L'A': return L"Added";
        case L'M': return L"Modified";
        case L'D': return L"Deleted";
        case L'R': return L"Renamed";
        case L'C': return L"Copied";
        case L'U': return L"Conflict";
        case L'T': return L"Type changed";
    }
    return L"Changed";
}

RepoInfo Inspect(const std::wstring& folder) {
    RepoInfo info;
    const DWORD attrs = GetFileAttributesW(folder.c_str());
    if (folder.empty() || attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        info.error = L"The folder " + folder + L" doesn't exist.";
        return info;
    }
    const Result top = Run(folder, {L"rev-parse", L"--show-toplevel", L"--show-prefix"});
    if (!top.Ok()) {
        info.error = !top.started ? top.Message() : folder + L" isn't inside a git working copy (" + top.Message() + L").";
        return info;
    }
    const auto lines = Lines(top.out);
    if (lines.empty()) {
        info.error = L"git did not say where the working copy is.";
        return info;
    }
    info.topLevel = Backslashes(lines[0]);
    // --show-prefix is empty (so no line) when the folder is the root itself.
    if (lines.size() > 1) info.prefix = Backslashes(lines[1]);
    const Result branch = Run(folder, {L"symbolic-ref", L"--short", L"-q", L"HEAD"});
    if (branch.Ok()) {
        info.branch = FirstLine(branch.out);
    } else {
        info.head = FirstLine(Run(folder, {L"rev-parse", L"--short", L"HEAD"}).out);
    }
    const Result up = Run(folder, {L"rev-parse", L"--abbrev-ref", L"--symbolic-full-name", L"@{upstream}"});
    if (up.Ok()) {
        info.upstream = FirstLine(up.out);
        const Result counts = Run(folder, {L"rev-list", L"--left-right", L"--count", L"@{upstream}...HEAD"});
        if (counts.Ok()) {
            const std::wstring c = FirstLine(counts.out);
            const size_t tab = c.find_first_of(L"\t ");
            if (tab != std::wstring::npos) {
                info.behind = _wtoi(c.substr(0, tab).c_str());
                info.ahead = _wtoi(c.substr(tab + 1).c_str());
            }
        }
    }
    info.ok = true;
    return info;
}

std::vector<Change> Status(const std::wstring& folder, std::wstring& error) {
    std::vector<Change> out;
    const Result r = Run(folder, {L"status", L"--porcelain=v1", L"-z", L"--untracked-files=all", L"--", L"."});
    if (!r.Ok()) {
        error = r.Message();
        return out;
    }
    // "XY path\0", and for a rename or copy "XY new\0old\0". Paths are from the root.
    const std::string& s = r.out;
    size_t i = 0;
    while (i + 3 < s.size()) {
        const size_t end = s.find('\0', i);
        if (end == std::string::npos) break;
        Change c;
        c.index = static_cast<wchar_t>(s[i]);
        c.worktree = static_cast<wchar_t>(s[i + 1]);
        c.path = Backslashes(Widen(s.substr(i + 3, end - i - 3)));
        i = end + 1;
        if (c.index == L'R' || c.index == L'C') {
            const size_t old = s.find('\0', i);
            i = old == std::string::npos ? s.size() : old + 1;
        }
        out.push_back(std::move(c));
    }
    return out;
}

Branches ListBranches(const std::wstring& folder, std::wstring& error) {
    Branches b;
    const Result local = Run(folder, {L"for-each-ref", L"--format=%(refname:short)", L"refs/heads"});
    if (!local.Ok()) {
        error = local.Message();
        return b;
    }
    b.local = Lines(local.out);
    const Result remote = Run(folder, {L"for-each-ref", L"--format=%(refname:short)", L"refs/remotes"});
    for (auto& name : Lines(remote.out)) {
        // origin/HEAD (shown as just "origin") points at another remote branch: not one to pick.
        if (name.find(L'/') == std::wstring::npos || name.ends_with(L"/HEAD")) continue;
        b.remote.push_back(std::move(name));
    }
    return b;
}

// checkout, not switch: git switch (2.23) and --pathspec-from-file (2.25) are newer than the
// Git for Windows still found on older machines (2.18 on the development one).
Result Switch(const std::wstring& folder, const std::wstring& branch, bool remote) {
    if (remote) return Run(folder, {L"checkout", L"--track", branch});
    return Run(folder, {L"checkout", branch});
}

Result CreateBranch(const std::wstring& folder, const std::wstring& name) { return Run(folder, {L"checkout", L"-b", name}); }

Result Init(const std::wstring& folder) {
    Result r = Run(folder, {L"init"});
    if (!r.Ok()) return r;
    // Before the first commit HEAD is only a name, so pointing it at main is the whole rename.
    Result head = Run(folder, {L"symbolic-ref", L"HEAD", L"refs/heads/main"});
    return head.Ok() ? r : head;
}

Result Commit(const std::wstring& topLevel, const std::wstring& message, const std::vector<std::wstring>& paths) {
    // Stage exactly the chosen paths (-A: deletions too), in batches that stay well inside
    // CreateProcess's 32K command line. ":(literal)" so a name with * or ? is itself.
    constexpr size_t kBatch = 24000;
    size_t total = 0;
    std::vector<std::wstring> args;
    auto flush = [&]() -> Result {
        Result r;
        r.started = true;
        r.exitCode = 0;
        if (args.size() > 3) r = Run(topLevel, args);
        args = {L"add", L"-A", L"--"};
        return r;
    };
    flush();
    for (const auto& p : paths) {
        const std::wstring spec = L":(literal)" + p;
        if (total + spec.size() > kBatch) {
            if (Result r = flush(); !r.Ok()) return r;
            total = 0;
        }
        args.push_back(spec);
        total += spec.size() + 3;
    }
    if (Result r = flush(); !r.Ok()) return r;
    // Commit with the same paths, so anything staged elsewhere stays out of this commit. A
    // list too long for one command line commits what is staged instead - by then exactly
    // these paths, unless something else had been staged outside the app.
    std::vector<std::wstring> commit = {L"commit", L"-m", message};
    size_t length = 0;
    for (const auto& p : paths) length += p.size() + 14;
    if (length <= kBatch) {
        commit.push_back(L"--");
        for (const auto& p : paths) commit.push_back(L":(literal)" + p);
    }
    return Run(topLevel, commit);
}

Result Fetch(const std::wstring& folder) { return Run(folder, {L"fetch", L"--prune"}, {}, 300000); }

Result Pull(const std::wstring& folder) { return Run(folder, {L"pull", L"--ff-only"}, {}, 300000); }

Result Push(const std::wstring& folder, bool setUpstream) {
    if (setUpstream) return Run(folder, {L"push", L"--set-upstream", L"origin", L"HEAD"}, {}, 300000);
    return Run(folder, {L"push"}, {}, 300000);
}

std::map<std::wstring, std::string> CommittedFiles(const std::wstring& folder, const std::function<bool(const std::wstring&)>& want,
                                                   std::wstring& error) {
    std::map<std::wstring, std::string> out;
    if (!Run(folder, {L"rev-parse", L"--verify", L"-q", L"HEAD"}).Ok()) return out;  // no commits yet
    // --full-name and the prefix stripped here, rather than trusting ls-tree's paths relative
    // to the current directory, whose rules have shifted between git versions.
    const Result prefixR = Run(folder, {L"rev-parse", L"--show-prefix"});
    std::string prefix = prefixR.Ok() ? prefixR.out : std::string();
    while (!prefix.empty() && (prefix.back() == '\n' || prefix.back() == '\r')) prefix.pop_back();
    const Result list = Run(folder, {L"ls-tree", L"-r", L"-z", L"--full-name", L"--name-only", L"HEAD", L"--", L"."});
    if (!list.Ok()) {
        error = list.Message();
        return out;
    }
    std::vector<std::pair<std::wstring, std::string>> wanted;  // relative to folder, full git path
    std::string request;
    for (size_t i = 0; i < list.out.size();) {
        size_t end = list.out.find('\0', i);
        if (end == std::string::npos) end = list.out.size();
        const std::string full = list.out.substr(i, end - i);
        i = end + 1;
        if (full.empty() || full.compare(0, prefix.size(), prefix) != 0) continue;
        const std::wstring rel = Backslashes(Widen(full.substr(prefix.size())));
        if (!want(rel)) continue;
        wanted.emplace_back(rel, full);
        request += "HEAD:" + full + "\n";
    }
    if (wanted.empty()) return out;
    const Result batch = Run(folder, {L"cat-file", L"--batch"}, request, 300000);
    if (!batch.Ok()) {
        error = batch.Message();
        return out;
    }
    // Per request, in order: "<oid> <type> <size>\n<bytes>\n", or "<what> missing\n".
    const std::string& s = batch.out;
    size_t pos = 0;
    for (const auto& [rel, full] : wanted) {
        const size_t nl = s.find('\n', pos);
        if (nl == std::string::npos) break;
        const std::string header = s.substr(pos, nl - pos);
        pos = nl + 1;
        if (header.size() >= 8 && header.compare(header.size() - 8, 8, " missing") == 0) continue;
        const size_t lastSpace = header.rfind(' ');
        if (lastSpace == std::string::npos) break;
        const size_t size = static_cast<size_t>(std::strtoull(header.c_str() + lastSpace + 1, nullptr, 10));
        if (pos + size > s.size()) break;
        out[rel] = s.substr(pos, size);
        pos += size + 1;  // and the newline after the contents
    }
    return out;
}
}  // namespace sqc::git
