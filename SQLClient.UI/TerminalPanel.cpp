// The terminal (issue #36): console programs hosted under ConPTY, shown as tabs of the editor's
// bottom dock after Messages, and drawn here from their sqc::term::Screen.
//
// Keys: while a terminal has the keyboard it gets nearly all of them, ahead of the app's own
// shortcuts - F5, Ctrl+N, Escape mean what they mean to the program, as in Windows Terminal.
// Characters come from WM_CHAR (so keyboard layouts and dead keys work, and Ctrl+letter arrives
// as its control code); the keys that make no character (arrows, Home, F-keys) are turned into
// their xterm sequences in TerminalKey. Click outside the terminal to give the keyboard back.

#include <algorithm>
#include <cmath>
#include <cwctype>

#include "App.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "TerminalProfiles.h"
#include "Text.h"

namespace {

// Where a profile's program is: a full path as it is, if the file is there; a bare name on PATH
// (SearchPathW also looks in the app's folder and System32 first, as CreateProcess would).
std::wstring FindProgram(const std::wstring& program) {
    if (program.find_first_not_of(L" \t") == std::wstring::npos) return {};
    if (program.find_first_of(L"\\/:") != std::wstring::npos) {
        const DWORD a = GetFileAttributesW(program.c_str());
        return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) ? program : std::wstring();
    }
    wchar_t path[MAX_PATH] = {};
    return SearchPathW(nullptr, program.c_str(), L".exe", MAX_PATH, path, nullptr) ? std::wstring(path) : std::wstring();
}

std::wstring SystemFolder() {
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    return sys;
}

std::wstring EnvFolder(const wchar_t* name) {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
    return n > 0 && n < MAX_PATH ? std::wstring(buf) : std::wstring();
}

sqc::term::KnownFolders Folders() {
    return {SystemFolder(), EnvFolder(L"ProgramFiles"), EnvFolder(L"LOCALAPPDATA")};
}

// A built-in profile's program (issues #106-#108): beside another program on PATH, then its own
// program, then its alternatives - the first that is there.
std::wstring FindProfileProgram(const sqc::term::Profile& p) {
    if (!p.besideProgram.empty()) {
        if (const std::wstring other = FindProgram(p.besideProgram); !other.empty()) {
            const std::wstring joined = other.substr(0, other.find_last_of(L'\\') + 1) + p.besideRelative;
            wchar_t full[MAX_PATH] = {};
            if (GetFullPathNameW(joined.c_str(), MAX_PATH, full, nullptr))
                if (std::wstring found = FindProgram(full); !found.empty()) return found;
        }
    }
    if (std::wstring found = FindProgram(p.program); !found.empty()) return found;
    for (const auto& alt : p.alternatives)
        if (std::wstring found = FindProgram(alt); !found.empty()) return found;
    return {};
}

std::wstring CmdExe() { return SystemFolder() + L"\\cmd.exe"; }

std::wstring HomeFolder() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH);
    return n > 0 && n < MAX_PATH ? std::wstring(buf) : std::wstring();
}

