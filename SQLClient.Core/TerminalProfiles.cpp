#include "TerminalProfiles.h"

#include <algorithm>
#include <cwctype>

namespace sqc::term {

std::vector<Profile> BuiltInProfiles(const KnownFolders& folders) {
    const std::wstring& sys = folders.system;
    auto make = [](std::wstring name, std::wstring program, std::wstring args, bool database) {
        Profile p;
        p.name = std::move(name);
        p.program = std::move(program);
        p.arguments = std::move(args);
        p.database = database;
        p.builtIn = true;
        return p;
    };
    // Issue #108: Git Bash is bash.exe from Git for Windows' bin folder, never a bare "bash.exe"
    // looked up on PATH - that finds WSL's System32\bash.exe first - and never git-bash.exe,
    // a launcher that opens a window of its own. Not git itself: on its own it runs one
    // command and exits, so the tab would end at once.
    Profile gitBash = make(L"Git Bash", folders.programFiles.empty() ? L"" : folders.programFiles + L"\\Git\\bin\\bash.exe",
                           L"--login -i", false);
    gitBash.besideProgram = L"git.exe";
    gitBash.besideRelative = L"..\\bin\\bash.exe";
    if (!folders.localAppData.empty()) gitBash.alternatives = {folders.localAppData + L"\\Programs\\Git\\bin\\bash.exe"};
    // Issues #106, #107: the AI coding CLIs, as programs the user runs in a tab - not the app's
    // assistant, so #105's one-provider rule is not touched. Opened for a connection they
    // start in its git folder, where its change scripts are. The native installers leave an
    // .exe on PATH, npm a .cmd wrapper.
    Profile claude = make(L"Claude Code", L"claude.exe", L"", false);
    claude.alternatives = {L"claude.cmd"};
    Profile copilot = make(L"GitHub Copilot CLI", L"copilot.exe", L"", false);
    copilot.alternatives = {L"copilot.cmd"};
    // Issue #105: winget's (and GitHub's MSI's) per-user folder, as the assistant finds it, for
    // a process whose PATH predates the install.
    if (!folders.localAppData.empty()) copilot.alternatives.push_back(folders.localAppData + L"\\GitHubCopilotCLI\\copilot.exe");
    // Issue #113: Windows' OpenSSH, in System32 whatever PATH says, as the tunnel finds it; an
    // ssh.exe on PATH (Git's) if the Windows feature isn't installed. The menu gives it a host.
    Profile ssh = make(L"SSH", sys.empty() ? L"" : sys + L"\\OpenSSH\\ssh.exe", L"", false);
    ssh.alternatives = {L"ssh.exe"};
    return {
        make(L"PowerShell", L"pwsh.exe", L"-NoLogo", false),
        make(L"Windows PowerShell", sys + L"\\WindowsPowerShell\\v1.0\\powershell.exe", L"-NoLogo", false),
        make(L"Command Prompt", sys + L"\\cmd.exe", L"", false),
        gitBash,
        // The database clients start unconnected here: SQL*Plus with /nolog, so it does not
        // prompt for a login the user may not have meant; the others at their own prompt.
        // Starting one already logged in to the current connection is issue #38.
        make(L"SQL*Plus", L"sqlplus.exe", L"/nolog", true),
        // sqlcmd as a plain client, on a server it asks for (issue #109); a SQL Server
        // connection's own, logged in, is ConnectedClient (issue #123).
        make(L"sqlcmd", L"sqlcmd.exe", L"", true),
        make(L"mysql", L"mysql.exe", L"", true),
        make(L"sqlite3", L"sqlite3.exe", L"", true),
        ssh,
        claude,
        copilot,
    };
}

bool IsBatchFile(std::wstring_view path) {
    if (path.size() < 4) return false;
    std::wstring ext(path.substr(path.size() - 4));
    for (auto& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    return ext == L".cmd" || ext == L".bat";
}

std::wstring QuoteArgument(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring_view::npos) return std::wstring(arg);
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');  // each backslash doubled, then the quote escaped
        } else {
            out.append(backslashes, L'\\');
        }
        backslashes = 0;
        out += c;
    }
    out.append(backslashes * 2, L'\\');  // before the closing quote, they would escape it
    out += L'"';
    return out;
}

