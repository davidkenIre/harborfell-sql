#pragma once

// Terminal profiles (issue #37): what "New terminal" can start. Each is a name, a program,
// its arguments and a start folder. The built-in ones are offered only when their program is
// found on this machine; the user adds their own in Settings.
//
// Pure: finding a program on PATH is the UI's (SearchPathW), so the tests check the list, the
// command line and the folder rules without touching the file system.

#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"

namespace sqc::term {

struct Profile {
    std::wstring name;
    std::wstring program;    // a bare name looked up on PATH ("pwsh.exe"), or a full path
    std::wstring arguments;  // as typed: passed through unchanged
    std::wstring folder;     // empty = the connection's git folder, else the user's home
    bool database = false;   // a database client (drawn with the database icon)
    bool builtIn = false;
    // Built-in only. Looked for before `program`: another program on PATH and a path relative
    // to its folder (Git Bash: git.exe on PATH is in Git\cmd, and bash.exe is in Git\bin, which
    // is often not on PATH - issue #108).
    std::wstring besideProgram, besideRelative;
    // Built-in only. Also looked for, in order, when `program` is not found: an npm install of
    // a CLI is a .cmd wrapper where the native installer's is an .exe (issues #106, #107).
    std::vector<std::wstring> alternatives;
};

// Where the built-in profiles look besides PATH.
struct KnownFolders {
    std::wstring system;        // System32: Windows PowerShell and cmd.exe live there whatever PATH says
    std::wstring programFiles;  // %ProgramFiles%: Git for Windows' machine-wide install
    std::wstring localAppData;  // %LOCALAPPDATA%: Git for Windows' per-user install (Programs\Git)
};

// The built-in profiles, in menu order.
std::vector<Profile> BuiltInProfiles(const KnownFolders& folders);

// One argument quoted the way CommandLineToArgvW and the C runtime read it back: in quotes when
// it holds a space, a tab or a quote (or is empty), with quotes and the backslashes before them
// escaped. A path with spaces ("C:\Program Files\...") is the case that matters here.
std::wstring QuoteArgument(std::wstring_view arg);
// The command line for CreateProcess: the program, quoted, then the arguments as they are.
// A batch file (.cmd, .bat - an npm install's wrapper) is not a program CreateProcess can start
// on its own, so it goes to cmdExe: `"cmd.exe" /d /s /c ""wrapper.cmd" args"` (/s takes the
// outer quotes off and runs the rest as written; /d skips the user's AutoRun commands).
std::wstring CommandLine(std::wstring_view programPath, std::wstring_view arguments,
                         std::wstring_view cmdExe = L"cmd.exe");
bool IsBatchFile(std::wstring_view path);

// Where the terminal starts: the profile's own folder, else the connection's git folder, else
// home.
std::wstring StartFolder(const Profile& p, std::wstring_view gitFolder, std::wstring_view home);

// A database client started already logged in to a connection (issue #38): SQL*Plus for
// Oracle, mysql for MySQL, sqlite3 for SQLite, sqlcmd for SQL Server (issue #123).
//
// The password is never on the command line, which every process on the machine can read
// from the process list (wmic, Task Manager's Command line column). Nor is it in the
// environment: MYSQL_PWD would work for mysql, but MySQL 8 deprecates it and the environment
// is readable by the user's other processes too. Both clients ask for it themselves when it
// is left off ("Enter password:"), so the app types it in at that prompt, once, as a person
// would (IsPasswordPrompt). One way for both clients, and the password goes only where it is
// asked for.
struct ClientLaunch {
    std::wstring clientName;               // "SQL*Plus", for the menu: "Open in SQL*Plus"
    std::vector<std::wstring> programs;    // looked for in order: the first found on PATH runs
    std::wstring arguments;
    bool typePassword = false;             // type the connection's password at the client's prompt
};
// Empty clientName when the engine has no client to start (never, today).
ClientLaunch ConnectedClient(const ConnectionProfile& c);

// The client is asking for the password: the line the cursor is on ends "password:" (SQL*Plus
// and mysql both say "Enter password: ", ssh "user@host's password: "), or is ssh asking for a
// key's passphrase ("Enter passphrase for key 'C:\...\id_ed25519': ", issue #113).
bool IsPasswordPrompt(std::wstring_view cursorLine);

// Running a script file in the client (issue #40): what to type at its prompt. SQL*Plus:
// @"file" (quoted, so a path with spaces works). mysql: source file, with forward slashes,
// because the client reads the rest of the line as the name, quotes and all, and a backslash
// there is an escape. sqlite3: .read 'file'. sqlcmd: :r "file", then GO on a line of its own
// (the "\r" between them is the Enter that ends the first line).
std::wstring RunFileCommand(EngineKind engine, std::wstring_view path);

// The client is at its prompt, ready for a command: the cursor's line is "SQL>", "mysql>",
// "MariaDB [schema]>", "sqlite>" or sqlcmd's "1>", nothing typed after it.
bool IsClientPrompt(std::wstring_view cursorLine);

// sqlcmd (issue #109). It has no "start without connecting" mode like SQL*Plus /nolog: with no
// -S it logs in to a default instance on this machine at once, and without one prints three
// ODBC errors and exits. So the built-in profile, for a server the app has no connection to,
// asks for one, written as the app names connections (a connection's own sqlcmd, logged in,
// is ConnectedClient - issue #123):
//   server        Windows authentication (-E)
//   user@server   a SQL Server login (-U); sqlcmd asks for the password itself, never -P,
//                 which every process on the machine could read from the command line
// The last one that reached sqlcmd's prompt is remembered for the next sqlcmd.
struct SqlcmdTarget {
    std::wstring server;  // host, host\instance, host,port, tcp:host,port, (localdb)\name
    std::wstring user;    // empty = Windows authentication
};
// Empty server when the text is not one: blank, a space or quote in it, an empty part.
SqlcmdTarget ParseSqlcmdTarget(std::wstring_view text);
std::wstring SqlcmdTargetText(const SqlcmdTarget& t);  // back to "user@server" / "server"
std::wstring SqlcmdArguments(const SqlcmdTarget& t);   // -S server -E, or -S server -U user
bool IsSqlcmd(std::wstring_view programPath);          // the file is sqlcmd.exe

// SSH (issue #113): a shell on a server through Windows' own OpenSSH client, as the tunnel
// (issue #94) uses. The built-in profile, like sqlcmd, needs somewhere to go: the current
// connection's instance's SSH server with its saved user, port and key, or a host typed in as
// [user@]host[:port], the last of which is remembered. A password or a key's passphrase saved
// with the instance is typed at ssh's prompt, never put on the command line; a typed host's
// password the user types themselves.
struct SshTarget {
    std::wstring user;  // empty: ssh's own default, the Windows user name
    std::wstring host;
    int port = 22;
    std::wstring keyFile;  // -i; empty: the agent's keys, or ssh's default ones
};
// Empty host when the text is not one: blank, a space or quote in it, a bad port.
SshTarget ParseSshTarget(std::wstring_view text);
std::wstring SshTargetText(const SshTarget& t);  // back to user@host, with :port when not 22
std::wstring SshArguments(const SshTarget& t);   // [-p port] [-i "key"] [user@]host
SshTarget SshTargetFor(const SshSettings& ssh);  // an instance's tunnel settings, as a shell target
bool IsSsh(std::wstring_view programPath);       // the file is ssh.exe
// ssh's own secret prompts only: "user@host's password:" and "Enter passphrase for key '...':".
// Stricter than IsPasswordPrompt, because the saved secret waits for its prompt for a while,
// and once signed in the shell is the server's: passwd's "Current password:" must not get it.
bool IsSshSecretPrompt(std::wstring_view cursorLine);

}  // namespace sqc::term
