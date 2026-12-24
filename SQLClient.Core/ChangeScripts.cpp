#include "ChangeScripts.h"

#include <algorithm>
#include <cwctype>

#include "Text.h"

namespace sqc::scripts {

bool CheckChangeRequestId(std::wstring_view id, std::string& error) {
    if (id.empty() || id.size() > 40) {
        error = "A change request ID is 1 to 40 characters.";
        return false;
    }
    for (wchar_t c : id)
        if (!((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || c == L'-' || c == L'_')) {
            error = "A change request ID may hold only letters, digits, '-' and '_'.";
            return false;
        }
    if (id[0] == L'-') {
        error = "A change request ID must not start with '-'.";
        return false;
    }
    return true;
}

std::wstring StepFileName(int number, std::wstring_view schema, StepKind kind) {
    wchar_t n[8];
    swprintf(n, 8, L"%02d", std::clamp(number, 1, 99));
    return std::wstring(n) + L"_" + std::wstring(schema) + (kind == StepKind::Ddl ? L"_DDL.sql" : L"_DML.sql");
}

bool ParseStepFileName(std::wstring_view name, int& number, std::wstring& schema, StepKind& kind) {
    // NN_<schema>_DDL.sql: the schema itself may hold underscores, so the kind is read from the end.
    if (name.size() < 12 || !std::iswdigit(name[0]) || !std::iswdigit(name[1]) || name[2] != L'_') return false;
    const std::wstring upper = ToUpperAscii(name);
    if (upper.ends_with(L"_DDL.SQL"))
        kind = StepKind::Ddl;
    else if (upper.ends_with(L"_DML.SQL"))
        kind = StepKind::Dml;
    else
        return false;
    number = (name[0] - L'0') * 10 + (name[1] - L'0');
    schema = std::wstring(name.substr(3, name.size() - 3 - 8));
    if (number < 1 || schema.empty()) return false;
    for (wchar_t c : schema)
        if (c == L'\\' || c == L'/' || c == L':' || c == L'.') return false;
    return true;
}

std::wstring BranchName(std::wstring_view id) { return L"cr/" + std::wstring(id); }

std::wstring ChangeRequestFolder(int year, std::wstring_view id) {
    return std::wstring(kFolder) + L"\\" + std::to_wstring(year) + L"\\" + std::wstring(id);
}

std::wstring IncludeLine(std::wstring_view objectRelative) {
    std::wstring path(objectRelative);
    std::replace(path.begin(), path.end(), L'\\', L'/');
    // Up from <CR>, <Year> and _Scripts to the instance root. Forward slashes, which SQL*Plus
    // takes on Windows and the runner's Linux alike; @@ resolves from the step's own folder,
    // so it works whatever directory the runner starts in.
    return L"@@../../../" + path;
}

std::wstring IncludeLine(std::wstring_view objectRelative, Dialect dialect) {
    if (dialect != Dialect::SqlServer) return IncludeLine(objectRelative);
    std::wstring path(objectRelative);
    std::replace(path.begin(), path.end(), L'\\', L'/');  // sqlcmd takes them on Windows, and Linux needs them
    return L":r \"" + path + L"\"";
}

std::wstring SqlServerPreamble() { return L"SET ANSI_NULLS ON;\nSET QUOTED_IDENTIFIER ON;\nGO"; }

std::wstring SqlServerStep(std::wstring_view content, StepKind kind, bool ownTransaction) {
    std::wstring body;
    for (wchar_t c : content)
        if (c != L'\r') body += c;
    while (!body.empty() && (body.back() == L'\n' || body.back() == L' ' || body.back() == L'\t')) body.pop_back();
    const size_t nl = body.rfind(L'\n');
    if (!EqualsNoCase(TrimView(std::wstring_view(body).substr(nl == std::wstring::npos ? 0 : nl + 1)), L"GO")) body += L"\nGO";
    body += L"\n";
    std::wstring text;
    if (ToUpperAscii(body).find(L"QUOTED_IDENTIFIER") == std::wstring::npos) text = SqlServerPreamble() + L"\n\n";
    if (kind == StepKind::Dml && !ownTransaction) return text + L"BEGIN TRANSACTION;\nGO\n\n" + body + L"\nCOMMIT TRANSACTION;\nGO\n";
    return text + body;
}

std::wstring SchemaLine(std::wstring_view schema) { return L"ALTER SESSION SET CURRENT_SCHEMA = " + std::wstring(schema) + L";"; }

std::wstring ObjectFileText(std::wstring_view code, code::Kind kind, Dialect dialect) {
    if (dialect != Dialect::SqlServer) return ObjectFileText(code, kind);
    std::wstring s;
    for (wchar_t c : code)
        if (c != L'\r') s += c;
    for (;;) {  // its own GO lines at the end, and blanks: one GO is added
        while (!s.empty() && (s.back() == L'\n' || s.back() == L' ' || s.back() == L'\t')) s.pop_back();
        const size_t lastLine = s.rfind(L'\n');
        const std::wstring_view last = TrimView(std::wstring_view(s).substr(lastLine == std::wstring::npos ? 0 : lastLine + 1));
        if (!EqualsNoCase(last, L"GO")) break;
        s.resize(lastLine == std::wstring::npos ? 0 : lastLine);
    }
    return s + L"\nGO\n";
}

std::wstring ObjectFileText(std::wstring_view code, code::Kind kind) {
    std::wstring s;
    for (wchar_t c : code)
        if (c != L'\r') s += c;
    while (!s.empty() && (s.back() == L'\n' || s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    // Already ended with a "/" line: keep it.
    const size_t lastLine = s.rfind(L'\n');
    const std::wstring_view last = TrimView(std::wstring_view(s).substr(lastLine == std::wstring::npos ? 0 : lastLine + 1));
    if (last == L"/") return s + L"\n";
    if (kind == code::Kind::View) {
        if (s.empty() || s.back() != L';') s += L';';
        return s + L"\n";
    }
    // A PL/SQL unit: its own ";" after END stays, and the "/" line ends it for SQL*Plus.
    return s + L"\n/\n";
}

// --------------------------------------------------------------------------------------------
// SQL*Plus

namespace {

bool SignificantToken(TokenKind k) { return k != TokenKind::Whitespace && k != TokenKind::Newline && k != TokenKind::Comment; }

// Is the text a complete set of statements (or nothing), so the next line starts a new command?
bool Complete(std::wstring_view pending, bool& endedWithSemicolon) {
    endedWithSemicolon = false;
    const auto tokens = Lex(pending, Dialect::Oracle);
    const Token* last = nullptr;
    for (const auto& t : tokens)
        if (SignificantToken(t.kind)) last = &t;
    if (!last) return true;
    const bool slash = last->kind == TokenKind::Delimiter && pending[last->begin] == L'/';
    const bool semicolon = (last->kind == TokenKind::Delimiter || last->kind == TokenKind::Punctuation) && pending[last->begin] == L';';
    if (slash) return true;
    if (!semicolon) return false;
    // A ";" ends a SQL statement, but inside a PL/SQL unit it is the unit's own syntax.
    const auto statements = SplitStatements(pending, Dialect::Oracle);
    if (statements.empty()) return true;
    const auto& s = statements.back();
    if (IsPlSqlBlock(pending.substr(s.begin, s.end - s.begin)) && s.end >= last->end) return false;
    endedWithSemicolon = true;
    return true;
}

// Inside an unfinished statement, is it a PL/SQL unit (where blank lines are fine)?
bool PendingIsPlSql(std::wstring_view pending) {
    const auto statements = SplitStatements(pending, Dialect::Oracle);
    if (statements.empty()) return false;
    const auto& s = statements.back();
    return IsPlSqlBlock(pending.substr(s.begin, s.end - s.begin));
}

std::wstring FirstWord(std::wstring_view line) {
    size_t i = 0;
    while (i < line.size() && (std::iswalpha(line[i]) || line[i] == L'_')) ++i;
    return ToUpperAscii(line.substr(0, i));
}

std::wstring Rest(std::wstring_view line, size_t from) { return std::wstring(TrimView(line.substr(std::min(from, line.size())))); }

std::wstring IncludePath(std::wstring path) {
    while (!path.empty() && path.back() == L';') path.pop_back();
    path = std::wstring(TrimView(path));
    if (path.size() >= 2 && (path.front() == L'"' || path.front() == L'\'') && path.back() == path.front())
        path = path.substr(1, path.size() - 2);
    // SQL*Plus adds .sql when the name has no extension.
    const size_t slash = path.find_last_of(L"/\\");
    const size_t dot = path.rfind(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) path += L".sql";
    return path;
}

bool IsSkippedCommand(const std::wstring& w) {
    static const wchar_t* const commands[] = {
        L"ACC", L"ACCEPT", L"APPEND", L"ARCHIVE", L"ATTRIBUTE", L"BRE", L"BREAK", L"BTI", L"BTITLE", L"CL", L"CLEAR",
        L"COL", L"COLUMN", L"COMP", L"COMPUTE", L"DEF", L"DEFINE", L"DESC", L"DESCRIBE", L"PAU", L"PAUSE", L"PRI",
        L"PRINT", L"PRO", L"PROMPT", L"REM", L"REMARK", L"REPF", L"REPFOOTER", L"REPH", L"REPHEADER", L"SET",
        L"SHO", L"SHOW", L"SPO", L"SPOOL", L"TIMI", L"TIMING", L"TTI", L"TTITLE", L"UNDEF", L"UNDEFINE", L"VAR",
        L"VARIABLE", L"WHENEVER"};
    for (const wchar_t* c : commands)
        if (w == c) return true;
    return false;
}

}  // namespace

bool ParseSqlPlus(std::wstring_view script, std::vector<Item>& items, std::string& error) {
    items.clear();
    std::wstring pending;
    int pendingLine = 0;
    bool blankLinesOn = false;
    bool lastEndedWithSemicolon = false;  // the last statement flushed ended with ";" (a following "/" reruns it)
    auto where = [](int line) { return "line " + std::to_string(line) + ": "; };

    auto flush = [&] {
        if (IsBlank(pending)) {
            pending.clear();
            return;
        }
        for (const auto& s : SplitStatements(pending, Dialect::Oracle)) {
            const int line = pendingLine + static_cast<int>(std::count(pending.begin(), pending.begin() + s.begin, L'\n'));
            items.push_back({Item::Type::Statement, pending.substr(s.begin, s.end - s.begin), false, line});
        }
        pending.clear();
    };

    // Lines, without their \r.
    std::vector<std::wstring_view> lines;
    for (size_t start = 0; start <= script.size();) {
        size_t nl = script.find(L'\n', start);
        if (nl == std::wstring_view::npos) nl = script.size();
        std::wstring_view l = script.substr(start, nl - start);
        if (!l.empty() && l.back() == L'\r') l.remove_suffix(1);
        lines.push_back(l);
        start = nl + 1;
        if (nl == script.size()) break;
    }
    if (lines.size() > 1 && lines.back().empty()) lines.pop_back();  // the file's final line feed is not a blank line

    for (size_t i = 0; i < lines.size(); ++i) {
        const int n = static_cast<int>(i) + 1;
        const std::wstring_view line = lines[i];
        const std::wstring_view trimmed = TrimView(line);
        bool semicolon = false;
        const bool between = Complete(pending, semicolon);
        if (between) {
            if (!IsBlank(pending)) {
                flush();
                lastEndedWithSemicolon = semicolon;
            }
            if (trimmed.empty()) continue;
            if (trimmed == L"/") {
                if (lastEndedWithSemicolon) {
                    error = where(n) + "a \"/\" straight after a statement that ended with \";\" makes SQL*Plus run it a "
                                       "second time. Remove one of them.";
                    return false;
                }
                continue;  // nothing in the buffer: SQL*Plus has nothing to run
            }
            lastEndedWithSemicolon = false;
            if (trimmed[0] == L'@') {
                const bool relative = trimmed.size() > 1 && trimmed[1] == L'@';
                const std::wstring path = IncludePath(Rest(trimmed, relative ? 2 : 1));
                if (path == L".sql") {
                    error = where(n) + "an @ with no file name.";
                    return false;
                }
                items.push_back({Item::Type::Include, path, relative, n});
                continue;
            }
            if (trimmed[0] == L'!' || trimmed[0] == L'$') {
                error = where(n) + "a script must not run programs on the machine (" + Narrow(trimmed.substr(0, 1)) + ").";
                return false;
            }
            const std::wstring word = FirstWord(trimmed);
            if (word == L"CONNECT" || word == L"CONN" || word == L"DISCONNECT" || word == L"DISC" || word == L"HOST" ||
                word == L"HO" || word == L"PASSWORD" || word == L"PASSW") {
                error = where(n) + Narrow(word) + " is not allowed: a script never changes the connection or runs programs.";
                return false;
            }
            if (word == L"EXIT" || word == L"QUIT") {
                items.push_back({Item::Type::Exit, std::wstring(trimmed), false, n});
                return true;  // SQL*Plus stops reading here
            }
            if (word == L"START" || word == L"STA") {
                items.push_back({Item::Type::Include, IncludePath(Rest(trimmed, word.size())), false, n});
                continue;
            }
            if (word == L"EXEC" || word == L"EXECUTE") {
                std::wstring call = Rest(trimmed, word.size());
                while (!call.empty() && (call.back() == L';' || call.back() == L' ')) call.pop_back();
                items.push_back({Item::Type::Statement, L"BEGIN " + call + L"; END;", false, n});
                continue;
            }
            if (word == L"SET") {
                const std::wstring second = FirstWord(TrimView(trimmed.substr(3)));
                const bool sql = second == L"TRANSACTION" || second == L"ROLE" || second == L"CONSTRAINT" || second == L"CONSTRAINTS";
                if (!sql) {
                    const std::wstring upper = ToUpperAscii(trimmed);
                    if (second == L"SQLBLANKLINES" || second == L"SQLBL")
                        blankLinesOn = upper.find(L" ON") != std::wstring::npos;
                    items.push_back({Item::Type::Skipped, std::wstring(trimmed), false, n});
                    continue;
                }
            } else if (IsSkippedCommand(word)) {
                items.push_back({Item::Type::Skipped, std::wstring(trimmed), false, n});
                continue;
            }
            // The start of a SQL statement or PL/SQL unit.
            pending.clear();
            pendingLine = n;
        } else if (trimmed.empty() && !blankLinesOn && !PendingIsPlSql(pending)) {
            error = where(n) + "a blank line inside a SQL statement: SQL*Plus stops reading the statement there (unless "
                               "the script sets SQLBLANKLINES ON). Remove the blank line.";
            return false;
        }
        pending += line;
        pending += L'\n';
    }
    bool semicolon = false;
    if (!Complete(pending, semicolon)) {
        error = where(pendingLine) + "the statement is never ended with \";\" or a \"/\" line, so SQL*Plus would not run it.";
        return false;
    }
    flush();
    return true;
}

// --------------------------------------------------------------------------------------------
// sqlcmd (issue #124)

namespace {

// The text ends inside a string, a quoted name or a block comment.
bool OpenAtEnd(std::wstring_view text) {
    const auto tokens = Lex(text, Dialect::SqlServer);
    if (tokens.empty()) return false;
    const Token& t = tokens.back();
    const std::wstring_view s = text.substr(t.begin, t.end - t.begin);
    if (t.kind == TokenKind::Comment) return s.starts_with(L"/*") && (s.size() < 4 || !s.ends_with(L"*/"));
    if (t.kind == TokenKind::String) return s.size() < 2 || s.back() != L'\'';  // N'...' too; an open one runs to the end
    if (t.kind == TokenKind::Quoted) return s.size() < 2 || s.back() != (s.front() == L'[' ? L']' : s.front());
    return false;
}

}  // namespace

bool ParseSqlcmd(std::wstring_view script, std::vector<Item>& items, std::string& error) {
    items.clear();
    std::wstring pending;
    int pendingLine = 0;
    auto where = [](int line) { return "line " + std::to_string(line) + ": "; };
    auto flush = [&]() -> bool {
        if (IsBlank(pending)) {
            pending.clear();
            return true;
        }
        if (pending.find(L"$(") != std::wstring::npos) {
            error = where(pendingLine) + "$( in a batch: sqlcmd would read it as a scripting variable and substitute it. "
                                         "Write the value itself.";
            return false;
        }
        std::wstring_view text = TrimView(pending);
        items.push_back({Item::Type::Statement, std::wstring(text), false, pendingLine});
        pending.clear();
        return true;
    };
    int n = 0;
    for (size_t start = 0; start <= script.size();) {
        size_t nl = script.find(L'\n', start);
        if (nl == std::wstring_view::npos) nl = script.size();
        std::wstring_view line = script.substr(start, nl - start);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        start = nl + 1;
        ++n;
        const std::wstring_view trimmed = TrimView(line);
        const bool inBatch = !IsBlank(pending);
        // GO [count], alone on its line.
        if (trimmed.size() >= 2 && EqualsNoCase(trimmed.substr(0, 2), L"GO") &&
            (trimmed.size() == 2 || std::iswspace(trimmed[2]))) {
            const std::wstring_view count = TrimView(trimmed.substr(2));
            const bool digits = std::all_of(count.begin(), count.end(), [](wchar_t c) { return std::iswdigit(c) != 0; });
            if (digits) {
                if (!count.empty() && count != L"1") {
                    error = where(n) + "GO " + Narrow(count) + " runs the batch " + Narrow(count) + " times. Write it out.";
                    return false;
                }
                if (inBatch && OpenAtEnd(pending)) {
                    error = where(n) + "a GO line inside a string or comment: sqlcmd ends the batch there anyway.";
                    return false;
                }
                if (!flush()) return false;
                if (nl == script.size()) break;
                continue;
            }
        }
        const bool command = !trimmed.empty() && (trimmed[0] == L':' || trimmed.starts_with(L"!!"));
        const std::wstring word = command && trimmed[0] == L':' ? FirstWord(trimmed.substr(1)) : FirstWord(trimmed);
        const bool exitWord = !inBatch && (word == L"EXIT" || word == L"QUIT") &&
                              (command || TrimView(trimmed.substr(word.size())).empty() || trimmed[word.size()] == L'(');
        if ((command || exitWord) && !(inBatch && OpenAtEnd(pending))) {
            if (inBatch && !exitWord) {
                error = where(n) + "a sqlcmd command inside a batch: end the batch with GO first.";
                return false;
            }
            if (trimmed.starts_with(L"!!") || word == L"CONNECT" || word == L"ED" || word == L"RESET") {
                std::wstring lower = word;
                for (auto& ch : lower) ch = static_cast<wchar_t>(std::towlower(ch));
                error = where(n) + (trimmed.starts_with(L"!!") ? std::string("!!") : ":" + Narrow(lower)) +
                        " is not allowed: a script never changes the connection, runs programs or edits its batch.";
                return false;
            }
            if (word == L"SETVAR") {
                error = where(n) + ":setvar is not allowed: the app runs the script as written, without sqlcmd's variables.";
                return false;
            }
            if (word == L"EXIT" || word == L"QUIT") {
                if (inBatch) {
                    error = where(n) + "EXIT inside a batch: end the batch with GO first.";
                    return false;
                }
                const std::wstring_view rest = TrimView(trimmed.substr((command ? 1 : 0) + word.size()));
                if (!rest.empty() && rest != L"()") {
                    error = where(n) + "EXIT with a query: leave it out; the runner ends the script.";
                    return false;
                }
                items.push_back({Item::Type::Exit, std::wstring(trimmed), false, n});
                return true;
            }
            if (word == L"R") {
                std::wstring path(TrimView(trimmed.substr(2)));
                if (path.size() >= 2 && path.front() == L'"' && path.back() == L'"') path = path.substr(1, path.size() - 2);
                if (path.empty()) {
                    error = where(n) + ":r with no file name.";
                    return false;
                }
                items.push_back({Item::Type::Include, path, false, n});
                continue;
            }
            for (const wchar_t* skipped : {L"ON", L"OUT", L"ERROR", L"XML", L"PERFTRACE", L"HELP", L"LIST", L"LISTVAR", L"SERVERLIST"})
                if (word == skipped) {
                    items.push_back({Item::Type::Skipped, std::wstring(trimmed), false, n});
                    goto next;
                }
            error = where(n) + "an unknown sqlcmd command: " + Narrow(trimmed) + ".";
            return false;
        }
        if (!inBatch) {
            if (trimmed.empty()) continue;
            pending.clear();
            pendingLine = n;
        }
        pending += line;
        pending += L'\n';
    next:
        if (nl == script.size()) break;
    }
    if (OpenAtEnd(pending)) {
        error = where(pendingLine) + "the batch ends inside a string or comment.";
        return false;
    }
    return flush();
}

bool ParseScript(std::wstring_view script, Dialect dialect, std::vector<Item>& items, std::string& error) {
    return dialect == Dialect::SqlServer ? ParseSqlcmd(script, items, error) : ParseSqlPlus(script, items, error);
}

bool ResolveInclude(std::wstring_view baseFolder, std::wstring_view path, std::wstring& resolved) {
    if (path.empty() || path[0] == L'/' || path[0] == L'\\' || path.find(L':') != std::wstring_view::npos) return false;
    std::vector<std::wstring> parts;
    auto add = [&](std::wstring_view s) {
        size_t start = 0;
        while (start <= s.size()) {
            size_t end = s.find_first_of(L"/\\", start);
            if (end == std::wstring_view::npos) end = s.size();
            const std::wstring_view part = s.substr(start, end - start);
            if (part == L"..") {
                if (parts.empty()) return false;
                parts.pop_back();
            } else if (!part.empty() && part != L".") {
                parts.emplace_back(part);
            }
            start = end + 1;
        }
        return true;
    };
    if (!add(baseFolder) || !add(path) || parts.empty()) return false;
    resolved.clear();
    for (const auto& p : parts) resolved += (resolved.empty() ? L"" : L"\\") + p;
    return true;
}

namespace {

bool Expand(const std::wstring& file, const Reader& read, std::vector<ExpandedStatement>& out, std::vector<std::wstring>& files,
            std::vector<std::wstring>& stack, bool& exited, std::string& error, Dialect dialect) {
    if (stack.size() >= 8) {
        error = Narrow(file) + ": includes are nested more than 8 deep.";
        return false;
    }
    for (const auto& s : stack)
        if (EqualsNoCase(s, file)) {
            error = Narrow(file) + " includes itself.";
            return false;
        }
    std::wstring text;
    std::string why;
    if (!read(file, text, why)) {
        error = Narrow(file) + ": " + why;
        return false;
    }
    if (std::none_of(files.begin(), files.end(), [&](const std::wstring& f) { return EqualsNoCase(f, file); })) files.push_back(file);
    std::vector<Item> items;
    if (!ParseScript(text, dialect, items, why)) {
        error = Narrow(file) + ", " + why;
        return false;
    }
    const size_t slash = file.find_last_of(L'\\');
    const std::wstring folder = slash == std::wstring::npos ? std::wstring() : file.substr(0, slash);
    stack.push_back(file);
    for (const auto& item : items) {
        if (item.type == Item::Type::Statement) {
            out.push_back({item.text, file, item.line});
        } else if (item.type == Item::Type::Include) {
            std::wstring target;
            if (!ResolveInclude(item.relativeToScript ? folder : std::wstring(), item.text, target)) {
                error = Narrow(file) + ", line " + std::to_string(item.line) + ": \"" + Narrow(item.text) +
                        "\" is outside the instance folder.";
                return false;
            }
            if (!Expand(target, read, out, files, stack, exited, error, dialect)) return false;
            if (exited) break;
        } else if (item.type == Item::Type::Exit) {
            exited = true;
            break;
        }
    }
    stack.pop_back();
    return true;
}

}  // namespace

bool ExpandScript(const std::wstring& scriptRelative, const Reader& read, std::vector<ExpandedStatement>& out,
                  std::vector<std::wstring>& files, std::string& error, Dialect dialect) {
    out.clear();
    files.clear();
    std::vector<std::wstring> stack;
    bool exited = false;
    return Expand(scriptRelative, read, out, files, stack, exited, error, dialect);
}

}  // namespace sqc::scripts