std::string Utf8(char32_t ch) {
    std::string s;
    if (ch < 0x80) {
        s += static_cast<char>(ch);
    } else if (ch < 0x800) {
        s += static_cast<char>(0xC0 | (ch >> 6));
        s += static_cast<char>(0x80 | (ch & 0x3F));
    } else if (ch < 0x10000) {
        s += static_cast<char>(0xE0 | (ch >> 12));
        s += static_cast<char>(0x80 | ((ch >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (ch & 0x3F));
    } else {
        s += static_cast<char>(0xF0 | (ch >> 18));
        s += static_cast<char>(0x80 | ((ch >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((ch >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (ch & 0x3F));
    }
    return s;
}

// Cell metrics for the monospaced font, measured once per frame size (cheap: one layout).
struct Metrics {
    float cellW = 8, lineH = 17;
};
Metrics Measure(Ui& ui) {
    Metrics m;
    m.cellW = ui.Measure(L"MMMMMMMMMMMMMMMMMMMM", Font::Mono) / 20.0f;
    m.lineH = std::ceil(ui.MeasureHeight(L"M", Font::Mono, 1000));
    return m;
}

constexpr float kPad = 6;

}  // namespace

Id TerminalId(const Terminal& term) { return MakeId("terminal", term.id); }

Terminal* App::ShownTerminal() {
    if (shownTerminal < 0 || shownTerminal >= static_cast<int>(terminals.size())) {
        shownTerminal = -1;
        return nullptr;
    }
    return terminals[shownTerminal].get();
}

bool App::TerminalFocused() {
    // Not under a menu or a dialog: their Enter must not also reach the program as WM_CHAR.
    if (menu_.open || dialog_.open) return false;
    const Terminal* t = page == Page::Editor ? ShownTerminal() : nullptr;
    return t && ui.focus == TerminalId(*t);
}

int App::RunningTerminals() const {
    int n = 0;
    for (const auto& t : terminals)
        if (t->session && !t->exited) ++n;
    return n;
}

std::vector<App::TerminalChoice> App::TerminalChoices() const {
    // Looked for each time the menu opens - a dozen or so SearchPath calls - so a client
    // installed while the app is running is offered without a restart.
    std::vector<TerminalChoice> out;
    for (const auto& p : sqc::term::BuiltInProfiles(Folders()))
        if (std::wstring path = FindProfileProgram(p); !path.empty()) out.push_back({p, path});
    for (const auto& p : settings.terminalProfiles)
        if (!sqc::IsBlank(p.name) || !sqc::IsBlank(p.program)) out.push_back({p, FindProgram(p.program)});
    return out;
}

void App::NewTerminal() {
    const auto choices = TerminalChoices();
    if (choices.empty() || choices.front().path.empty()) {
        ShowMessage(L"No terminal to open", L"Neither PowerShell nor the Command Prompt was found on this machine.");
        return;
    }
    NewTerminal(choices.front());
}

void App::ShowTerminalMenu(const Rect& anchor) {
    std::vector<MenuItem> items;
    // Issue #38: first, the connection's own client, logged in - the one a database user most
    // often wants, where an unconnected SQL*Plus below would need the connect string typed.
    if (Connected()) {
        items.push_back(ConnectedClientItem(current));
        // Issue #40: the editor's tab, run as a script there.
        if (ActiveDoc())
            items.push_back({L"Run this tab in " + sqc::term::ConnectedClient(current).clientName, {}, false, true,
                             [this] { RunTabInClient(); }});
        items.push_back(MenuItem::Separator());
    }
    bool customs = false;
    for (const auto& c : TerminalChoices()) {
        if (!c.profile.builtIn && !customs) {
            items.push_back(MenuItem::Separator());  // the user's own, after the built-in ones
            customs = true;
        }
        const std::wstring name = sqc::IsBlank(c.profile.name) ? shell::FileName(c.profile.program) : c.profile.name;
        // Issue #109: the built-in sqlcmd says which server it will log in to, and offers
        // another; with none remembered it asks first.
        if (c.profile.builtIn && sqc::term::IsSqlcmd(c.profile.program)) {
            const bool known = !sqc::term::ParseSqlcmdTarget(settings.sqlcmdServer).server.empty();
            items.push_back({name, known ? settings.sqlcmdServer : shell::FileName(c.path), false, true,
                             [this, c] { NewSqlcmd(c, false); }});
            if (known) items.push_back({L"sqlcmd on another server\u2026", {}, false, true, [this, c] { NewSqlcmd(c, true); }});
            continue;
        }
        // Issue #113: SSH to the connection's own SSH server, with the instance's user, port and
        // key; else, or as well, to the last host typed; and to another.
        if (c.profile.builtIn && sqc::term::IsSsh(c.profile.program)) {
            if (c.path.empty()) {
                items.push_back({name, L"OpenSSH Client not installed", false, false, [] {}});
                continue;
            }
            if (Connected() && current.ssh.On()) {
                const sqc::term::SshTarget target = sqc::term::SshTargetFor(current.ssh);
                const std::wstring secret = current.ssh.auth == sqc::SshAuth::Agent ? std::wstring() : current.ssh.secret;
                items.push_back({L"SSH to " + current.ssh.host, sqc::term::SshTargetText(target), false, true,
                                 [this, c, target, secret] { NewSsh(c, target, secret, false); }});
            }
            const sqc::term::SshTarget last = sqc::term::ParseSshTarget(settings.sshTerminalHost);
            if (!last.host.empty())
                items.push_back({name, settings.sshTerminalHost, false, true, [this, c, last] { NewSsh(c, last, {}, false); }});
            items.push_back({last.host.empty() && !(Connected() && current.ssh.On()) ? name + L"\u2026" : L"SSH to another host\u2026",
                             last.host.empty() ? shell::FileName(c.path) : std::wstring(), false, true,
                             [this, c] { NewSsh(c, {}, {}, true); }});
            continue;
        }
        items.push_back({name, c.path.empty() ? L"not found" : shell::FileName(c.path), false, !c.path.empty(),
                         [this, c] { NewTerminal(c); }});
    }
    items.push_back(MenuItem::Separator());
    items.push_back({L"Terminal profiles\u2026", {}, false, true, [this] { Navigate(Page::Settings); }});
    ShowMenu(std::move(items), &anchor);
}

void App::NewTerminal(const TerminalChoice& choice) {
    auto term = std::make_unique<Terminal>();
    term->id = nextTerminalId_++;
    term->name = sqc::IsBlank(choice.profile.name) ? shell::FileName(choice.profile.program) : choice.profile.name;
    term->database = choice.profile.database;
    const std::wstring command = sqc::term::CommandLine(choice.path, choice.profile.arguments, CmdExe());
    // The start folder: the profile's, else the connection's git folder - where its code is -
    // else the user's home, as Windows Terminal starts.
    const std::wstring folder = sqc::term::StartFolder(choice.profile, git.folder, HomeFolder());
    term->sqlcmd = sqc::term::IsSqlcmd(choice.path);  // a user's own sqlcmd profile gets the hint too
    StartTerminal(std::move(term), command, folder);
}

void App::NewSqlcmd(const TerminalChoice& choice, bool askServer) {
    auto start = [this, choice](const sqc::term::SqlcmdTarget& target) {
        auto term = std::make_unique<Terminal>();
        term->id = nextTerminalId_++;
        term->name = L"sqlcmd " + sqc::term::SqlcmdTargetText(target);
        term->database = true;
        term->sqlcmd = true;
        term->sqlcmdServer = sqc::term::SqlcmdTargetText(target);
        StartTerminal(std::move(term), sqc::term::CommandLine(choice.path, sqc::term::SqlcmdArguments(target), CmdExe()),
                      sqc::term::StartFolder(choice.profile, git.folder, HomeFolder()));
    };
    const sqc::term::SqlcmdTarget known = sqc::term::ParseSqlcmdTarget(settings.sqlcmdServer);
    if (!askServer && !known.server.empty()) {
        start(known);
        return;
    }
    Prompt(L"sqlcmd on which server?",
           L"A server signs in with your Windows login. For a SQL Server login, put the user first: user@server "
           L"(sqlcmd then asks for the password).\n\nServer is a host, host\\instance or host,port.",
           settings.sqlcmdServer, L"server, or user@server", L"Open", [this, start](std::wstring text) {
               const sqc::term::SqlcmdTarget target = sqc::term::ParseSqlcmdTarget(text);
               if (target.server.empty()) {
                   ShowMessage(L"That isn't a server sqlcmd can use",
                               L"Type a server name (dbhost, dbhost\\SQLEXPRESS, dbhost,1433), or user@server for a SQL Server "
                               L"login. No spaces or quotes.");
                   return;
               }
               start(target);
           });
}

void App::NewSsh(const TerminalChoice& choice, sqc::term::SshTarget target, std::wstring secret, bool askHost) {
    if (askHost) {
        Prompt(L"SSH to which host?",
               L"user@host, or host to sign in as your Windows user name. Add :port for a port other than 22.\n\n"
               L"ssh asks for the password itself, in the terminal; a key in the SSH agent, or ssh's default key, "
               L"is used without asking.",
               settings.sshTerminalHost, L"user@host", L"Open", [this, choice](std::wstring text) {
                   const sqc::term::SshTarget t = sqc::term::ParseSshTarget(text);
                   if (t.host.empty()) {
                       ShowMessage(L"That isn't a host ssh can use",
                                   L"Type a host name or address, optionally with the user first (deploy@dbserver) and a port "
                                   L"after (dbserver:2222). No spaces or quotes.");
                       return;
                   }
                   settings.sshTerminalHost = sqc::term::SshTargetText(t);
                   settings.Save();
                   NewSsh(choice, t, {}, false);
               });
        return;
    }
    auto term = std::make_unique<Terminal>();
    term->id = nextTerminalId_++;
    term->name = L"ssh " + sqc::term::SshTargetText(target);
    term->ssh = true;
    if (!secret.empty()) {
        // As the database clients' passwords (issue #38): typed once, at the prompt, and
        // forgotten after 30 seconds - long enough to answer a first host-key question.
        term->typePassword = true;
        term->pendingPassword = std::move(secret);
        term->passwordUntil = GetTickCount64() + 30000;
    }
    FileLog::Write(L"Terminal: ssh to %s", sqc::term::SshTargetText(target).c_str());
    StartTerminal(std::move(term), sqc::term::CommandLine(choice.path, sqc::term::SshArguments(target), CmdExe()),
                  sqc::term::StartFolder(choice.profile, git.folder, HomeFolder()));
}

// Issue #105: Copilot's sign-in is its own CLI's ("copilot login", the command ACP's
// initialize names for it), run where the user can answer it: a terminal tab. The app never
// sees the GitHub credential; the CLI keeps it.
void App::CopilotSignIn() {
    if (copilotPath.empty()) copilotPath = sqc::FindCopilot();
    if (copilotPath.empty()) {
        ShowMessage(L"The GitHub Copilot CLI isn't installed", L"Install it (winget install GitHub.Copilot), then sign in.");
        return;
    }
    auto term = std::make_unique<Terminal>();
    term->id = nextTerminalId_++;
    term->name = L"copilot login";
    FileLog::Write(L"Terminal: copilot login");
    StartTerminal(std::move(term), sqc::term::CommandLine(copilotPath, L"login", CmdExe()), HomeFolder());
}

MenuItem App::ConnectedClientItem(const sqc::ConnectionProfile& profile) {
    const sqc::term::ClientLaunch launch = sqc::term::ConnectedClient(profile);
    std::wstring path;
    for (const auto& p : launch.programs)
        if (path = FindProgram(p); !path.empty()) break;
    // Not found: listed anyway, disabled, so the user learns the app can do this once the
    // client is installed (Oracle Instant Client's SQL*Plus package, the MySQL shell tools).
    return {L"Open in " + launch.clientName, path.empty() ? launch.programs.front() + L" not found" : profile.name, false,
            !path.empty(), [this, profile] { OpenConnectedClient(profile); }};
}

void App::OpenConnectedClient(const sqc::ConnectionProfile& given, std::wstring thenRun, bool confirmed) {
    // Issue #123: sqlcmd for the connection in use opens in the database it has switched to
    // (issue #117), not the one the connection starts in.
    sqc::ConnectionProfile profile = given;
    if (profile.engine == sqc::EngineKind::SqlServer && Connected() && profile.id == current.id && !ws_->databaseName.empty())
        profile.schema = ws_->databaseName;
    const sqc::term::ClientLaunch launch = sqc::term::ConnectedClient(profile);
    std::wstring path;
    for (const auto& p : launch.programs)
        if (path = FindProgram(p); !path.empty()) break;
    if (path.empty()) {
        ShowMessage(launch.clientName + L" isn't installed",
                    L"Harborfell SQL looks for " + launch.programs.front() + L" on PATH, and didn't find it there.");
        return;
    }
    auto start = [this, profile, launch, path, thenRun] {
        auto term = std::make_unique<Terminal>();
        term->id = nextTerminalId_++;
        term->name = profile.name;
        term->database = true;
        term->environment = profile.environment;
        term->connectionId = profile.id;
        term->typePassword = launch.typePassword;
        if (launch.typePassword) {
            term->pendingPassword = profile.password;
            // Long enough for a slow listener or a first DNS lookup; the prompt comes before any
            // network wait in both clients, so this is generous.
            term->passwordUntil = GetTickCount64() + 30000;
        }
        if (!thenRun.empty()) {
            term->pendingCommand = thenRun;
            term->commandUntil = GetTickCount64() + 60000;
        }
        // In the connection's git folder, where its scripts are - @script in SQL*Plus and
        // SOURCE in mysql then find them by their relative paths.
        StartTerminal(std::move(term), sqc::term::CommandLine(path, launch.arguments),
                      sqc::term::StartFolder({}, profile.gitFolder, HomeFolder()));
    };
    // Production asks first, as running DML there does (issue #9): what is typed into the
    // client goes straight to the server, past every check the editor makes.
    if (!confirmed && settings.confirmProduction && profile.environment == sqc::Environment::Production) {
        Confirm(L"Open a terminal on Production?",
                launch.clientName + L" will be logged in to " + profile.name +
                    L", a Production connection.\n\nWhat you type there runs at once: Harborfell SQL can't ask before a change, "
                    L"as it does in the editor.",
                L"Open", true, start);
        return;
    }
    start();
}

void App::ShowConnectionMenu(const sqc::ConnectionProfile& profile, const Rect* anchor) {
    std::vector<MenuItem> items;
    items.push_back(ConnectedClientItem(profile));
    items.push_back(MenuItem::Separator());
    const std::wstring id = profile.id;
    items.push_back({L"Edit connection\u2026", {}, false, !id.empty(), [this, id] { OpenConnections(id); }});
    ShowMenu(std::move(items), anchor);
}

void App::StartTerminal(std::unique_ptr<Terminal> term, const std::wstring& command, const std::wstring& folder) {
    term->command = command;
    term->folder = folder;
    term->screen.SetScrollbackLimit(static_cast<size_t>(settings.terminalScrollback));
    std::wstring error;
    // A first size; the panel resizes it to fit on the first frame it is drawn.
    term->session = TerminalSession::Start(command, folder, term->screen.Cols(), term->screen.Rows(), hwnd_, term->id, error);
    if (!term->session) {
        FileLog::Write(L"Terminal failed to start: %s", error.c_str());
        ShowMessage(L"The terminal didn't start", error);
        return;
    }
    terminals.push_back(std::move(term));
    shownTerminal = static_cast<int>(terminals.size()) - 1;
    ui.ClaimFocus(TerminalId(*terminals.back()));
    Navigate(Page::Editor);
    Invalidate();
}

void App::CloseTerminal(size_t index) {
    if (index >= terminals.size()) return;
    auto close = [this, id = terminals[index]->id] {
        for (size_t i = 0; i < terminals.size(); ++i) {
            if (terminals[i]->id != id) continue;
            terminals.erase(terminals.begin() + i);  // the session's destructor ends the program
            if (shownTerminal >= static_cast<int>(terminals.size())) shownTerminal = static_cast<int>(terminals.size()) - 1;
            if (terminals.empty()) {
                shownTerminal = -1;
                terminalMaximized = false;
            }
            Invalidate();
            return;
        }
    };
    const Terminal& t = *terminals[index];
    if (t.exited || !t.session) {
        close();
        return;
    }
    Confirm(L"End this terminal?", t.name + L" is still running. Closing the tab ends it, and anything it is running.", L"End it", true,
            close);
}

void App::OnTerminalEvents(uint64_t id) {
    for (auto& tp : terminals) {
        Terminal& t = *tp;
        if (t.id != id || !t.session) continue;
        const std::string out = t.session->TakeOutput();
        if (!out.empty()) {
            t.screen.Feed(out);
            const std::string replies = t.screen.TakeReplies();
            if (!replies.empty()) t.session->Write(replies);
        }
        // Issue #38: the client's password prompt, answered once with the connection's password.
        // Only the line the cursor is on, so "password:" in a banner further up is not taken for it.
        if (t.passwordUntil != 0) {
            if (GetTickCount64() > t.passwordUntil) {
                SecureZeroMemory(t.pendingPassword.data(), t.pendingPassword.size() * sizeof(wchar_t));
                t.pendingPassword.clear();
                t.passwordUntil = 0;
            } else if (const std::wstring line = sqc::term::Screen::RowText(t.screen.Line(t.screen.CursorRow()));
                       t.ssh ? sqc::term::IsSshSecretPrompt(line) : sqc::term::IsPasswordPrompt(line)) {
                std::string bytes = sqc::Narrow(t.pendingPassword) + "\r";
                t.session->Write(bytes);
                SecureZeroMemory(bytes.data(), bytes.size());
                SecureZeroMemory(t.pendingPassword.data(), t.pendingPassword.size() * sizeof(wchar_t));
                t.pendingPassword.clear();
                t.passwordUntil = 0;
            }
        }
        // Issue #40: the script to run, once the client is logged in and at its prompt - not
        // before, or SQL*Plus would read "@file" as the password. Given up after a minute (a
        // failed login), saying so, rather than typed later into something else.
        if (t.commandUntil != 0 && t.passwordUntil == 0) {
            if (GetTickCount64() > t.commandUntil) {
                t.screen.Feed("\r\n\x1b[90m[Not run: " + sqc::Narrow(t.pendingCommand) + " - the client never came to its prompt.]\x1b[0m\r\n");
                t.pendingCommand.clear();
                t.commandUntil = 0;
            } else if (sqc::term::IsClientPrompt(sqc::term::Screen::RowText(t.screen.Line(t.screen.CursorRow())))) {
                t.session->Write(sqc::Narrow(t.pendingCommand) + "\r");
                t.pendingCommand.clear();
                t.commandUntil = 0;
            }
        }
        // Issue #109: sqlcmd at its "1>" prompt has logged in, so its server is the one to start
        // the next sqlcmd on. Only then: a server that failed is not remembered.
        if (t.sqlcmd && !t.reachedPrompt && sqc::term::IsClientPrompt(sqc::term::Screen::RowText(t.screen.Line(t.screen.CursorRow())))) {
            t.reachedPrompt = true;
            if (!t.sqlcmdServer.empty() && settings.sqlcmdServer != t.sqlcmdServer) {
                settings.sqlcmdServer = t.sqlcmdServer;
                SaveSettings();
            }
        }
        DWORD code = 0;
        if (!t.exited && t.session->Exited(&code)) {
            t.exited = true;
            // Close the console now: ConPTY holds the output pipe open until it is closed, and
            // the last of the output (and the reader's end) waits on that.
            t.session->ClosePseudoConsole();
            t.screen.Feed("\r\n\x1b[90m[" + std::string("The program ended with exit code ") + std::to_string(code) +
                          ". Close the tab, or open a new terminal.]\x1b[0m\r\n");
            // sqlcmd that never reached its prompt could not log in. Its own errors are ODBC's
            // ("Named Pipes Provider: Could not open a connection"), which don't say that it needs
            // a server named, nor where the app takes one.
            // What to do says what the + menu shows now: "sqlcmd on another server" is there only
            // once a server has worked, and before that the plain sqlcmd item asks.
            if (t.sqlcmd && !t.reachedPrompt) {
                const bool remembered = !sqc::term::ParseSqlcmdTarget(settings.sqlcmdServer).server.empty();
                std::string what = t.sqlcmdServer.empty()
                                       ? "Give it -S server (with -E or -U user) under Terminal profiles, or use the built-in sqlcmd "
                                         "in the + menu, which asks for the server."
                                   : remembered ? "To try another, choose \"sqlcmd on another server\" in the + menu."
                                                : "To try another, choose sqlcmd in the + menu again: it asks for the server.";
                t.screen.Feed("\x1b[90m[sqlcmd couldn't log in to a server. " + what + "]\x1b[0m\r\n");
            }
            FileLog::Write(L"Terminal %llu ended: exit code %lu", static_cast<unsigned long long>(id), code);
        }
        Invalidate();
        return;
    }
}

bool App::TerminalKey(UINT key) {
    Terminal* t = ShownTerminal();
    if (!t || !t->session) return false;
    const bool ctrl = ui.in.ctrl, shift = ui.in.shift, alt = GetKeyState(VK_MENU) < 0;
    // Shift+Page Up / Down scroll the view, as in xterm; the program never sees them.
    if (shift && !ctrl && (key == VK_PRIOR || key == VK_NEXT)) {
        if (!t->screen.AlternateScreen()) {
            const int rows = std::max(1, t->screen.Rows() - 1);
            t->scroll = std::clamp(t->scroll + (key == VK_PRIOR ? rows : -rows), 0, static_cast<int>(t->screen.ScrollbackSize()));
        }
        Invalidate();
        return true;
    }
    // xterm's modifier parameter: 1 + Shift 1 + Alt 2 + Ctrl 4. PSReadLine reads Ctrl+Left and
    // Ctrl+Right this way to move a word.
    const int mod = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
    auto cursorKey = [&](char final) {
        if (mod > 1) return "\x1b[1;" + std::to_string(mod) + final;
        return std::string(t->screen.AppCursorKeys() ? "\x1bO" : "\x1b[") + final;
    };
    auto tildeKey = [&](int n) { return "\x1b[" + std::to_string(n) + (mod > 1 ? ";" + std::to_string(mod) : "") + "~"; };
    auto fKey = [&](char final) { return mod > 1 ? "\x1b[1;" + std::to_string(mod) + final : std::string("\x1bO") + final; };
    std::string seq;
    switch (key) {
        case VK_UP: seq = cursorKey('A'); break;
        case VK_DOWN: seq = cursorKey('B'); break;
        case VK_RIGHT: seq = cursorKey('C'); break;
        case VK_LEFT: seq = cursorKey('D'); break;
        case VK_HOME: seq = cursorKey('H'); break;
        case VK_END: seq = cursorKey('F'); break;
        case VK_INSERT: seq = tildeKey(2); break;
        case VK_DELETE: seq = tildeKey(3); break;
        case VK_PRIOR: seq = tildeKey(5); break;
        case VK_NEXT: seq = tildeKey(6); break;
        case VK_F1: seq = fKey('P'); break;
        case VK_F2: seq = fKey('Q'); break;
        case VK_F3: seq = fKey('R'); break;
        case VK_F4:
            if (alt) return false;  // Alt+F4 still closes the app
            seq = fKey('S');
            break;
        case VK_F5: seq = tildeKey(15); break;
        case VK_F6: seq = tildeKey(17); break;
        case VK_F7: seq = tildeKey(18); break;
        case VK_F8: seq = tildeKey(19); break;
        case VK_F9: seq = tildeKey(20); break;
        case VK_F10: seq = tildeKey(21); break;
        case VK_F11: seq = tildeKey(23); break;
        case VK_F12: seq = tildeKey(24); break;
        default:
            // Keys that make a character arrive again as WM_CHAR, and go to the program from
            // there; swallowed here so no shortcut acts on them. Alt combinations go back to
            // Windows (Alt+Space, the menu keys).
            return !alt;
    }
    t->scroll = 0;
    t->session->Write(seq);
    return true;
}

void App::TerminalChar(wchar_t ch) {
    Terminal* t = ShownTerminal();
    if (!t || !t->session || t->exited) return;
    if (const wchar_t swallow = terminalSwallowChar) {
        terminalSwallowChar = 0;
        if (ch == swallow) return;
    }
    char32_t c = ch;
    if (ch >= 0xD800 && ch <= 0xDBFF) {  // the first half of a pair: wait for the second
        terminalSurrogate_ = ch;
        return;
    }
    if (ch >= 0xDC00 && ch <= 0xDFFF) {
        if (!terminalSurrogate_) return;
        c = 0x10000 + ((static_cast<char32_t>(terminalSurrogate_) - 0xD800) << 10) + (ch - 0xDC00);
        terminalSurrogate_ = 0;
    }
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    // Issue #39, as Windows Terminal: Ctrl+C copies when there is a selection, and is the
    // program's interrupt when there is none. Ctrl+Shift+C only ever copies.
    if (c == 0x03 && ctrl && (t->hasSelection || shift)) {
        if (t->hasSelection) TerminalCopy(*t);
        return;
    }
    // Escape clears a selection, and is not sent then: the program did not see the selection.
    if (c == 0x1B && t->hasSelection) {
        t->hasSelection = false;
        Invalidate();
        return;
    }
    // Find is Ctrl+Shift+F, as in Windows Terminal, not Ctrl+F: that is the program's - forward
    // a character in bash and PSReadLine's Emacs mode, a page in less.
    if (c == 0x06 && ctrl && shift) {
        OpenTerminalFind(*t);
        return;
    }
    if (c == 0x16 && ctrl) {
        TerminalPaste(*t);
        return;
    }
    t->hasSelection = false;  // typing ends the selection, as in Windows Terminal
    std::string bytes;
    if (c == 0x08) {
        bytes = "\x7f";  // Backspace sends DEL, as every modern terminal does; Ctrl+Backspace sends BS
    } else if (c == 0x7F) {
        bytes = "\x08";
    } else {
        bytes = Utf8(c);
    }
    t->scroll = 0;
    t->session->Write(bytes);
}

// --- Copy, paste, find, rename, restart and links (issue #39) ---

namespace {

Terminal* TerminalById(App& app, uint64_t id) {
    for (auto& t : app.terminals)
        if (t->id == id) return t.get();
    return nullptr;
}

int TerminalIndexOf(const App& app, uint64_t id) {
    for (size_t i = 0; i < app.terminals.size(); ++i)
        if (app.terminals[i]->id == id) return static_cast<int>(i);
    return -1;
}

// Scrolls so the current match is in view, halfway down when it was out of it.
void RevealMatch(Terminal& t) {
    if (t.match < 0 || t.match >= static_cast<int>(t.matches.size())) return;
    const sqc::term::Screen& s = t.screen;
    const int64_t index = static_cast<int64_t>(t.matches[t.match].line) - static_cast<int64_t>(s.TopLineNumber());
    const int history = static_cast<int>(s.History());
    const int first = history - t.scroll;
    if (index >= first && index < first + s.Rows()) return;
    t.scroll = std::clamp(history - static_cast<int>(index - s.Rows() / 2), 0, history);
}

// What a Ctrl+click on a path opens in the editor; anything else is shown in Explorer.
bool IsScriptFile(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || path.find_first_of(L"\\/", dot) != std::wstring::npos) return false;
    std::wstring ext = path.substr(dot + 1);
    for (auto& ch : ext) ch = static_cast<wchar_t>(std::towlower(ch));
    static const wchar_t* kExtensions[] = {L"sql", L"pks", L"pkb", L"pls", L"plb", L"prc", L"fnc", L"trg",
                                           L"vw",  L"tps", L"tpb", L"ddl", L"dml", L"txt", L"log", L"lst"};
    for (const wchar_t* e : kExtensions)
        if (ext == e) return true;
    return false;
}

}  // namespace

void App::TerminalCopy(Terminal& t) {
    const std::wstring text = sqc::term::SelectedText(t.screen, t.selAnchor, t.selCaret);
    if (!text.empty()) SetClipboardText(text);
    t.hasSelection = false;  // as Windows Terminal: the copy is the selection's end
    Invalidate();
}

void App::TerminalPaste(Terminal& t) {
    if (!t.session || t.exited) return;
    // Line breaks go as Enter (CR). A program that asked for bracketed paste is told where the
    // paste starts and ends, so a multi-line paste is not run line by line as it arrives.
    const std::wstring text = GetClipboardText(false);
    std::wstring normal;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') continue;
        normal += text[i] == L'\n' ? L'\r' : text[i];
    }
    if (normal.empty()) return;
    const uint64_t id = t.id;
    auto paste = [this, id, normal] {
        Terminal* x = TerminalById(*this, id);
        if (!x || !x->session || x->exited) return;
        std::string bytes = sqc::Narrow(normal);
        if (x->screen.BracketedPaste()) bytes = "\x1b[200~" + bytes + "\x1b[201~";
        x->hasSelection = false;
        x->scroll = 0;
        x->session->Write(bytes);
        Invalidate();
    };
    // A database client has no bracketed paste, and runs each line as it arrives: several lines
    // pasted into SQL*Plus are a script, run then and there, statement by statement. That asks
    // first (Windows Terminal asks for any multi-line paste); a shell's paste does not.
    const size_t breaks = static_cast<size_t>(std::count(normal.begin(), normal.end(), L'\r'));
    const size_t lines = breaks + (normal.back() == L'\r' ? 0 : 1);
    if (t.database && lines > 1 && !t.screen.BracketedPaste()) {
        std::wstring preview;
        size_t shown = 0, start = 0;
        while (start < normal.size() && shown < 6) {
            size_t end = normal.find(L'\r', start);
            if (end == std::wstring::npos) end = normal.size();
            std::wstring line = normal.substr(start, std::min<size_t>(end - start, 100));
            preview += (shown ? L"\n" : L"") + line;
            ++shown;
            start = end + 1;
        }
        if (lines > shown) preview += L"\n\u2026";
        Confirm(L"Paste " + std::to_wstring(lines) + L" lines into " + t.name + L"?",
                L"Each line runs as it arrives, one after another, as a script would.\n\n" + preview, L"Paste", false, paste);
        return;
    }
    paste();
}

void App::OpenTerminalFind(Terminal& t) {
    t.findOpen = true;
    // A selection on one line is what to look for, as in most editors.
    if (t.hasSelection && t.selAnchor.line == t.selCaret.line) {
        const std::wstring sel = sqc::term::SelectedText(t.screen, t.selAnchor, t.selCaret);
        if (!sqc::IsBlank(sel)) t.findText = sel;
    }
    t.findState = {};
    t.findState.anchor = 0;
    t.findState.caret = t.findText.size();
    t.matchedText = L"\x1f";  // not any text: search again when the bar opens
    ui.ClaimFocus(MakeId("terminal.find", t.id));
    Invalidate();
}

void App::FindInTerminal(Terminal& t, int step) {
    const int n = static_cast<int>(t.matches.size());
    if (n == 0) return;
    t.match = t.match < 0 ? n - 1 : ((t.match + step) % n + n) % n;
    RevealMatch(t);
    Invalidate();
}

void App::FinishRenameTerminal(Terminal& t, bool keep) {
    if (keep) {
        std::wstring name = t.renameText;
        const size_t a = name.find_first_not_of(L" \t"), b = name.find_last_not_of(L" \t");
        name = a == std::wstring::npos ? std::wstring() : name.substr(a, b - a + 1);
        if (!name.empty() && name != t.name) {
            t.name = name;
            t.renamed = true;
        }
    }
    t.renaming = false;
    if (ui.IsFocused(MakeId("term.rename", t.id))) ui.ClaimFocus(TerminalId(t));
    Invalidate();
}

bool App::TerminalOverlayKey(UINT key) {
    if (page != Page::Editor) return false;
    for (auto& tp : terminals) {
        Terminal& t = *tp;
        if (t.renaming && ui.IsFocused(MakeId("term.rename", t.id))) {
            if (key == VK_RETURN || key == VK_ESCAPE) {
                terminalSwallowChar = key == VK_RETURN ? L'\r' : L'\x1b';
                FinishRenameTerminal(t, key == VK_RETURN);
                return true;
            }
            return false;
        }
        if (t.findOpen && ui.IsFocused(MakeId("terminal.find", t.id))) {
            if (key == VK_RETURN || key == VK_F3) {
                // Enter goes back through the output, newest first; Shift goes forward again.
                FindInTerminal(t, ui.in.shift ? 1 : -1);
                return true;
            }
            if (key == VK_ESCAPE) {
                terminalSwallowChar = L'\x1b';
                t.findOpen = false;
                t.matches.clear();
                t.match = -1;
                ui.ClaimFocus(TerminalId(t));
                Invalidate();
                return true;
            }
            return false;
        }
    }
    return false;
}

void App::StartRenameTerminal(size_t index) {
    if (index >= terminals.size()) return;
    Terminal& t = *terminals[index];
    t.renaming = true;
    t.renameText = t.name;
    t.renameState = {};
    t.renameState.anchor = 0;
    t.renameState.caret = t.renameText.size();
    ui.ClaimFocus(MakeId("term.rename", t.id));
    Invalidate();
}

void App::RestartTerminal(size_t index) {
    if (index >= terminals.size()) return;
    const uint64_t id = terminals[index]->id;
    auto restart = [this, id] {
        Terminal* tp = TerminalById(*this, id);
        if (!tp) return;
        Terminal& t = *tp;
        t.session.reset();  // ends the program, if it is still running
        t.screen = sqc::term::Screen(t.screen.Cols(), t.screen.Rows(), static_cast<size_t>(settings.terminalScrollback));
        t.exited = false;
        t.reachedPrompt = false;  // issue #109: the restarted sqlcmd logs in again
        t.scroll = 0;
        t.selecting = t.hasSelection = false;
        t.matches.clear();
        t.match = -1;
        t.matchedText.clear();
        t.pendingPassword.clear();
        t.passwordUntil = 0;
        if (t.typePassword) {
            // The connection's password as it is now: from its open workspace (what was typed
            // to connect, if it is not saved), else the saved profile. Neither: the client asks.
            const std::wstring* password = nullptr;
            if (Workspace* w = FindWorkspace(t.connectionId)) password = &w->current.password;
            if (!password)
                for (const auto& p : profiles)
                    if (p.id == t.connectionId && p.savePassword) password = &p.password;
            if (password) {
                t.pendingPassword = *password;
                t.passwordUntil = GetTickCount64() + 30000;
            }
        }
        std::wstring error;
        t.session = TerminalSession::Start(t.command, t.folder, t.screen.Cols(), t.screen.Rows(), hwnd_, t.id, error);
        if (!t.session) {
            t.exited = true;
            t.screen.Feed("\x1b[91m" + sqc::Narrow(error) + "\x1b[0m\r\n");
            FileLog::Write(L"Terminal failed to restart: %s", error.c_str());
        }
        shownTerminal = TerminalIndexOf(*this, id);
        ui.ClaimFocus(TerminalId(t));
        Invalidate();
    };
    const Terminal& t = *terminals[index];
    if (t.session && !t.exited) {
        Confirm(L"Restart this terminal?", t.name + L" is still running. Restarting ends it, and anything it is running, and starts it again.",
                L"Restart", true, restart);
        return;
    }
    restart();
}

void App::ShowTerminalContextMenu(size_t index, const Rect* anchor) {
    if (index >= terminals.size()) return;
    const Terminal& t = *terminals[index];
    const uint64_t id = t.id;
    const bool live = t.session && !t.exited;
    // A menu, not Windows Terminal's right-click-pastes: a paste that runs at once is too easy to
    // do by accident in a client logged in to a database, and the menu also says what else there is.
    std::vector<MenuItem> items;
    items.push_back({L"Copy", L"Ctrl+C", false, t.hasSelection, [this, id] {
                         if (Terminal* x = TerminalById(*this, id)) TerminalCopy(*x);
                     }});
    items.push_back({L"Paste", L"Ctrl+V", false, live, [this, id] {
                         if (Terminal* x = TerminalById(*this, id)) TerminalPaste(*x);
                     }});
    items.push_back({L"Select all", {}, false, true, [this, id] {
                         Terminal* x = TerminalById(*this, id);
                         if (!x) return;
                         x->selAnchor = {x->screen.TopLineNumber(), 0};
                         x->selCaret = {x->screen.EndLineNumber() - 1, x->screen.Cols() - 1};
                         x->hasSelection = true;
                         Invalidate();
                     }});
    items.push_back({L"Find\u2026", L"Ctrl+Shift+F", false, true, [this, id] {
                         if (Terminal* x = TerminalById(*this, id)) OpenTerminalFind(*x);
                     }});
    items.push_back(MenuItem::Separator());
    items.push_back({L"Rename\u2026", {}, false, true, [this, id] {
                         if (const int i = TerminalIndexOf(*this, id); i >= 0) StartRenameTerminal(static_cast<size_t>(i));
                     }});
    items.push_back({L"Restart", {}, false, !t.command.empty(), [this, id] {
                         if (const int i = TerminalIndexOf(*this, id); i >= 0) RestartTerminal(static_cast<size_t>(i));
                     }});
    items.push_back(MenuItem::Separator());
    items.push_back({L"Close", {}, false, true, [this, id] {
                         if (const int i = TerminalIndexOf(*this, id); i >= 0) CloseTerminal(static_cast<size_t>(i));
                     }});
    ShowMenu(std::move(items), anchor);
}

void App::OpenTerminalLink(const sqc::term::Link& link) {
    if (link.url) {
        shell::Open(hwnd_, link.text);
        return;
    }
    const DWORD a = GetFileAttributesW(link.text.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) {
        ShowMessage(L"Not found", link.text + L" isn't there. A path the program printed may be relative to its own folder.");
        return;
    }
    if (!(a & FILE_ATTRIBUTE_DIRECTORY) && IsScriptFile(link.text)) {
        OpenFilePath(link.text);
        return;
    }
    // Anything else is shown in Explorer, selected - never opened. Opening it would run it if it
    // were a program, and a path is only text a program printed.
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        shell::Open(hwnd_, link.text);
    } else {
        shell::Reveal(hwnd_, link.text);
    }
}

void PaintTerminal(App& app, Terminal& term, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const Id id = TerminalId(term);
    ui.Fill(r, t.editor);
    const Metrics m = Measure(ui);

    // Fit the console to the panel. ConPTY re-renders at the new size, so programs reflow.
    const int cols = std::max(10, static_cast<int>((RectWidth(r) - 2 * kPad - 10) / m.cellW));
    const int rows = std::max(2, static_cast<int>((RectHeight(r) - 2 * kPad) / m.lineH));
    if (cols != term.screen.Cols() || rows != term.screen.Rows()) {
        term.screen.Resize(cols, rows);
        if (term.session && !term.exited) term.session->Resize(cols, rows);
    }

    // The find bar's place, worked out first so a click on it is not a click on the text.
    const float findW = std::min(RectWidth(r) - 16, 400.0f);
    const Rect findRect = MakeRect(r.right - findW - 8, r.top + 6, findW, 42);
    const float mx = ui.in.mouseX, my = ui.in.mouseY;
    const bool overFind = term.findOpen && Contains(findRect, mx, my);

    bool hov = false, pr = false;
    ui.Behavior(id, r, &hov, &pr);
    const int history = static_cast<int>(term.screen.History());
    if (hov && ui.in.wheel != 0 && history > 0) term.scroll = term.scroll + static_cast<int>(std::lround(ui.in.wheel * 3));
    term.scroll = std::clamp(term.scroll, 0, history);

    // Find: the matches, again whenever the text or the screen changes. The current one stays the
    // same match as output arrives; a new search starts at the newest.
    if (term.findOpen && (term.findText != term.matchedText || term.screen.Version() != term.matchedVersion)) {
        const bool newText = term.findText != term.matchedText;
        sqc::term::Match old{};
        const bool hadOld = term.match >= 0 && term.match < static_cast<int>(term.matches.size());
        if (hadOld) old = term.matches[term.match];
        term.matches = sqc::term::FindAll(term.screen, term.findText);
        term.matchedText = term.findText;
        term.matchedVersion = term.screen.Version();
        term.match = term.matches.empty() ? -1 : static_cast<int>(term.matches.size()) - 1;
        if (!newText && hadOld)
            for (size_t i = 0; i < term.matches.size(); ++i)
                if (term.matches[i].line == old.line && term.matches[i].col == old.col) term.match = static_cast<int>(i);
        if (newText) RevealMatch(term);
    }

    const float x0 = r.left + kPad, y0 = r.top + kPad;
    int first = history - term.scroll;  // the first line shown, counting the history first
    const uint64_t topNumber = term.screen.TopLineNumber();
    auto cellAt = [&](float x, float y) {
        const int v = std::clamp(static_cast<int>(std::floor((y - y0) / m.lineH)), 0, rows - 1);
        const int c = std::clamp(static_cast<int>(std::floor((x - x0) / m.cellW)), 0, cols - 1);
        return sqc::term::TextPos{topNumber + static_cast<uint64_t>(first + v), c};
    };

    // The mouse (issue #39): press and drag selects, double-click selects a word, Shift+click
    // extends, Ctrl+click opens a link. Right-click is the terminal's menu.
    sqc::term::Link hoverLink;
    sqc::term::TextPos hoverCell{};
    if (hov && !overFind && !term.selecting) {
        hoverCell = cellAt(mx, my);
        if (const sqc::term::Row* row = term.screen.LineByNumber(hoverCell.line)) hoverLink = sqc::term::LinkAt(*row, hoverCell.col);
    }
    if (hov && !overFind && ui.in.leftPressed) {
        ui.ClaimFocus(id);
        const sqc::term::TextPos p = cellAt(mx, my);
        const sqc::term::Row* row = term.screen.LineByNumber(p.line);
        if (ui.in.ctrl && !hoverLink.text.empty()) {
            const sqc::term::Link link = hoverLink;
            app.Defer([&app, link] { app.OpenTerminalLink(link); });
        } else if (ui.in.doubleClick && row) {
            const auto [a, b] = sqc::term::WordAt(*row, p.col);
            term.selAnchor = {p.line, a};
            term.selCaret = {p.line, b};
            term.hasSelection = b > a || !sqc::term::Screen::RowText(*row).empty();
            term.selecting = false;
        } else if (ui.in.shift && term.hasSelection) {
            term.selCaret = p;
            term.selecting = true;
        } else {
            term.selAnchor = term.selCaret = p;
            term.hasSelection = false;
            term.selecting = true;
        }
    }
    if (term.selecting) {
        if (!ui.in.leftDown) {
            term.selecting = false;
        } else {
            // Dragging past the top or the bottom scrolls, a line for each move of the mouse.
            if (my < r.top + kPad && term.scroll < history)
                ++term.scroll;
            else if (my > r.bottom - kPad && term.scroll > 0)
                --term.scroll;
            first = history - term.scroll;
            term.selCaret = cellAt(mx, my);
            term.hasSelection = term.selCaret != term.selAnchor;
        }
    }
    if (hov && !overFind && ui.in.rightReleased) {
        if (const int index = TerminalIndexOf(app, term.id); index >= 0)
            app.Defer([&app, index] { app.ShowTerminalContextMenu(static_cast<size_t>(index), nullptr); });
    }
    const bool focused = ui.IsFocused(id);

    auto resolve = [&](const sqc::term::Color& c, bool background, bool bold) -> Color {
        if (c.IsDefault()) return background ? t.editor : t.text;
        if (c.IsPalette()) {
            // Bold brightens the eight base colours, as the Windows console has always done.
            const int index = bold && !background && c.Index() < 8 ? c.Index() + 8 : c.Index();
            return Rgb(sqc::term::PaletteRgb(index));
        }
        return Rgb(c.RgbValue());
    };

    const sqc::term::TextPos selLo = std::min(term.selAnchor, term.selCaret), selHi = std::max(term.selAnchor, term.selCaret);
    ui.PushClip(r);
    for (int v = 0; v < rows; ++v) {
        const int line = first + v;
        const uint64_t number = topNumber + static_cast<uint64_t>(line);
        const sqc::term::Row& row = line < history ? term.screen.ScrollbackLine(line) : term.screen.Line(line - history);
        const float y = y0 + v * m.lineH;
        const int n = std::min(cols, static_cast<int>(row.size()));
        // Backgrounds, as runs of one colour.
        for (int c = 0; c < n;) {
            const auto& a = row[c].attr;
            const sqc::term::Color bg = a.inverse ? (a.fg.IsDefault() ? sqc::term::Color::Rgb(0xFFFFFF) : a.fg) : a.bg;
            int e = c + 1;
            while (e < n) {
                const auto& b = row[e].attr;
                const sqc::term::Color bg2 = b.inverse ? (b.fg.IsDefault() ? sqc::term::Color::Rgb(0xFFFFFF) : b.fg) : b.bg;
                if (!(bg2 == bg)) break;
                ++e;
            }
            if (!bg.IsDefault() || a.inverse) {
                const Color fill = a.inverse && a.fg.IsDefault() ? t.text : resolve(bg, true, false);
                ui.Fill(D2D1::RectF(x0 + c * m.cellW, y, x0 + e * m.cellW, y + m.lineH), fill);
            }
            c = e;
        }
        // Find's matches, the current one stronger; then the selection, over them.
        if (!term.matches.empty()) {
            auto it = std::lower_bound(term.matches.begin(), term.matches.end(), number,
                                       [](const sqc::term::Match& mm, uint64_t ln) { return mm.line < ln; });
            for (; it != term.matches.end() && it->line == number; ++it) {
                const bool current = it - term.matches.begin() == term.match;
                ui.Fill(D2D1::RectF(x0 + it->col * m.cellW, y, x0 + (it->col + it->length) * m.cellW, y + m.lineH),
                        WithAlpha(t.warning, current ? 0.7f : 0.3f));
            }
        }
        if (term.hasSelection && number >= selLo.line && number <= selHi.line) {
            const int from = number == selLo.line ? selLo.col : 0;
            const int to = number == selHi.line ? selHi.col : cols - 1;
            if (to >= from) ui.Fill(D2D1::RectF(x0 + from * m.cellW, y, x0 + (to + 1) * m.cellW, y + m.lineH), WithAlpha(t.accent, 0.4f));
        }
        // Text, as runs of one foreground and weight. Each run is placed at its own column, so a
        // glyph from a fallback font that is wider or narrower than a cell cannot push the
        // rest of the line out of line.
        for (int c = 0; c < n;) {
            const auto& a = row[c].attr;
            int e = c + 1;
            while (e < n && row[e].attr.fg == a.fg && row[e].attr.bold == a.bold && row[e].attr.inverse == a.inverse &&
                   row[e].attr.underline == a.underline && row[e].attr.italic == a.italic)
                ++e;
            std::wstring text;
            for (int k = c; k < e; ++k) {
                const char32_t ch = row[k].ch ? row[k].ch : U' ';
                if (ch >= 0x10000) {
                    text += static_cast<wchar_t>(0xD800 + ((ch - 0x10000) >> 10));
                    text += static_cast<wchar_t>(0xDC00 + ((ch - 0x10000) & 0x3FF));
                } else {
                    text += static_cast<wchar_t>(ch);
                }
            }
            if (text.find_first_not_of(L' ') != std::wstring::npos) {
                Color fg;
                if (a.inverse)
                    fg = a.bg.IsDefault() ? t.editor : resolve(a.bg, true, false);
                else
                    fg = resolve(a.fg, false, a.bold);
                const Font font = a.italic ? Font::MonoItalic : a.bold ? Font::MonoStrong : Font::Mono;
                ui.Text(text, D2D1::RectF(x0 + c * m.cellW, y, x0 + e * m.cellW + 40, y + m.lineH), font, fg);
                if (a.underline) ui.Fill(D2D1::RectF(x0 + c * m.cellW, y + m.lineH - 2, x0 + e * m.cellW, y + m.lineH - 1), fg);
            }
            c = e;
        }
        // The link under the mouse, underlined: it opens with Ctrl+click.
        if (!hoverLink.text.empty() && number == hoverCell.line)
            ui.Fill(D2D1::RectF(x0 + hoverLink.from * m.cellW, y + m.lineH - 2, x0 + (hoverLink.to + 1) * m.cellW, y + m.lineH - 1),
                    t.accentText);
    }
    // The cursor: a block while the terminal has the keyboard, an outline when not; hidden when
    // scrolled back (it is on a line not shown) or when the program hides it.
    if (term.scroll == 0 && term.screen.CursorVisible() && !term.exited) {
        const Rect cr = MakeRect(x0 + term.screen.CursorCol() * m.cellW, y0 + term.screen.CursorRow() * m.lineH, m.cellW, m.lineH);
        if (focused)
            ui.Fill(cr, WithAlpha(t.accent, 0.6f));
        else
            ui.StrokeRound(Inflate(cr, -0.5f, -0.5f), 0, WithAlpha(t.text, 0.5f));
    }
    ui.PopClip();

    if (term.scroll > 0) {
        // Scrolled back: say so, and where new output is.
        const std::wstring note = L"Scrolled back " + std::to_wstring(term.scroll) + (term.scroll == 1 ? L" line" : L" lines");
        const float w = std::min(RectWidth(r) - 16, ui.Measure(note, Font::Caption) + 20);
        const Rect nr = MakeRect(r.right - w - 8, r.bottom - 32, w, 24);
        ui.FillRound(nr, 4, t.flyout);
        ui.StrokeRound(Inflate(nr, -0.5f, -0.5f), 4, t.cardStroke);
        ui.Text(note, nr, Font::Caption, t.textSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (ui.Hovered(MakeId("terminal.note", term.id), nr)) ui.Tooltip(L"Type, scroll down or press Shift+Page Down to return to the end");
    }

    // The find bar, over the top right of the output.
    if (term.findOpen) {
        ui.FillRound(findRect, 6, t.flyout);
        ui.StrokeRound(Inflate(findRect, -0.5f, -0.5f), 6, t.cardStroke);
        const float bw = 32, countW = 78;
        const Rect box = D2D1::RectF(findRect.left + 6, findRect.top + 5, findRect.right - 6 - 3 * bw - countW, findRect.bottom - 5);
        ui.TextBox(MakeId("terminal.find", term.id), box, term.findText, term.findState, L"Find", L'\uE721');
        std::wstring count;
        if (!term.findText.empty())
            count = term.matches.empty() ? L"No results"
                                         : std::to_wstring(term.match + 1) + L" of " + std::to_wstring(term.matches.size());
        ui.Text(count, D2D1::RectF(box.right + 4, findRect.top, box.right + countW, findRect.bottom), Font::Caption, t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_CENTER);
        const float bx = findRect.right - 6 - 3 * bw, by = findRect.top + 5;
        const uint64_t tid = term.id;
        if (ui.Button(MakeId("terminal.find.prev", tid), MakeRect(bx, by, bw, 32), L"", L'\uE70E', ButtonStyle::Subtle, !term.matches.empty()))
            app.FindInTerminal(term, -1);
        if (ui.Hovered(MakeId("terminal.find.prev", tid), MakeRect(bx, by, bw, 32))) ui.Tooltip(L"Older (Enter)");
        if (ui.Button(MakeId("terminal.find.next", tid), MakeRect(bx + bw, by, bw, 32), L"", L'\uE70D', ButtonStyle::Subtle,
                      !term.matches.empty()))
            app.FindInTerminal(term, 1);
        if (ui.Hovered(MakeId("terminal.find.next", tid), MakeRect(bx + bw, by, bw, 32))) ui.Tooltip(L"Newer (Shift+Enter)");
        if (ui.Button(MakeId("terminal.find.close", tid), MakeRect(bx + 2 * bw, by, bw, 32), L"", L'\uE711', ButtonStyle::Subtle)) {
            term.findOpen = false;
            term.matches.clear();
            term.match = -1;
            ui.ClaimFocus(id);
        }
    }

    if (hov && !overFind) {
        if (!hoverLink.text.empty()) {
            ui.Tooltip(L"Ctrl+click to open " + hoverLink.text);
            ui.SetCursorShape(ui.in.ctrl ? IDC_HAND : IDC_IBEAM);
        } else {
            ui.SetCursorShape(IDC_IBEAM);
        }
    }
}

// --- Running the editor's script in the client (issue #40) ---

Terminal* App::ConnectionTerminal(const std::wstring& connectionId) {
    if (connectionId.empty()) return nullptr;
    // The one shown, if it is this connection's; else the newest.
    Terminal* shown = ShownTerminal();
    if (shown && shown->connectionId == connectionId && shown->session && !shown->exited) return shown;
    for (auto it = terminals.rbegin(); it != terminals.rend(); ++it)
        if ((*it)->connectionId == connectionId && (*it)->session && !(*it)->exited) return it->get();
    return nullptr;
}

void App::SendWhenAtPrompt(Terminal& t, std::wstring command) {
    t.pendingCommand = std::move(command);
    t.commandUntil = GetTickCount64() + 60000;
    // Already at the prompt: no output is coming to trigger it, so now.
    if (t.passwordUntil == 0 && sqc::term::IsClientPrompt(sqc::term::Screen::RowText(t.screen.Line(t.screen.CursorRow())))) {
        t.session->Write(sqc::Narrow(t.pendingCommand) + "\r");
        t.pendingCommand.clear();
        t.commandUntil = 0;
    }
    t.scroll = 0;
}

void App::RunTabInClient() {
    Document* d = ActiveDoc();
    if (!d || !Connected()) return;
    const sqc::ConnectionProfile profile = current;
    const sqc::term::ClientLaunch launch = sqc::term::ConnectedClient(profile);
    // The tab's own file when it is saved and unchanged, so the script's relative paths (@@ in
    // SQL*Plus) are its folder's, as they would be run by hand. Otherwise a copy of what is in
    // the tab, in the temp folder: running the saved file would run something other than what
    // is on screen, and saving it unasked would change a file in the user's repository.
    std::wstring file;
    if (!d->path.empty() && !d->Dirty()) {
        file = d->path;
    } else {
        wchar_t temp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp);
        const std::wstring dir = std::wstring(temp) + L"HarborfellSQL";
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring name = d->title.empty() ? L"script" : d->title;
        for (auto& ch : name)
            if (std::wstring_view(L"<>:\"/\\|?* ").find(ch) != std::wstring_view::npos) ch = L'_';
        if (name.size() < 4 || _wcsicmp(name.c_str() + name.size() - 4, L".sql") != 0) name += L".sql";
        file = dir + L"\\" + name;
        std::wstring text = d->buffer.GetText();
        // SQL*Plus runs a last line only once it has its line end.
        if (!text.empty() && text.back() != L'\n') text += L"\r\n";
        std::wstring error;
        if (!shell::WriteTextFile(file, text, error)) {
            ShowMessage(L"Couldn't save the script to run", file + L"\n\n" + error);
            return;
        }
    }
    const std::wstring command = sqc::term::RunFileCommand(profile.engine, file);
    auto run = [this, profile, command] {
        if (Terminal* t = ConnectionTerminal(profile.id)) {
            SendWhenAtPrompt(*t, command);
            for (size_t i = 0; i < terminals.size(); ++i)
                if (terminals[i].get() == t) shownTerminal = static_cast<int>(i);
            Navigate(Page::Editor);
            Invalidate();
            return;
        }
        OpenConnectedClient(profile, command, true);
    };
    // Production asks, as Run script does there: the client runs everything in the file, with
    // none of the editor's checks.
    if (settings.confirmProduction && profile.environment == sqc::Environment::Production) {
        Confirm(L"Run in " + launch.clientName + L" on Production?",
                L"This runs the whole tab in " + launch.clientName + L" on " + profile.name +
                    L", a Production connection. The client runs every statement in it, without asking.",
                L"Run", true, run);
        return;
    }
    run();
}

void App::SendSelectionToTerminal() {
    Document* d = ActiveDoc();
    if (!d || !d->buffer.HasSelection()) return;
    Terminal* t = ShownTerminal();
    if ((!t || !t->session || t->exited) && Connected()) t = ConnectionTerminal(current.id);
    if ((!t || !t->session || t->exited) && !terminals.empty()) t = terminals.back().get();
    if (!t || !t->session || t->exited) {
        ShowMessage(L"No terminal to send to", L"Open one with the + after the result tabs, then send the selection again.");
        return;
    }
    // As typed, then Enter: sending is asking for it to run. Line breaks go as Enter too.
    const std::wstring text = d->buffer.SelectedText();
    std::wstring normal;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') continue;
        normal += text[i] == L'\n' ? L'\r' : text[i];
    }
    while (!normal.empty() && normal.back() == L'\r') normal.pop_back();
    // The Enter after the paste's end, not inside it: inside, PSReadLine takes it as a line
    // break in what is being edited, and nothing runs.
    std::string bytes = sqc::Narrow(normal);
    if (t->screen.BracketedPaste()) bytes = "\x1b[200~" + bytes + "\x1b[201~";
    bytes += "\r";
    t->hasSelection = false;
    t->scroll = 0;
    t->session->Write(bytes);
    for (size_t i = 0; i < terminals.size(); ++i)
        if (terminals[i].get() == t) shownTerminal = static_cast<int>(i);
    Invalidate();
}