std::wstring CommandLine(std::wstring_view programPath, std::wstring_view arguments, std::wstring_view cmdExe) {
    // The program is always quoted: CreateProcess otherwise tries "C:\Program", then
    // "C:\Program Files\..." in turn, and a file named C:\Program would run instead.
    std::wstring line = L"\"" + std::wstring(programPath) + L"\"";
    size_t start = arguments.find_first_not_of(L" \t");
    if (start != std::wstring_view::npos) line += L" " + std::wstring(arguments.substr(start));
    // Issues #106, #107. cmd.exe runs in the same pseudo-console as the wrapper's program
    // (node, for an npm CLI), so closing the tab ends both, as it ends any console program.
    if (IsBatchFile(programPath)) return L"\"" + std::wstring(cmdExe) + L"\" /d /s /c \"" + line + L"\"";
    return line;
}

std::wstring StartFolder(const Profile& p, std::wstring_view gitFolder, std::wstring_view home) {
    if (p.folder.find_first_not_of(L" \t") != std::wstring::npos) return p.folder;
    if (!gitFolder.empty()) return std::wstring(gitFolder);
    return std::wstring(home);
}

ClientLaunch ConnectedClient(const ConnectionProfile& c) {
    ClientLaunch l;
    switch (c.engine) {
        case EngineKind::Oracle: {
            l.clientName = L"SQL*Plus";
            l.programs = {L"sqlplus.exe"};
            if (c.user.empty()) {  // nothing to log in as: SQL*Plus unconnected, as the profile
                l.arguments = L"/nolog";
                break;
            }
            // "sys as sysdba" - the app's way of asking for an admin login (the user name field
            // says so) - is two things to SQL*Plus: the user, and AS SYSDBA after the logon.
            std::wstring user = c.user, role;
            static constexpr const wchar_t* kRoles[] = {L"sysdba", L"sysoper", L"sysasm", L"sysbackup", L"sysdg", L"syskm"};
            for (const wchar_t* r : kRoles) {
                const std::wstring suffix = std::wstring(L" as ") + r;
                if (user.size() <= suffix.size()) continue;
                std::wstring tail = user.substr(user.size() - suffix.size());
                for (auto& ch : tail) ch = static_cast<wchar_t>(std::towlower(ch));
                if (tail != suffix) continue;
                user.resize(user.size() - suffix.size());
                while (!user.empty() && user.back() == L' ') user.pop_back();
                role = r;
                for (auto& ch : role) ch = static_cast<wchar_t>(std::towupper(ch));
                break;
            }
            // user@"//host:port/service" is Easy Connect, which needs no tnsnames.ora; with no
            // host the service is the whole connect string (a TNS alias or a descriptor), as the
            // app itself reads it. The quotes are SQL*Plus's own, and needed: without them it
            // takes the / in it for the user/password separator - 12.1 prints its usage and
            // exits, or, with no //, tries the wrong service (ORA-12504). Found on the test server.
            std::wstring target = user;
            if (!c.host.empty())
                target += L"@\"//" + c.host + L":" + std::to_wstring(c.port) + L"/" + c.service + L"\"";
            else if (!c.service.empty())
                target += L"@\"" + c.service + L"\"";
            // -L: one attempt. Without it a wrong password makes SQL*Plus ask for the user name
            // again, and the app, which typed the password once, would leave it there unexplained.
            l.arguments = L"-L " + QuoteArgument(target);
            if (!role.empty()) l.arguments += L" AS " + role;
            // "/" is the external login (issue #140): "/@alias" finds its credentials in the
            // wallet or the OS, and SQL*Plus asks for no password.
            l.typePassword = user != L"/";
            break;
        }
        case EngineKind::MySql:
            l.clientName = L"mysql";
            // MariaDB installs its client as mariadb.exe, and newer ones no longer add mysql.exe.
            l.programs = {L"mysql.exe", L"mariadb.exe"};
            l.arguments = L"-h " + QuoteArgument(c.host) + L" -P " + std::to_wstring(c.port) + L" -u " + QuoteArgument(c.user) +
                          L" -p";  // -p with no value: it asks
            if (!c.schema.empty()) l.arguments += L" " + QuoteArgument(c.schema);
            l.typePassword = true;
            break;
        case EngineKind::Sqlite:
            l.clientName = L"sqlite3";
            l.programs = {L"sqlite3.exe"};
            l.arguments = QuoteArgument(c.file);
            break;
        case EngineKind::SqlServer: {
            // Issue #123: the server as SqlServerConnection names it - host\instance on the
            // default port through SQL Browser, else tcp:host,port, which keeps the client off
            // named pipes. The issue proposed SQLCMDPASSWORD; the environment is readable by the
            // user's other processes (see above), and sqlcmd -U with no -P asks "Password: "
            // itself, so the password is typed there, as for the other clients.
            l.clientName = L"sqlcmd";
            l.programs = {L"sqlcmd.exe"};
            const int port = c.port > 0 ? c.port : DefaultPort(EngineKind::SqlServer);
            const std::wstring server = c.host.find(L'\\') != std::wstring::npos && port == DefaultPort(EngineKind::SqlServer)
                                            ? c.host
                                            : L"tcp:" + c.host + L"," + std::to_wstring(port);
            l.arguments = L"-S " + QuoteArgument(server);
            if (!c.schema.empty()) l.arguments += L" -d " + QuoteArgument(c.schema);
            if (c.user.empty()) {
                l.arguments += L" -E";  // Windows authentication, as the connection itself
            } else {
                l.arguments += L" -U " + QuoteArgument(c.user);
                l.typePassword = true;
            }
            // The connection's SSL mode in the switches every sqlcmd has: -N encrypt, -C trust
            // the certificate. Preferred is encrypted, unchecked, as the app connects; Disabled
            // still trusts, because sqlcmd 18 encrypts by default and would otherwise refuse a
            // self-signed certificate. -I: QUOTED_IDENTIFIER ON, as ODBC - and so the editor -
            // has it; sqlcmd alone defaults it OFF, and "x" would be a string there.
            switch (c.ssl) {
                case SslMode::Disabled: l.arguments += L" -C"; break;
                case SslMode::Preferred: l.arguments += L" -N -C"; break;
                case SslMode::Required: l.arguments += L" -N"; break;
            }
            l.arguments += L" -I";
            break;
        }
    }
    return l;
}

