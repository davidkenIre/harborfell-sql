// The terminal's screen and VT parser (issue #36): byte streams in, cells out. The sequences
// are the ones ConPTY actually sends when it re-renders a console program, plus the common
// xterm ones full-screen programs use.

#include <string>

#include "Terminal.h"
#include "TestFramework.h"

using namespace sqc::term;

namespace {

std::wstring Text(const Screen& s, int row) { return Screen::RowText(s.Line(row)); }

}  // namespace

TEST(TerminalPrintsWrapsAndScrolls) {
    Screen s(10, 3);
    s.Feed("hello\r\nworld");
    CHECK(Text(s, 0) == L"hello");
    CHECK(Text(s, 1) == L"world");
    CHECK_EQ(s.CursorRow(), 1);
    CHECK_EQ(s.CursorCol(), 5);

    // The tenth character fills the row; the wrap waits for the eleventh.
    Screen w(10, 3);
    w.Feed("0123456789");
    CHECK_EQ(w.CursorRow(), 0);
    w.Feed("X");
    CHECK(Text(w, 1) == L"X");

    // A line feed at the bottom scrolls, and the top line goes into the history.
    Screen h(10, 2);
    h.Feed("one\r\ntwo\r\nthree");
    CHECK(Text(h, 0) == L"two");
    CHECK(Text(h, 1) == L"three");
    CHECK_EQ(h.ScrollbackSize(), size_t(1));
    CHECK(Screen::RowText(h.ScrollbackLine(0)) == L"one");
}

TEST(TerminalCursorAndErase) {
    Screen s(20, 5);
    s.Feed("\x1b[2;3Hab");  // row 2, column 3 (1-based)
    CHECK(Text(s, 1) == L"  ab");
    s.Feed("\x1b[1;1Hxxxxxxxxxx\x1b[1;4H\x1b[K");
    CHECK(Text(s, 0) == L"xxx");
    s.Feed("\x1b[1;1H\x1b[2X");
    CHECK(Text(s, 0) == L"  x");
    s.Feed("\x1b[2J");
    for (int r = 0; r < 5; ++r) CHECK(Text(s, r).empty());
    // Relative moves stop at the edges.
    s.Feed("\x1b[H\x1b[99B\x1b[99C");
    CHECK_EQ(s.CursorRow(), 4);
    CHECK_EQ(s.CursorCol(), 19);
    s.Feed("\x1b[3D\x1b[2A");
    CHECK_EQ(s.CursorRow(), 2);
    CHECK_EQ(s.CursorCol(), 16);
    // Backspace and tab.
    Screen t(20, 2);
    t.Feed("ab\bc\tz");
    CHECK(Text(t, 0) == L"ac      z");
}

TEST(TerminalColoursAndAttributes) {
    Screen s(20, 2);
    s.Feed("\x1b[1;31mR\x1b[0m\x1b[38;5;200mP\x1b[48;2;1;2;3mB\x1b[39;49mD\x1b[7mI");
    const Row& r = s.Line(0);
    CHECK(r[0].attr.bold && r[0].attr.fg == Color::Palette(1));
    CHECK(!r[1].attr.bold && r[1].attr.fg == Color::Palette(200));
    CHECK(r[2].attr.bg == Color::Rgb(0x010203));
    CHECK(r[3].attr.fg.IsDefault() && r[3].attr.bg.IsDefault());
    CHECK(r[4].attr.inverse);
    CHECK_EQ(PaletteRgb(1), 0xC50F1Fu);
    CHECK_EQ(PaletteRgb(16), 0x000000u);
    CHECK_EQ(PaletteRgb(231), 0xFFFFFFu);
    CHECK_EQ(PaletteRgb(232), 0x080808u);
    // Bright colours.
    s.Feed("\x1b[92m!");
    CHECK(s.Line(0)[5].attr.fg == Color::Palette(10));
}

TEST(TerminalSequencesSplitAcrossReads) {
    // A pipe read can end anywhere: in an escape, or inside a UTF-8 character.
    Screen s(20, 2);
    const std::string all = "\x1b[31m\xE2\x82\xAC\x1b[0m!";  // a red euro sign, then "!"
    for (char c : all) s.Feed(std::string_view(&c, 1));
    CHECK(s.Line(0)[0].ch == U'\u20AC');
    CHECK(s.Line(0)[0].attr.fg == Color::Palette(1));
    CHECK(s.Line(0)[1].ch == U'!');
    CHECK(s.Line(0)[1].attr.fg.IsDefault());
    // Unknown sequences draw nothing.
    Screen u(20, 2);
    u.Feed("a\x1b[>4;1m\x1b[?1004h\x1b[5 qb\x1b(Bc");
    CHECK(Text(u, 0) == L"abc");
}