std::wstring RunFileCommand(EngineKind engine, std::wstring_view path) {
    std::wstring p(path);
    switch (engine) {
        case EngineKind::Oracle:
            return L"@\"" + p + L"\"";
        case EngineKind::MySql:
            for (auto& ch : p)
                if (ch == L'\\') ch = L'/';
            return L"source " + p;
        case EngineKind::Sqlite:
            for (auto& ch : p)
                if (ch == L'\\') ch = L'/';
            return L".read '" + p + L"'";
        case EngineKind::SqlServer:
            // :r reads the file into the batch; GO, typed after it, runs what is left of it
            // (the file's own GOs run their batches as they are read). Issue #123.
            return L":r \"" + p + L"\"\rGO";
    }
    return {};
}

bool IsClientPrompt(std::wstring_view line) {
    while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) line.remove_suffix(1);
    if (line == L"SQL>" || line == L"mysql>" || line == L"sqlite>") return true;
    // sqlcmd numbers the lines of the batch it is reading: "1>" at a fresh prompt (issue #109).
    if (line.size() >= 2 && line.back() == L'>' &&
        std::all_of(line.begin(), line.end() - 1, [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        return true;
    return line.starts_with(L"MariaDB [") && line.ends_with(L"]>");
}

SqlcmdTarget ParseSqlcmdTarget(std::wstring_view text) {
    while (!text.empty() && std::iswspace(text.front())) text.remove_prefix(1);
    while (!text.empty() && std::iswspace(text.back())) text.remove_suffix(1);
    // What may be in each part. Nothing that cmd or the C runtime would read as a separator or
    // a quote, so the arguments never need more than QuoteArgument's plain case.
    auto serverChar = [](wchar_t c) { return std::iswalnum(c) || std::wstring_view(L"._-\\,:()").find(c) != std::wstring_view::npos; };
    auto userChar = [](wchar_t c) { return std::iswalnum(c) || std::wstring_view(L"._-$#").find(c) != std::wstring_view::npos; };
    SqlcmdTarget t;
    const size_t at = text.rfind(L'@');
    const std::wstring_view user = at == std::wstring_view::npos ? std::wstring_view() : text.substr(0, at);
    const std::wstring_view server = at == std::wstring_view::npos ? text : text.substr(at + 1);
    if (server.empty() || (at != std::wstring_view::npos && user.empty())) return {};
    if (!std::all_of(server.begin(), server.end(), serverChar) || !std::all_of(user.begin(), user.end(), userChar)) return {};
    t.server = std::wstring(server);
    t.user = std::wstring(user);
    return t;
}

std::wstring SqlcmdTargetText(const SqlcmdTarget& t) { return t.user.empty() ? t.server : t.user + L"@" + t.server; }

std::wstring SqlcmdArguments(const SqlcmdTarget& t) {
    return L"-S " + QuoteArgument(t.server) + (t.user.empty() ? L" -E" : L" -U " + QuoteArgument(t.user));
}

bool IsSqlcmd(std::wstring_view programPath) {
    const size_t slash = programPath.find_last_of(L"\\/");
    std::wstring name(slash == std::wstring_view::npos ? programPath : programPath.substr(slash + 1));
    for (auto& c : name) c = static_cast<wchar_t>(std::towlower(c));
    return name == L"sqlcmd.exe" || name == L"sqlcmd";
}

bool IsPasswordPrompt(std::wstring_view line) {
    while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) line.remove_suffix(1);
    // ssh's "Enter passphrase for key 'path':" (issue #113).
    if (line.size() > 2 && line.substr(line.size() - 2) == L"':") {
        std::wstring lower(line);
        for (auto& ch : lower) ch = static_cast<wchar_t>(std::towlower(ch));
        if (lower.find(L"passphrase for key '") != std::wstring::npos) return true;
    }
    constexpr std::wstring_view kEnd = L"password:";
    if (line.size() < kEnd.size()) return false;
    const std::wstring_view tail = line.substr(line.size() - kEnd.size());
    for (size_t i = 0; i < kEnd.size(); ++i)
        if (std::towlower(tail[i]) != kEnd[i]) return false;
    return true;
}

SshTarget ParseSshTarget(std::wstring_view text) {
    SshTarget t;
    std::wstring s(text);
    while (!s.empty() && std::iswspace(s.front())) s.erase(s.begin());
    while (!s.empty() && std::iswspace(s.back())) s.pop_back();
    if (s.empty() || s.find_first_of(L" \t\"'") != std::wstring::npos) return {};
    const size_t at = s.rfind(L'@');
    if (at != std::wstring::npos) {
        t.user = s.substr(0, at);
        s = s.substr(at + 1);
        if (t.user.empty()) return {};
    }
    // host:port, or [v6 address]:port; a bare v6 address has colons of its own and no port.
    if (!s.empty() && s.front() == L'[') {
        const size_t close = s.find(L']');
        if (close == std::wstring::npos) return {};
        t.host = s.substr(1, close - 1);
        s = s.substr(close + 1);
        if (!s.empty() && s.front() != L':') return {};
    } else if (s.find(L':') == s.rfind(L':') && s.find(L':') != std::wstring::npos) {
        t.host = s.substr(0, s.find(L':'));
        s = s.substr(s.find(L':'));
    } else {
        t.host = s;
        s.clear();
    }
    if (!s.empty()) {  // ":port"
        const std::wstring digits = s.substr(1);
        if (digits.empty() || digits.size() > 5 || digits.find_first_not_of(L"0123456789") != std::wstring::npos) return {};
        t.port = std::stoi(digits);
        if (t.port < 1 || t.port > 65535) return {};
    }
    if (t.host.empty()) return {};
    return t;
}

std::wstring SshTargetText(const SshTarget& t) {
    if (t.host.empty()) return {};
    const std::wstring host = t.host.find(L':') != std::wstring::npos ? L"[" + t.host + L"]" : t.host;
    return (t.user.empty() ? L"" : t.user + L"@") + host + (t.port == 22 ? L"" : L":" + std::to_wstring(t.port));
}

std::wstring SshArguments(const SshTarget& t) {
    std::wstring a;
    if (t.port != 22) a += L"-p " + std::to_wstring(t.port) + L" ";
    if (!t.keyFile.empty()) a += L"-i " + QuoteArgument(t.keyFile) + L" ";
    return a + (t.user.empty() ? L"" : t.user + L"@") + t.host;
}

SshTarget SshTargetFor(const SshSettings& ssh) {
    SshTarget t;
    if (!ssh.On()) return t;
    t.user = ssh.user;
    t.host = ssh.host;
    t.port = ssh.port;
    if (ssh.auth == SshAuth::Key) t.keyFile = ssh.keyFile;
    return t;
}

bool IsSsh(std::wstring_view path) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name(slash == std::wstring_view::npos ? path : path.substr(slash + 1));
    for (auto& ch : name) ch = static_cast<wchar_t>(std::towlower(ch));
    return name == L"ssh.exe" || name == L"ssh";
}

bool IsSshSecretPrompt(std::wstring_view line) {
    while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) line.remove_suffix(1);
    std::wstring lower(line);
    for (auto& ch : lower) ch = static_cast<wchar_t>(std::towlower(ch));
    constexpr std::wstring_view kPassword = L"'s password:";
    if (lower.size() > kPassword.size() && std::wstring_view(lower).substr(lower.size() - kPassword.size()) == kPassword &&
        lower.find(L'@') != std::wstring::npos)
        return true;
    return lower.rfind(L"enter passphrase for key '", 0) == 0 && lower.size() > 2 && lower.substr(lower.size() - 2) == L"':";
}
}  // namespace sqc::term