TEST(TerminalTitleModesAndReplies) {
    Screen s(20, 4);
    s.Feed("\x1b]0;Windows PowerShell\x07");
    CHECK(s.Title() == L"Windows PowerShell");
    s.Feed("\x1b]2;caf\xC3\xA9\x1b\\");  // ST-terminated, UTF-8
    CHECK(s.Title() == L"caf\u00E9");
    s.Feed("\x1b[?25l");
    CHECK(!s.CursorVisible());
    s.Feed("\x1b[?25h\x1b[?1h\x1b[?2004h");
    CHECK(s.CursorVisible() && s.AppCursorKeys() && s.BracketedPaste());
    s.Feed("\x1b[3;5H\x1b[6n\x1b[c");
    CHECK(s.TakeReplies() == "\x1b[3;5R\x1b[?1;0c");
    CHECK(s.TakeReplies().empty());
}

TEST(TerminalAlternateScreenAndRegions) {
    Screen s(10, 3);
    s.Feed("main");
    s.Feed("\x1b[?1049h\x1b[Hfull");
    CHECK(s.AlternateScreen());
    CHECK(Text(s, 0) == L"full");
    s.Feed("\x1b[?1049l");
    CHECK(!s.AlternateScreen());
    CHECK(Text(s, 0) == L"main");
    CHECK_EQ(s.CursorCol(), 4);  // the cursor comes back too

    // A scroll region scrolls only its rows, and adds nothing to the history.
    Screen r(10, 4);
    r.Feed("a\r\nb\r\nc\r\nd");
    r.Feed("\x1b[2;3r\x1b[3;1H\n");
    CHECK(Text(r, 0) == L"a");
    CHECK(Text(r, 1) == L"c");
    CHECK(Text(r, 2).empty());
    CHECK(Text(r, 3) == L"d");
    CHECK_EQ(r.ScrollbackSize(), size_t(0));
    // Insert and delete lines and characters.
    Screen e(10, 3);
    e.Feed("abcdef\x1b[1;3H\x1b[2P");
    CHECK(Text(e, 0) == L"abef");
    e.Feed("\x1b[1;2H\x1b[2@");
    CHECK(Text(e, 0) == L"a  bef");
    e.Feed("\r\nline2\x1b[1;1H\x1b[L");
    CHECK(Text(e, 0).empty());
    CHECK(Text(e, 1) == L"a  bef");
}

TEST(TerminalResizeKeepsTheCursorLine) {
    Screen s(10, 4);
    s.Feed("1\r\n2\r\n3\r\n4");
    s.Resize(5, 2);
    CHECK_EQ(s.Rows(), 2);
    CHECK_EQ(s.Cols(), 5);
    CHECK(Text(s, 0) == L"3");
    CHECK(Text(s, 1) == L"4");
    CHECK_EQ(s.CursorRow(), 1);
    CHECK_EQ(s.ScrollbackSize(), size_t(2));
    s.Resize(8, 3);
    CHECK(Text(s, 0) == L"3");
    CHECK_EQ(s.Line(2).size(), size_t(8));
}

// Terminal profiles (issue #37).
#include "TerminalProfiles.h"

TEST(TerminalProfilesBuiltInAndCommandLines) {
    const auto profiles = BuiltInProfiles({L"C:\\Windows\\System32", L"C:\\Program Files", L"C:\\Users\\u\\AppData\\Local"});
    CHECK_EQ(profiles.size(), size_t(11));
    CHECK(profiles[0].name == L"PowerShell" && profiles[0].program == L"pwsh.exe" && !profiles[0].database);
    CHECK(profiles[1].program == L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    CHECK(profiles[2].program == L"C:\\Windows\\System32\\cmd.exe");
    // Issue #108: Git for Windows' bash, never a bare bash.exe (WSL's, in System32) on PATH.
    CHECK(profiles[3].name == L"Git Bash" && profiles[3].program == L"C:\\Program Files\\Git\\bin\\bash.exe");
    CHECK(profiles[3].arguments == L"--login -i" && profiles[3].besideProgram == L"git.exe" &&
          profiles[3].besideRelative == L"..\\bin\\bash.exe");
    CHECK(profiles[3].alternatives.size() == 1 &&
          profiles[3].alternatives[0] == L"C:\\Users\\u\\AppData\\Local\\Programs\\Git\\bin\\bash.exe");
    CHECK(profiles[4].name == L"SQL*Plus" && profiles[4].arguments == L"/nolog" && profiles[4].database);
    // Issue #113: Windows' OpenSSH from System32, else an ssh.exe on PATH.
    CHECK(profiles[8].name == L"SSH" && profiles[8].program == L"C:\\Windows\\System32\\OpenSSH\\ssh.exe" && !profiles[8].database);
    CHECK(profiles[8].alternatives.size() == 1 && profiles[8].alternatives[0] == L"ssh.exe");
    // Issues #106, #107: the native .exe, else npm's .cmd wrapper.
    CHECK(profiles[9].name == L"Claude Code" && profiles[9].program == L"claude.exe" && !profiles[9].database);
    CHECK(profiles[9].alternatives.size() == 1 && profiles[9].alternatives[0] == L"claude.cmd");
    CHECK(profiles[10].name == L"GitHub Copilot CLI" && profiles[10].program == L"copilot.exe");
    // Issue #105: and winget's per-user install, for a process started before it was on PATH.
    CHECK(profiles[10].alternatives.size() == 2 && profiles[10].alternatives[0] == L"copilot.cmd" &&
          profiles[10].alternatives[1] == L"C:\\Users\\u\\AppData\\Local\\GitHubCopilotCLI\\copilot.exe");
    for (const auto& p : profiles) CHECK(p.builtIn);
    // No Program Files known: no fixed path for Git Bash, so it is offered only beside git.exe.
    CHECK(BuiltInProfiles({L"C:\\Windows\\System32", L"", L""})[3].program.empty());

    // A batch file goes through cmd.exe; /s takes the outer quotes off and runs the rest.
    CHECK(IsBatchFile(L"C:\\npm\\claude.cmd") && IsBatchFile(L"X.BAT") && !IsBatchFile(L"claude.exe") && !IsBatchFile(L"cmd"));
    CHECK(CommandLine(L"C:\\Users\\u\\AppData\\Roaming\\npm\\claude.cmd", L"", L"C:\\Windows\\System32\\cmd.exe") ==
          L"\"C:\\Windows\\System32\\cmd.exe\" /d /s /c \"\"C:\\Users\\u\\AppData\\Roaming\\npm\\claude.cmd\"\"");
    CHECK(CommandLine(L"C:\\npm dir\\copilot.cmd", L"--banner", L"cmd.exe") ==
          L"\"cmd.exe\" /d /s /c \"\"C:\\npm dir\\copilot.cmd\" --banner\"");

    // The program is always quoted; the arguments go as typed, leading blanks dropped.
    CHECK(CommandLine(L"C:\\Program Files\\PowerShell\\7\\pwsh.exe", L"-NoLogo") ==
          L"\"C:\\Program Files\\PowerShell\\7\\pwsh.exe\" -NoLogo");
    CHECK(CommandLine(L"C:\\Windows\\System32\\cmd.exe", L"  ") == L"\"C:\\Windows\\System32\\cmd.exe\"");

    // Quoting as CommandLineToArgvW reads it back.
    CHECK(QuoteArgument(L"plain") == L"plain");
    CHECK(QuoteArgument(L"") == L"\"\"");
    CHECK(QuoteArgument(L"two words") == L"\"two words\"");
    CHECK(QuoteArgument(L"say \"hi\"") == L"\"say \\\"hi\\\"\"");
    CHECK(QuoteArgument(L"C:\\a dir\\") == L"\"C:\\a dir\\\\\"");  // a trailing backslash is doubled before the quote
    CHECK(QuoteArgument(L"a\\\\\"b") == L"\"a\\\\\\\\\\\"b\"");

    Profile p;
    CHECK(StartFolder(p, L"C:\\git\\db", L"C:\\Users\\me") == L"C:\\git\\db");
    CHECK(StartFolder(p, L"", L"C:\\Users\\me") == L"C:\\Users\\me");
    p.folder = L"D:\\scripts";
    CHECK(StartFolder(p, L"C:\\git\\db", L"C:\\Users\\me") == L"D:\\scripts");
}

// A client started logged in to a connection (issue #38): the password never in the arguments.
TEST(TerminalConnectedClientCommandLines) {
    sqc::ConnectionProfile c;
    c.engine = sqc::EngineKind::Oracle;
    c.user = L"scott";
    c.password = L"Tiger123";
    c.host = L"db1";
    c.port = 1521;
    c.service = L"orcl";
    auto l = ConnectedClient(c);
    CHECK(l.clientName == L"SQL*Plus" && l.programs.front() == L"sqlplus.exe" && l.typePassword);
    // The connect identifier in SQL*Plus's own quotes, escaped for the command line.
    CHECK(l.arguments == L"-L \"scott@\\\"//db1:1521/orcl\\\"\"");
    c.user = L"sys as SYSDBA";  // the admin login: the role after the logon
    CHECK(ConnectedClient(c).arguments == L"-L \"sys@\\\"//db1:1521/orcl\\\"\" AS SYSDBA");
    c.user = L"scott";
    c.host.clear();  // no host: the service is a TNS alias
    CHECK(ConnectedClient(c).arguments == L"-L \"scott@\\\"orcl\\\"\"");
    c.user = L"/";  // the external login (issue #140): /@alias, and no password to type
    CHECK(ConnectedClient(c).arguments == L"-L \"/@\\\"orcl\\\"\"" && !ConnectedClient(c).typePassword);
    c.user.clear();
    CHECK(ConnectedClient(c).arguments == L"/nolog" && !ConnectedClient(c).typePassword);

    sqc::ConnectionProfile m;
    m.engine = sqc::EngineKind::MySql;
    m.host = L"anvil";
    m.port = 3307;
    m.user = L"app user";
    m.password = L"Secret9";
    m.schema = L"shop";
    l = ConnectedClient(m);
    CHECK(l.arguments == L"-h anvil -P 3307 -u \"app user\" -p shop");
    CHECK(l.programs.size() == 2 && l.typePassword);
    CHECK(l.arguments.find(L"Secret9") == std::wstring::npos);

    sqc::ConnectionProfile s;
    s.engine = sqc::EngineKind::Sqlite;
    s.file = L"C:\\data\\my db.sqlite";
    l = ConnectedClient(s);
    CHECK(l.arguments == L"\"C:\\data\\my db.sqlite\"" && !l.typePassword);

    // SQL Server (issue #123): server and database, the login typed at sqlcmd's "Password: ".
    sqc::ConnectionProfile q;
    q.engine = sqc::EngineKind::SqlServer;
    q.host = L"dbserver";
    q.port = 1433;
    q.user = L"app";
    q.password = L"Secret9";
    q.schema = L"sales db";
    q.ssl = sqc::SslMode::Preferred;
    l = ConnectedClient(q);
    CHECK(l.clientName == L"sqlcmd" && l.programs.front() == L"sqlcmd.exe" && l.typePassword);
    CHECK(l.arguments == L"-S tcp:dbserver,1433 -d \"sales db\" -U app -N -C -I");
    CHECK(l.arguments.find(L"Secret9") == std::wstring::npos);
    q.user.clear();  // Windows authentication: nothing to type
    q.schema.clear();
    q.host = L"dbserver\\SQLEXPRESS";  // a named instance on the default port: through SQL Browser
    q.ssl = sqc::SslMode::Required;
    l = ConnectedClient(q);
    CHECK(l.arguments == L"-S dbserver\\SQLEXPRESS -E -N -I" && !l.typePassword);
    q.port = 14330;
    q.ssl = sqc::SslMode::Disabled;
    CHECK(ConnectedClient(q).arguments == L"-S tcp:dbserver\\SQLEXPRESS,14330 -E -C -I");
    CHECK(RunFileCommand(sqc::EngineKind::SqlServer, L"C:\\my scripts\\a.sql") == L":r \"C:\\my scripts\\a.sql\"\rGO");
    CHECK(IsPasswordPrompt(L"Password: "));  // sqlcmd's own, captured from ODBC 17's

    CHECK(IsPasswordPrompt(L"Enter password: "));
    CHECK(IsPasswordPrompt(L"Enter Password:"));
    CHECK(!IsPasswordPrompt(L"SQL> "));
    CHECK(!IsPasswordPrompt(L"Enter password: ****"));
}

// Selection, find and links (issue #39).
TEST(TerminalSelectionFindAndLinks) {
    sqc::term::Screen s(20, 3, 100);
    s.Feed("alpha beta\r\ngamma\r\ndelta\r\nepsilon");  // 4 lines on 3 rows: alpha goes to the history
    CHECK_EQ(s.History(), size_t(1));
    const uint64_t top = s.TopLineNumber();
    CHECK(Screen::RowText(*s.LineByNumber(top)) == L"alpha beta");
    // Copy: trailing blanks dropped, CRLF between lines, either direction.
    CHECK(SelectedText(s, {top, 6}, {top + 1, 19}) == L"beta\r\ngamma");
    CHECK(SelectedText(s, {top + 1, 19}, {top, 6}) == L"beta\r\ngamma");
    CHECK(SelectedText(s, {top, 0}, {top, 4}) == L"alpha");
    // Line numbers stay with their text as more output scrolls it.
    s.Feed("\r\nzeta");
    CHECK(Screen::RowText(*s.LineByNumber(top + 1)) == L"gamma");
    CHECK(SelectedText(s, {top, 6}, {top + 1, 19}) == L"beta\r\ngamma");
    // A smaller limit drops the oldest; its number then finds nothing.
    s.SetScrollbackLimit(1);
    CHECK(s.LineByNumber(top) == nullptr);
    CHECK(Screen::RowText(*s.LineByNumber(top + 1)) == L"gamma");

    // Find: case-insensitive, oldest first.
    sqc::term::Screen f(30, 3, 100);
    f.Feed("ORA-00942 here\r\nno\r\nsee ora-00942 and ORA-00942");
    const auto m = FindAll(f, L"ora-00942");
    CHECK_EQ(m.size(), size_t(3));
    CHECK(m[0].line == f.TopLineNumber() && m[0].col == 0 && m[0].length == 9);
    CHECK(m[1].col == 4 && m[2].col == 18);
    CHECK(FindAll(f, L"").empty());

    // Words for a double-click.
    sqc::term::Screen w(40, 1, 0);
    w.Feed("open (C:\\db\\x.sql) now.");
    CHECK(WordAt(w.Line(0), 8) == std::make_pair(6, 16));
    CHECK(WordAt(w.Line(0), 20) == std::make_pair(19, 21));  // "now" without the full stop
    CHECK(WordAt(w.Line(0), 4) == std::make_pair(4, 4));      // a blank

    // Links: URLs and paths, without the sentence's punctuation or an unmatched bracket.
    sqc::term::Screen l(80, 1, 0);
    l.Feed("See https://example.com/a?b=1. Or (C:\\Program\\x.sql), PS C:\\Users\\me>");
    auto link = LinkAt(l.Line(0), 10);
    CHECK(link.url && link.text == L"https://example.com/a?b=1");
    link = LinkAt(l.Line(0), 37);
    CHECK(!link.url && link.text == L"C:\\Program\\x.sql");
    link = LinkAt(l.Line(0), 60);
    CHECK(link.text == L"C:\\Users\\me");
    CHECK(LinkAt(l.Line(0), 1).text.empty());  // "See"
}

// Running the editor's script in the client (issue #40).
TEST(TerminalRunFileCommands) {
    CHECK(RunFileCommand(sqc::EngineKind::Oracle, L"C:\\My Scripts\\a.sql") == L"@\"C:\\My Scripts\\a.sql\"");
    CHECK(RunFileCommand(sqc::EngineKind::MySql, L"C:\\tmp\\a.sql") == L"source C:/tmp/a.sql");
    CHECK(RunFileCommand(sqc::EngineKind::Sqlite, L"C:\\tmp\\a.sql") == L".read 'C:/tmp/a.sql'");
    CHECK(IsClientPrompt(L"SQL> "));
    CHECK(IsClientPrompt(L"mysql>"));
    CHECK(IsClientPrompt(L"MariaDB [shop]> "));
    CHECK(IsClientPrompt(L"sqlite> "));
    CHECK(!IsClientPrompt(L"SQL> select"));
    CHECK(!IsClientPrompt(L"  2 "));
    // sqlcmd's numbered batch lines (issue #109); not a shell prompt ending in '>'.
    CHECK(IsClientPrompt(L"1> ") && IsClientPrompt(L"12>"));
    CHECK(!IsClientPrompt(L">") && !IsClientPrompt(L"C:\\Users\\me>") && !IsClientPrompt(L"1> select"));
}

// sqlcmd's server, as the app names connections (issue #109).
TEST(TerminalSqlcmdTargets) {
    SqlcmdTarget t = ParseSqlcmdTarget(L"  dbhost ");
    CHECK(t.server == L"dbhost" && t.user.empty());
    CHECK(SqlcmdArguments(t) == L"-S dbhost -E" && SqlcmdTargetText(t) == L"dbhost");
    t = ParseSqlcmdTarget(L"sa@dbhost\\SQLEXPRESS");
    CHECK(t.server == L"dbhost\\SQLEXPRESS" && t.user == L"sa");
    CHECK(SqlcmdArguments(t) == L"-S dbhost\\SQLEXPRESS -U sa" && SqlcmdTargetText(t) == L"sa@dbhost\\SQLEXPRESS");
    CHECK(ParseSqlcmdTarget(L"tcp:db.example.com,1433").server == L"tcp:db.example.com,1433");
    CHECK(ParseSqlcmdTarget(L"(localdb)\\MSSQLLocalDB").server == L"(localdb)\\MSSQLLocalDB");
    CHECK(ParseSqlcmdTarget(L"app_user$1@db").user == L"app_user$1");
    // Nothing that cmd or the C runtime would split or unquote, and no empty part.
    for (const wchar_t* bad : {L"", L"   ", L"@db", L"sa@", L"two words", L"db\"x", L"db&calc", L"sa -P x@db", L"db|x", L"sa%x@db"})
        CHECK(ParseSqlcmdTarget(bad).server.empty());
    CHECK(IsSqlcmd(L"C:\\Program Files\\Microsoft SQL Server\\Tools\\Binn\\SQLCMD.EXE") && IsSqlcmd(L"sqlcmd.exe"));
    CHECK(!IsSqlcmd(L"C:\\x\\sqlcmdx.exe") && !IsSqlcmd(L"mysql.exe"));
}

// Issue #113: where the SSH terminal goes, and what it is told.
TEST(TerminalSshTargets) {
    using namespace sqc::term;
    SshTarget t = ParseSshTarget(L"  deploy@dbserver:2222 ");
    CHECK(t.user == L"deploy" && t.host == L"dbserver" && t.port == 2222);
    CHECK(SshTargetText(t) == L"deploy@dbserver:2222");
    CHECK(SshArguments(t) == L"-p 2222 deploy@dbserver");
    t = ParseSshTarget(L"dbserver");
    CHECK(t.user.empty() && t.port == 22 && SshArguments(t) == L"dbserver" && SshTargetText(t) == L"dbserver");
    t = ParseSshTarget(L"me@[fe80::1]:23");
    CHECK(t.host == L"fe80::1" && t.port == 23 && SshTargetText(t) == L"me@[fe80::1]:23");
    CHECK(ParseSshTarget(L"fe80::1").host == L"fe80::1");  // a bare v6 address: no port in it
    for (const wchar_t* bad : {L"", L"  ", L"a b", L"@host", L"host:", L"host:0", L"host:70000", L"host:x", L"\"host\"", L"[::1"})
        CHECK(ParseSshTarget(bad).host.empty());

    sqc::SshSettings s;
    CHECK(SshTargetFor(s).host.empty());  // no tunnel, nowhere to go
    s.host = L"jump";
    s.port = 2200;
    s.user = L"ops";
    s.auth = sqc::SshAuth::Key;
    s.keyFile = L"C:\\keys\\my key";
    t = SshTargetFor(s);
    CHECK(SshArguments(t) == L"-p 2200 -i \"C:\\keys\\my key\" ops@jump");
    s.auth = sqc::SshAuth::Agent;  // the key file is only for Key
    CHECK(SshArguments(SshTargetFor(s)) == L"-p 2200 ops@jump");

    CHECK(IsSsh(L"C:\\Windows\\System32\\OpenSSH\\SSH.EXE") && !IsSsh(L"C:\\x\\sshd.exe"));
    // ssh's prompts: the password, and a key's passphrase.
    CHECK(IsPasswordPrompt(L"ops@jump's password: "));
    CHECK(IsPasswordPrompt(L"Enter passphrase for key 'C:\\keys\\id_ed25519': "));
    CHECK(!IsPasswordPrompt(L"Are you sure you want to continue connecting (yes/no/[fingerprint])? "));
    CHECK(IsSshSecretPrompt(L"ops@jump's password: ") && IsSshSecretPrompt(L"Enter passphrase for key 'C:\\k': "));
    CHECK(!IsSshSecretPrompt(L"Current password: ") && !IsSshSecretPrompt(L"[sudo] password for ops: "));
}