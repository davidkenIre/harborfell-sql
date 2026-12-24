#include "Debugger.h"

#include <algorithm>
#include <cstdlib>
#include <cwctype>

#include "Sql.h"
#include "Text.h"

namespace sqc::debug {

namespace {

// The block's answer about a stop, the same for SYNCHRONIZE and CONTINUE: ri is the runtime
// info, r the call's result. Reasons and unit types become words here, by DBMS_DEBUG's own
// constant names, so no number of theirs is written into this app.
const char* kStopOutputsText =
    "  :o1 := r;\n"
    "  :o2 := case ri.reason\n"
    "    when dbms_debug.reason_none then 'none'\n"
    "    when dbms_debug.reason_interpreter_starting then 'starting'\n"
    "    when dbms_debug.reason_breakpoint then 'breakpoint'\n"
    "    when dbms_debug.reason_enter then 'enter'\n"
    "    when dbms_debug.reason_return then 'return'\n"
    "    when dbms_debug.reason_finish then 'finish'\n"
    "    when dbms_debug.reason_line then 'line'\n"
    "    when dbms_debug.reason_interrupt then 'interrupt'\n"
    "    when dbms_debug.reason_exception then 'exception'\n"
    "    when dbms_debug.reason_unhandled then 'unhandled'\n"
    "    when dbms_debug.reason_handler then 'handler'\n"
    "    when dbms_debug.reason_exit then 'exit'\n"
    "    when dbms_debug.reason_knl_exit then 'knl_exit'\n"
    "    when dbms_debug.reason_abort then 'abort'\n"
    "    when dbms_debug.reason_timeout then 'timeout'\n"
    "    when dbms_debug.reason_instantiate then 'instantiate'\n"
    "    when dbms_debug.reason_sql then 'sql'\n"
    "    else to_char(ri.reason) end;\n"
    "  :o3 := ri.terminated;\n"
    "  :o4 := ri.program.owner;\n"
    "  :o5 := ri.program.name;\n"
    "  :o6 := case ri.program.libunittype\n"
    "    when dbms_debug.libunittype_procedure then 'PROCEDURE'\n"
    "    when dbms_debug.libunittype_function then 'FUNCTION'\n"
    "    when dbms_debug.libunittype_package then 'PACKAGE'\n"
    "    when dbms_debug.libunittype_package_body then 'PACKAGE BODY'\n"
    "    when dbms_debug.libunittype_trigger then 'TRIGGER'\n"
    "    when dbms_debug.libunittype_cursor then 'ANONYMOUS BLOCK'\n"
    // Types have no constant of their own: their kglobtyp numbers, 13 and 14.
    "    when 13 then 'TYPE'\n"
    "    when 14 then 'TYPE BODY'\n"
    "    else to_char(ri.program.libunittype) end;\n"
    "  :o7 := ri.line#;\n"
    "  :o8 := ri.stackdepth;\n"
    "  :o9 := ri.breakpoint;\n"
    "  :o10 := ri.oer;\n"
    "  :o11 := case when ri.program.namespace = dbms_debug.namespace_pkg_body then 1 else 0 end;\n";

const char* kInfo = "dbms_debug.info_getstackdepth + dbms_debug.info_getbreakpoint + dbms_debug.info_getlineinfo + "
                    "dbms_debug.info_getoerinfo";

int ToInt(const std::optional<std::string>& s) { return s ? std::atoi(s->c_str()) : 0; }
std::string ToText(const std::optional<std::string>& s) { return s ? *s : std::string(); }

std::string QuoteIdentifier(const std::string& name) {
    std::string out = "\"";
    for (char c : name) {
        if (c == '"') out += '"';
        out += c;
    }
    return out + "\"";
}

}  // namespace

std::string Quote(const std::string& text) {
    std::string out = "'";
    for (char c : text) {
        if (c == '\'') out += '\'';
        out += c;
    }
    return out + "'";
}

std::string InitializeBlock() {
    // DEBUG_ON(no_client_side_plsql_engine => TRUE): the code runs in the server, which is the
    // only place it can run for us. immediate => FALSE: debugging starts with the next call the
    // session makes - the user's block - not inside this one.
    return "declare\n  id varchar2(64);\nbegin\n  id := dbms_debug.initialize();\n  dbms_debug.debug_on(true, false);\n"
           "  :o1 := id;\nend;";
}

std::string AttachBlock(const std::string& sessionId) {
    return "begin\n  dbms_debug.attach_session(" + Quote(sessionId) + ");\nend;";
}

std::string DetachBlock() { return "begin\n  dbms_debug.detach_session;\nend;"; }

std::string SynchronizeBlock() {
    return std::string("declare\n  ri dbms_debug.runtime_info;\n  r binary_integer;\nbegin\n  r := dbms_debug.synchronize(ri, ") + kInfo +
           ");\n" + kStopOutputsText + "end;";
}

std::string ContinueBlock(Step step, bool stopOnExceptions) {
    std::string flags;
    switch (step) {
        case Step::Run: flags = "0"; break;
        case Step::Over: flags = "dbms_debug.break_next_line"; break;
        // Into is the next line OR the next call, whichever comes first: break_any_call alone
        // skips every line until a call (found on the test server: from a block's first line it went
        // straight into the procedure it calls, past the lines before the call).
        case Step::Into: flags = "dbms_debug.break_next_line + dbms_debug.break_any_call"; break;
        case Step::Out: flags = "dbms_debug.break_any_return"; break;
        case Step::Abort: flags = "dbms_debug.abort_execution"; break;
    }
    if (stopOnExceptions && step != Step::Abort) flags += " + dbms_debug.break_exception";
    return std::string("declare\n  ri dbms_debug.runtime_info;\n  r binary_integer;\nbegin\n  r := dbms_debug.continue(ri, ") + flags + ", " +
           kInfo + ");\n" + kStopOutputsText + "end;";
}

Stop ParseStop(const std::vector<std::optional<std::string>>& o) {
    Stop s;
    if (o.size() < kStopOutputs) return s;
    s.result = ToInt(o[0]);
    s.reason = ToText(o[1]);
    s.terminated = ToInt(o[2]) != 0;
    s.owner = ToText(o[3]);
    s.name = ToText(o[4]);
    s.unitType = ToText(o[5]);
    s.line = ToInt(o[6]);
    s.depth = ToInt(o[7]);
    s.breakpoint = ToInt(o[8]);
    s.oer = ToInt(o[9]);
    s.body = ToInt(o[10]) != 0;
    return s;
}

std::string SetBreakpointBlock(const Location& at) {
    // A breakpoint names the program by its namespace: a specification or a standalone unit,
    // a body, or a trigger. The line is the source's, as ALL_SOURCE numbers it.
    std::string ns = "dbms_debug.namespace_pkgspec_or_toplevel";
    if (at.type == ObjectType::Trigger)
        ns = "dbms_debug.namespace_trigger";
    else if (at.body && (at.type == ObjectType::Package || at.type == ObjectType::Type))
        ns = "dbms_debug.namespace_pkg_body";
    return "declare\n  p dbms_debug.program_info;\n  bp binary_integer;\n  r binary_integer;\nbegin\n"
           "  p.namespace := " + ns + ";\n  p.owner := " + Quote(at.owner) + ";\n  p.name := " + Quote(at.name) +
           ";\n  p.dblink := null;\n  p.entrypointname := null;\n  r := dbms_debug.set_breakpoint(p, " + std::to_string(at.line) +
           ", bp);\n  :o1 := r;\n  :o2 := bp;\nend;";
}

std::string DeleteBreakpointBlock(int number) {
    return "declare\n  r binary_integer;\nbegin\n  r := dbms_debug.delete_breakpoint(" + std::to_string(number) + ");\n  :o1 := r;\nend;";
}

std::string GetValueBlock(const std::string& variable, int frame) {
    return "declare\n  v varchar2(4000);\n  r binary_integer;\nbegin\n  r := dbms_debug.get_value(" + Quote(variable) + ", " +
           std::to_string(frame) + ", v, null);\n  :o1 := r;\n  :o2 := v;\nend;";
}

std::string BacktraceBlock() {
    return "declare\n  bt dbms_debug.backtrace_table;\n  s varchar2(4000);\n  i binary_integer;\nbegin\n"
           "  dbms_debug.print_backtrace(bt);\n  i := bt.first;\n  while i is not null loop\n"
           "    s := s || bt(i).owner || '|' || bt(i).name || '|' || bt(i).libunittype || '|' || bt(i).line# || '|' ||\n"
           "         case bt(i).namespace when dbms_debug.namespace_pkg_body then 'B' else 'S' end || chr(10);\n"
           "    i := bt.next(i);\n  end loop;\n  :o1 := s;\nend;";
}

std::vector<Frame> ParseBacktrace(const std::string& text) {
    std::vector<Frame> frames;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(start, end - start);
        start = end + 1;
        std::vector<std::string> parts;
        size_t p = 0;
        for (;;) {
            const size_t bar = line.find('|', p);
            parts.push_back(line.substr(p, bar == std::string::npos ? std::string::npos : bar - p));
            if (bar == std::string::npos) break;
            p = bar + 1;
        }
        if (parts.size() < 4) continue;
        Frame f;
        f.owner = parts[0];
        f.name = parts[1];
        const int type = std::atoi(parts[2].c_str());
        // DBMS_DEBUG's libunittype numbers, as its specification declares them.
        f.unitType = type == 7 ? "PROCEDURE" : type == 8 ? "FUNCTION" : type == 9 ? "PACKAGE" : type == 11 ? "PACKAGE BODY"
                   : type == 12 ? "TRIGGER" : type == 13 ? "TYPE" : type == 14 ? "TYPE BODY" : "ANONYMOUS BLOCK";
        // As in a stop, libunittype comes back empty for stored code (a 19c server): left for the
        // engine to look up rather than called an anonymous block (issue #52).
        if (parts[2].empty() && !f.name.empty()) f.unitType.clear();
        f.line = std::atoi(parts[3].c_str());
        f.body = parts.size() > 4 && parts[4] == "B";
        frames.push_back(f);
    }
    // print_backtrace numbers the outermost call 1; the debugger shows the innermost first.
    return std::vector<Frame>(frames.rbegin(), frames.rend());
}

std::string ResultText(int code) {
    switch (code) {
        case 0: return "success";
        case 1: return "no such frame";
        case 2: return "the program was compiled without debug information";
        case 3: return "no such variable or parameter";
        case 4: return "the debug information is unreadable";
        case 5: case 6: return "the value breaks a constraint";
        case 7: return "the value is not valid";
        case 12: return "no code on that line";
        case 13: return "no such breakpoint";
        case 16: return "a breakpoint cannot be set there";
        case 18: return "an index-by table cannot be read whole";
        case 31: return "timed out";
        case 32: return "NULL";
        case 40: return "NULL";  // a collection, NULL rather than empty (issue #78)
        default: return "error " + std::to_string(code);
    }
}

std::string PrivilegesQuery() {
    return "SELECT privilege FROM session_privs WHERE privilege IN ('DEBUG CONNECT SESSION', 'DEBUG ANY PROCEDURE')";
}

std::string DebugInfoQuery(const std::string& owner, const std::string& name, const std::string& catalogType) {
    return "SELECT CASE WHEN plsql_debug = 'TRUE' THEN 'Y' ELSE 'N' END FROM all_plsql_object_settings WHERE owner = " + Quote(owner) +
           " AND name = " + Quote(name) + " AND type = " + Quote(catalogType);
}

std::string CompileDebugStatement(const ObjectInfo& object, bool body) {
    const std::string target = QuoteIdentifier(object.schema) + "." + QuoteIdentifier(object.name);
    switch (object.type) {
        case ObjectType::Procedure: return "ALTER PROCEDURE " + target + " COMPILE DEBUG";
        case ObjectType::Function: return "ALTER FUNCTION " + target + " COMPILE DEBUG";
        case ObjectType::Trigger: return "ALTER TRIGGER " + target + " COMPILE DEBUG";
        case ObjectType::Package: return "ALTER PACKAGE " + target + " COMPILE DEBUG" + (body ? " BODY" : "");
        case ObjectType::Type: return "ALTER TYPE " + target + " COMPILE DEBUG" + (body ? " BODY" : "");
        default: return {};
    }
}

}  // namespace sqc::debug

// --- The editor's side (issue #50) ------------------------------------------------------

namespace sqc::debug {

namespace {

// statementEnd: also the ";" and SQL*Plus "/" a statement ends with.
std::wstring TrimW(const std::wstring& s, bool statementEnd = false) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && (iswspace(s[b - 1]) || (statementEnd && (s[b - 1] == L';' || s[b - 1] == L'/')))) --b;
    return s.substr(a, b - a);
}

// The first word, upper-cased: "begin", "Exec"...
std::wstring FirstWord(const std::wstring& s) {
    size_t e = 0;
    while (e < s.size() && (iswalnum(s[e]) || s[e] == L'_')) ++e;
    return ToUpperAscii(s.substr(0, e));
}

std::vector<std::wstring> SplitTabs(const std::wstring& line) {
    std::vector<std::wstring> out;
    size_t p = 0;
    for (;;) {
        const size_t t = line.find(L'\t', p);
        out.push_back(line.substr(p, t == std::wstring::npos ? std::wstring::npos : t - p));
        if (t == std::wstring::npos) return out;
        p = t + 1;
    }
}

}  // namespace

bool UnitObject(const std::string& unitType, ObjectType& type, bool& body) {
    body = unitType == "PACKAGE BODY" || unitType == "TYPE BODY";
    if (unitType == "PROCEDURE") type = ObjectType::Procedure;
    else if (unitType == "FUNCTION") type = ObjectType::Function;
    else if (unitType == "TRIGGER") type = ObjectType::Trigger;
    else if (unitType == "PACKAGE" || unitType == "PACKAGE BODY") type = ObjectType::Package;
    else if (unitType == "TYPE" || unitType == "TYPE BODY") type = ObjectType::Type;
    else return false;
    return true;
}

int SourceStartLine(const std::wstring& text) {
    int line = 0;
    bool inComment = false;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        std::wstring s = TrimW(text.substr(start, end - start));
        if (inComment) {
            const size_t close = s.find(L"*/");
            if (close != std::wstring::npos) {
                inComment = false;
                s = TrimW(s.substr(close + 2));
            } else {
                s.clear();
            }
        }
        if (s.rfind(L"/*", 0) == 0 && s.find(L"*/") == std::wstring::npos) {
            inComment = true;
            s.clear();
        }
        if (!s.empty() && s.rfind(L"--", 0) != 0 && !(s.rfind(L"/*", 0) == 0 && s.size() >= 4 && s.substr(s.size() - 2) == L"*/"))
            return FirstWord(s) == L"CREATE" ? line : 0;
        ++line;
        start = end + 1;
    }
    return 0;
}

std::wstring AsBlock(const std::wstring& statement) {
    const std::wstring s = TrimW(statement, true);
    const std::wstring first = FirstWord(s);
    if (first == L"BEGIN" || first == L"DECLARE") return s + L";";
    if (first == L"EXEC" || first == L"EXECUTE" || first == L"CALL") {
        const std::wstring rest = TrimW(s.substr(first.size()), true);
        if (rest.empty()) return {};
        return L"BEGIN\n  " + rest + L";\nEND;";
    }
    return {};
}

namespace {

// A condition can hold anything typed, tabs and line breaks included.
std::wstring EscapeField(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (c == L'\\') out += L"\\\\";
        else if (c == L'\t') out += L"\\t";
        else if (c == L'\n') out += L"\\n";
        else if (c == L'\r') out += L"\\r";
        else out += c;
    }
    return out;
}

std::wstring UnescapeField(const std::wstring& s) {
    std::wstring out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != L'\\' || i + 1 == s.size()) {
            out += s[i];
            continue;
        }
        const wchar_t n = s[++i];
        out += n == L't' ? L'\t' : n == L'n' ? L'\n' : n == L'r' ? L'\r' : n;
    }
    return out;
}

}  // namespace

std::wstring SaveBreakpoints(const std::vector<ObjectBreakpoints>& all) {
    std::wstring out;
    for (const ObjectBreakpoints& o : all) {
        if (o.lines.empty()) continue;
        out += o.profileId + L"\t" + Widen(o.owner) + L"\t" + Widen(o.name) + L"\t" + std::to_wstring(static_cast<int>(o.type)) + L"\t" +
               (o.body ? L"1" : L"0") + L"\t";
        for (size_t i = 0; i < o.lines.size(); ++i) out += (i ? L"," : L"") + std::to_wstring(o.lines[i]);
        for (const auto& [line, opt] : o.options)
            if (opt.Any() && std::find(o.lines.begin(), o.lines.end(), line) != o.lines.end())
                out += L"\t" + std::to_wstring(line) + L":" + std::to_wstring(opt.hitCount) + L":" + EscapeField(opt.condition);
        out += L"\n";
    }
    return out;
}

std::vector<ObjectBreakpoints> LoadBreakpoints(const std::wstring& text) {
    std::vector<ObjectBreakpoints> all;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        const auto f = SplitTabs(text.substr(start, end - start));
        start = end + 1;
        if (f.size() < 6) continue;
        ObjectBreakpoints o;
        o.profileId = f[0];
        o.owner = Narrow(f[1]);
        o.name = Narrow(f[2]);
        const int type = _wtoi(f[3].c_str());
        if (type < 0 || type >= kObjectTypeCount) continue;
        o.type = static_cast<ObjectType>(type);
        o.body = f[4] == L"1";
        size_t p = 0;
        while (p < f[5].size()) {
            const int n = _wtoi(f[5].c_str() + p);
            if (n > 0) o.lines.push_back(n);
            const size_t comma = f[5].find(L',', p);
            if (comma == std::wstring::npos) break;
            p = comma + 1;
        }
        std::sort(o.lines.begin(), o.lines.end());
        o.lines.erase(std::unique(o.lines.begin(), o.lines.end()), o.lines.end());
        for (size_t k = 6; k < f.size(); ++k) {  // issue #77: "line:hitCount:condition"
            const size_t a = f[k].find(L':'), b = a == std::wstring::npos ? a : f[k].find(L':', a + 1);
            if (b == std::wstring::npos) continue;
            const int line = _wtoi(f[k].substr(0, a).c_str());
            BreakpointOptions opt;
            opt.hitCount = _wtoi(f[k].substr(a + 1, b - a - 1).c_str());
            opt.condition = UnescapeField(f[k].substr(b + 1));
            if (opt.Any() && std::find(o.lines.begin(), o.lines.end(), line) != o.lines.end()) o.options[line] = opt;
        }
        if (!o.lines.empty()) all.push_back(std::move(o));
    }
    return all;
}


// --- Inspecting a stop (issue #52) ---

namespace {

struct ScanToken {
    std::wstring up;  // upper-cased text; a quoted identifier without its quotes, as it is
    int line = 1;
    bool word = false;  // a keyword or identifier (not a string, number or operator)
    bool quoted = false;
};

std::vector<ScanToken> ScanTokens(const std::wstring& source) {
    std::vector<ScanToken> out;
    int line = 1;
    uint32_t counted = 0;
    for (const Token& t : Lex(source, Dialect::Oracle)) {
        for (; counted < t.begin; ++counted)
            if (source[counted] == L'\n') ++line;
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline || t.kind == TokenKind::Comment) continue;
        ScanToken s;
        s.line = line;
        const std::wstring text = source.substr(t.begin, t.end - t.begin);
        s.quoted = t.kind == TokenKind::Quoted;
        s.word = s.quoted || t.kind == TokenKind::Keyword || t.kind == TokenKind::Identifier || t.kind == TokenKind::Function;
        s.up = s.quoted ? text.substr(1, text.size() >= 2 ? text.size() - 2 : 0) : ToUpperAscii(text);
        out.push_back(std::move(s));
    }
    return out;
}

// A declared type, from token i on (issue #78): up to the end of the declaration - ";", ":=",
// DEFAULT, NOT NULL, or the "," or ")" closing a parameter or field - at its own paren depth.
// A parameter's mode (IN OUT NOCOPY) and CONSTANT are not part of it. Words are joined by a
// space, anything else is not: "VARCHAR2(10)", "EMP%ROWTYPE", "TIMESTAMP WITH TIME ZONE".
// ":=" may come as ":" then "=": the lexer reads ":x" as a bind, so it does not keep ":=" whole.
std::string TypeText(const std::vector<ScanToken>& tokens, size_t& i, bool stopAtIndex) {
    std::wstring out;
    int depth = 0;
    bool lastWord = false;
    for (; i < tokens.size(); ++i) {
        const ScanToken& t = tokens[i];
        const std::wstring& u = t.up;
        if (depth == 0 && !t.quoted &&
            (u == L";" || u == L"," || u == L")" || u == L":" || u.rfind(L":=", 0) == 0 || u == L"DEFAULT" || u == L"NOT" || (stopAtIndex && u == L"INDEX")))
            break;
        if (u == L"(") ++depth;
        if (u == L")") --depth;
        if (t.word && lastWord) out += L' ';
        out += u;
        lastWord = t.word;
    }
    return Narrow(out);
}

std::string TypeAt(const std::vector<ScanToken>& tokens, size_t i, bool parameter) {
    while (i < tokens.size() && !tokens[i].quoted &&
           ((parameter && (tokens[i].up == L"IN" || tokens[i].up == L"OUT" || tokens[i].up == L"NOCOPY")) ||
            tokens[i].up == L"CONSTANT"))
        ++i;
    return TypeText(tokens, i, false);
}

// The scan behind ScopeAt and PackageVariables. Blocks are tracked as a stack:
//   PROCEDURE / FUNCTION name (params) IS|AS  declarations  BEGIN ... END
//   DECLARE declarations BEGIN ... END,   and   PACKAGE [BODY] name IS|AS declarations [BEGIN ...] END
// A header that ends in ";" instead of IS was a forward declaration or a specification's.
// In a body BEGIN and CASE open and END closes - END IF and END LOOP close nothing, since IF
// and LOOP are not counted - so a CASE expression's bare END balances its CASE.
struct ScopeScan {
    enum class State { Header, Declarations, Body };
    struct Block {
        State state = State::Header;
        bool package = false;
        int depth = 0;  // BEGIN / CASE open in the body
        int parens = 0;  // in the header's parameter list
        bool expectName = false;
        std::vector<std::string> names;
        std::vector<std::string> types;  // names[i]'s declared type (issue #78)
    };
    std::vector<Block> stack;
    std::vector<std::string> packageNames;
    std::map<std::string, std::string> packageTypes;
    bool statementStart = true;
    bool skipToSemicolon = false;

    void Run(const std::vector<ScanToken>& tokens, int stopLine, std::vector<std::string>* atLine,
             std::map<std::string, std::string>* types = nullptr) {
        bool captured = false;
        for (size_t i = 0; i < tokens.size(); ++i) {
            const ScanToken& t = tokens[i];
            if (atLine && !captured && t.line > stopLine) {
                Capture(*atLine);
                if (types) CaptureTypes(*types);
                captured = true;
            }
            const std::wstring& u = t.up;
            const std::wstring next = i + 1 < tokens.size() ? tokens[i + 1].up : L"";
            if (skipToSemicolon) {
                if (u == L";") skipToSemicolon = false, statementStart = true;
                continue;
            }
            Block* b = stack.empty() ? nullptr : &stack.back();
            const bool start = statementStart;
            statementStart = u == L";";
            if (!t.quoted && (u == L"PROCEDURE" || u == L"FUNCTION") && (!b || b->state != State::Body)) {
                stack.push_back({});
                continue;
            }
            if (!t.quoted && u == L"PACKAGE" && !b) {
                Block p;
                p.package = true;
                stack.push_back(p);
                continue;
            }
            if (!t.quoted && u == L"DECLARE") {
                Block d;
                d.state = State::Declarations;
                stack.push_back(d);
                statementStart = true;
                continue;
            }
            if (!b) {
                // An anonymous block without DECLARE, or a trigger's body: a block of no names.
                if (!t.quoted && u == L"BEGIN") {
                    Block d;
                    d.state = State::Body;
                    d.depth = 1;
                    stack.push_back(d);
                }
                continue;
            }
            switch (b->state) {
                case State::Header:
                    if (u == L"(") {
                        if (++b->parens == 1) b->expectName = true;
                    } else if (u == L")") {
                        --b->parens;
                    } else if (b->parens == 1 && u == L",") {
                        b->expectName = true;
                    } else if (b->parens == 1 && b->expectName && t.word) {
                        b->names.push_back(Narrow(u));
                        b->types.push_back(TypeAt(tokens, i + 1, true));
                        b->expectName = false;
                    } else if (b->parens == 0 && !t.quoted && (u == L"IS" || u == L"AS")) {
                        b->state = State::Declarations;
                        statementStart = true;
                    } else if (b->parens == 0 && u == L";") {
                        stack.pop_back();  // only declared here: its body is elsewhere
                    }
                    break;
                case State::Declarations:
                    if (!t.quoted && u == L"BEGIN") {
                        b->state = State::Body;
                        b->depth = 1;
                    } else if (!t.quoted && u == L"END" && start) {
                        Close();  // a package specification's end
                    } else if (start && t.word &&
                               (t.quoted || (u != L"CURSOR" && u != L"TYPE" && u != L"SUBTYPE" && u != L"PRAGMA")) &&
                               next != L"EXCEPTION") {
                        b->names.push_back(Narrow(u));
                        b->types.push_back(TypeAt(tokens, i + 1, false));
                    }
                    break;
                case State::Body:
                    if (t.quoted) break;
                    if (u == L"BEGIN" || u == L"CASE") {
                        ++b->depth;
                    } else if (u == L"END") {
                        if (next == L"IF" || next == L"LOOP") {
                            ++i;  // END IF / END LOOP: closes nothing counted
                        } else {
                            if (next == L"CASE") ++i;
                            if (--b->depth == 0) Close();
                        }
                    } else if (u == L"FOR" && i + 2 < tokens.size() && tokens[i + 1].word && tokens[i + 2].up == L"IN") {
                        b->names.push_back(Narrow(tokens[i + 1].up));  // the loop's index or record
                        b->types.emplace_back();
                    }
                    break;
            }
        }
        if (atLine && !captured) {
            Capture(*atLine);
            if (types) CaptureTypes(*types);
        }
    }

    void Close() {
        if (stack.back().package) {
            packageNames.insert(packageNames.end(), stack.back().names.begin(), stack.back().names.end());
            for (size_t k = 0; k < stack.back().names.size(); ++k) packageTypes[stack.back().names[k]] = stack.back().types[k];
        }
        stack.pop_back();
        // "END name;": the name is the closed block's, not a declaration in the one around it.
        skipToSemicolon = true;
    }

    void Capture(std::vector<std::string>& out) const {
        for (const Block& b : stack)
            if (!b.package)
                for (const std::string& n : b.names)
                    if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
    }
    // The types of the blocks open now, the innermost's winning, as its names hide the others'.
    void CaptureTypes(std::map<std::string, std::string>& out) const {
        for (const Block& b : stack)
            for (size_t k = 0; k < b.names.size(); ++k) out[b.names[k]] = b.types[k];
    }
};

// One GET_VALUE per name, each answering in its own out-bind: one answer in a single bind
// would have to fit 4000 bytes for all of them.
std::string ValueCalls(const std::vector<std::string>& names, const std::string& where) {
    std::string b;
    for (size_t i = 0; i < names.size(); ++i)
        b += "  v := null;\n  r := dbms_debug.get_value(" + Quote(names[i]) + ", " + where + ", v, null);\n  :o" +
             std::to_string(i + 1) + " := r || chr(31) || substr(v, 1, " + std::to_string(kValueMax) + ");\n";
    return b;
}

}  // namespace

Scope ScopeAt(const std::wstring& source, int line) {
    ScopeScan scan;
    Scope s;
    scan.Run(ScanTokens(source), line, &s.locals, &s.types);
    // The package's variables are known by the end of its declarations; a routine above them
    // in the body cannot see later ones, but asking for them only costs a "no such variable".
    ScopeScan whole;
    whole.Run(ScanTokens(source), 0, nullptr);
    s.package = whole.packageNames;
    for (const auto& [n, type] : whole.packageTypes) s.types.emplace(n, type);  // a local of the name wins
    for (const ScopeScan::Block& b : scan.stack)
        if (b.package)
            for (const std::string& n : b.names)
                if (std::find(s.package.begin(), s.package.end(), n) == s.package.end()) s.package.push_back(n);
    return s;
}

std::map<std::string, TypeInfo> LocalTypes(const std::wstring& source) {
    const auto tokens = ScanTokens(source);
    std::map<std::string, TypeInfo> out;
    auto is = [&](size_t k, const wchar_t* w) { return k < tokens.size() && !tokens[k].quoted && tokens[k].up == w; };
    for (size_t i = 0; i + 3 < tokens.size(); ++i) {
        if (!is(i, L"TYPE") || !tokens[i + 1].word || !(is(i + 2, L"IS") || is(i + 2, L"AS"))) continue;
        // A statement's start only: "TYPE" is also a column name and an attribute's.
        if (i > 0 && !is(i - 1, L";") && !is(i - 1, L"IS") && !is(i - 1, L"AS") && !is(i - 1, L"DECLARE")) continue;
        const std::string name = Narrow(tokens[i + 1].up);
        size_t k = i + 3;
        TypeInfo t;
        if (is(k, L"RECORD") && is(k + 1, L"(")) {
            t.kind = Variable::Kind::Record;
            k += 2;
            while (k < tokens.size() && tokens[k].word) {
                const std::string field = Narrow(tokens[k].up);
                ++k;
                t.fields.emplace_back(field, TypeText(tokens, k, false));
                // Past NOT NULL and a default, to the "," before the next field or the ")".
                int depth = 0;
                for (; k < tokens.size(); ++k) {
                    if (tokens[k].up == L"(") ++depth;
                    if (tokens[k].up == L")" && depth-- == 0) break;
                    if (tokens[k].up == L"," && depth == 0) break;
                }
                if (k >= tokens.size() || tokens[k].up == L")") break;
                ++k;
            }
        } else if (is(k, L"TABLE") && is(k + 1, L"OF")) {
            t.kind = Variable::Kind::Collection;
            k += 2;
            t.element = TypeText(tokens, k, true);
            while (k < tokens.size() && !is(k, L";") && !is(k, L"INDEX")) ++k;
            if (is(k, L"INDEX") && is(k + 1, L"BY")) {
                t.indexBy = true;
                const std::wstring key = k + 2 < tokens.size() ? tokens[k + 2].up : L"";
                t.stringKeys = key != L"PLS_INTEGER" && key != L"BINARY_INTEGER" && key != L"SIMPLE_INTEGER" &&
                               key != L"NATURAL" && key != L"NATURALN" && key != L"POSITIVE" && key != L"POSITIVEN" &&
                               key != L"SIGNTYPE";
            }
        } else if (is(k, L"VARRAY") || (is(k, L"VARYING") && is(k + 1, L"ARRAY"))) {
            t.kind = Variable::Kind::Collection;
            while (k < tokens.size() && !is(k, L"OF") && !is(k, L";")) ++k;
            if (!is(k, L"OF")) continue;
            ++k;
            t.element = TypeText(tokens, k, false);
        } else {
            continue;  // REF CURSOR, a subtype, an object type's header
        }
        out[name] = std::move(t);
    }
    return out;
}

std::string FieldName(const std::string& parent, const std::string& field) { return parent + "." + field; }

std::string ElementName(const std::string& parent, long long index, bool indexBy) {
    return parent + "(" + std::to_string(indexBy ? index : index + 1) + ")";
}

std::vector<std::string> PackageVariables(const std::wstring& source) {
    ScopeScan scan;
    scan.Run(ScanTokens(source), 0, nullptr);
    for (const ScopeScan::Block& b : scan.stack)  // a body cut short: what it had declared
        if (b.package) scan.packageNames.insert(scan.packageNames.end(), b.names.begin(), b.names.end());
    return scan.packageNames;
}

std::string ValuesBlock(const std::vector<std::string>& names, int frame) {
    return "declare\n  v varchar2(32767);\n  r binary_integer;\nbegin\n" + ValueCalls(names, std::to_string(frame)) + "end;";
}

std::string PackageValuesBlock(const std::string& owner, const std::string& package, bool body,
                               const std::vector<std::string>& names) {
    // A package's variables are read through a handle naming the package, not a frame.
    return "declare\n  h dbms_debug.program_info;\n  v varchar2(32767);\n  r binary_integer;\nbegin\n  h.namespace := " +
           std::string(body ? "dbms_debug.namespace_pkg_body" : "dbms_debug.namespace_pkgspec_or_toplevel") +
           ";\n  h.owner := " + Quote(owner) + ";\n  h.name := " + Quote(package) + ";\n" + ValueCalls(names, "h") + "end;";
}

std::vector<Variable> ParseValues(const std::vector<std::string>& names, const std::vector<std::optional<std::string>>& outs) {
    std::vector<Variable> out;
    for (size_t i = 0; i < names.size() && i < outs.size(); ++i) {
        Variable v;
        v.name = names[i];
        const std::string a = outs[i].value_or("");
        const size_t sep = a.find('\x1f');
        v.result = std::atoi(a.substr(0, sep).c_str());
        if (sep != std::string::npos) v.value = a.substr(sep + 1);
        out.push_back(std::move(v));
    }
    return out;
}

std::string SetValueBlock(int frame, const std::string& assignment) {
    return "begin\n  :o1 := dbms_debug.set_value(" + std::to_string(frame) + ", " + Quote(assignment) + ");\nend;";
}

std::string OutputBlock() {
    // The code EXECUTE runs in the target binds its answer to :1, a dbms_debug_vc2coll; frame
    // -1 is the only one EXECUTE supports - the session's global context, which is where
    // DBMS_OUTPUT's buffer is.
    const std::string what =
        "declare l dbms_output.chararr; n integer := " + std::to_string(kOutputLines) +
        "; c sys.dbms_debug_vc2coll := sys.dbms_debug_vc2coll(); begin dbms_output.get_lines(l, n); "
        "for i in 1 .. n loop c.extend; c(c.count) := substr(l(i), 1, 300); end loop; :1 := c; end;";
    return "declare\n  c sys.dbms_debug_vc2coll := sys.dbms_debug_vc2coll();\n  e varchar2(4000);\n  s varchar2(32767);\nbegin\n"
           "  dbms_debug.execute(" + Quote(what) + ", -1, 1, c, e);\n"
           "  for i in 1 .. c.count loop\n    s := s || c(i) || chr(10);\n  end loop;\n"
           "  :o1 := s;\n  :o2 := e;\n  :o3 := c.count;\nend;";
}

std::string FinalOutputBlock() {
    const int n = kOutputLines * kFinalOutputs;
    std::string b = "declare\n  l dbms_output.chararr;\n  n integer := " + std::to_string(n) +
                    ";\n  function part(a integer) return varchar2 is\n    s varchar2(4000);\n  begin\n"
                    "    for i in a .. least(n, a + " + std::to_string(kOutputLines - 1) +
                    ") loop\n      s := s || substr(l(i), 1, 300) || chr(10);\n    end loop;\n    return s;\n  end;\n"
                    "begin\n  dbms_output.get_lines(l, n);\n";
    for (int i = 0; i < kFinalOutputs; ++i)
        b += "  :o" + std::to_string(i + 1) + " := part(" + std::to_string(1 + i * kOutputLines) + ");\n";
    return b + "end;";
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        out.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return out;
}


// --- Conditional breakpoints (issue #77) ---

namespace {

struct NameRun {
    size_t first = 0, last = 0;  // token indexes of a dotted name, inclusive
    std::string name;
};

// The dotted names in a condition, by token: ident(.ident)*, not followed by "(" (a call), not
// after a "." already taken, and not a keyword.
std::vector<NameRun> NameRuns(const std::wstring& text, std::vector<Token>& tokens) {
    tokens.clear();
    for (const Token& t : Lex(text, Dialect::Oracle))
        if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Newline && t.kind != TokenKind::Comment) tokens.push_back(t);
    auto word = [&](size_t i) {
        return tokens[i].kind == TokenKind::Identifier || tokens[i].kind == TokenKind::Quoted;
    };
    auto textOf = [&](size_t i) { return text.substr(tokens[i].begin, tokens[i].end - tokens[i].begin); };
    auto part = [&](size_t i) {
        const std::wstring s = textOf(i);
        return tokens[i].kind == TokenKind::Quoted ? Narrow(s.substr(1, s.size() - 2)) : Narrow(ToUpperAscii(s));
    };
    std::vector<NameRun> runs;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (!word(i) || (i > 0 && textOf(i - 1) == L".")) continue;
        NameRun r{i, i, part(i)};
        while (r.last + 2 < tokens.size() && textOf(r.last + 1) == L"." && word(r.last + 2)) {
            r.last += 2;
            r.name += "." + part(r.last);
        }
        if (r.last + 1 < tokens.size() && textOf(r.last + 1) == L"(") {
            i = r.last;
            continue;  // a function call
        }
        runs.push_back(r);
        i = r.last;
    }
    return runs;
}

bool LooksNumeric(const std::string& v) {
    if (v.empty()) return false;
    size_t i = v[0] == '-' ? 1 : 0;
    bool digits = false, dot = false;
    for (; i < v.size(); ++i) {
        if (v[i] >= '0' && v[i] <= '9') {
            digits = true;
        } else if (v[i] == '.' && !dot) {
            dot = true;
        } else if ((v[i] == 'E' || v[i] == 'e') && digits && i + 1 < v.size()) {
            const size_t e = (v[i + 1] == '+' || v[i + 1] == '-') ? i + 2 : i + 1;
            return e < v.size() && std::all_of(v.begin() + static_cast<std::ptrdiff_t>(e), v.end(), [](char c) { return c >= '0' && c <= '9'; });
        } else {
            return false;
        }
    }
    return digits;
}

}  // namespace

std::vector<std::string> ConditionNames(const std::wstring& condition) {
    std::vector<Token> tokens;
    std::vector<std::string> out;
    for (const NameRun& r : NameRuns(condition, tokens))
        if (std::find(out.begin(), out.end(), r.name) == out.end()) out.push_back(r.name);
    return out;
}

std::wstring SubstituteCondition(const std::wstring& condition, const std::vector<Variable>& values) {
    std::vector<Token> tokens;
    const auto runs = NameRuns(condition, tokens);
    std::wstring out;
    size_t at = 0;
    for (const NameRun& r : runs) {
        const Variable* v = nullptr;
        for (const Variable& x : values)
            if (x.name == r.name && x.Readable()) v = &x;
        if (!v) continue;  // left as written: PL/SQL may know it (SYSDATE, a package constant)
        std::wstring literal;
        if (v->result == 32)
            literal = L"NULL";
        else if (v->value == "TRUE" || v->value == "FALSE" || LooksNumeric(v->value))
            literal = Widen(v->value);
        else
            literal = Widen(Quote(v->value));
        out += condition.substr(at, tokens[r.first].begin - at) + literal;
        at = tokens[r.last].end;
    }
    return out + condition.substr(at);
}

std::string IndexesBlock(const std::string& name, int frame) {
    // GET_INDEXES' handle names the unit for a package's variable; for a frame's, it is unused.
    return "declare\n  h dbms_debug.program_info;\n  e dbms_debug.index_table;\n  r binary_integer;\n"
           "  s varchar2(4000);\n  i binary_integer;\n  n binary_integer := 0;\nbegin\n"
           "  r := dbms_debug.get_indexes(" + Quote(name) + ", " + std::to_string(frame) + ", h, e);\n"
           "  if r = 0 then\n    i := e.first;\n    while i is not null and n < " + std::to_string(kIndexMax) + " loop\n"
           "      s := s || case when n > 0 then ',' end || e(i);\n      n := n + 1;\n      i := e.next(i);\n    end loop;\n"
           "  end if;\n  :o1 := r || chr(31) || s;\n  :o2 := e.count;\nend;";
}

std::vector<long long> ParseIndexes(const std::optional<std::string>& o1, int& result) {
    const std::string a = o1.value_or("");
    const size_t sep = a.find('\x1f');
    result = std::atoi(a.substr(0, sep).c_str());
    std::vector<long long> out;
    if (sep == std::string::npos) return out;
    size_t at = sep + 1;
    while (at < a.size()) {
        size_t comma = a.find(',', at);
        if (comma == std::string::npos) comma = a.size();
        out.push_back(std::atoll(a.substr(at, comma - at).c_str()));
        at = comma + 1;
    }
    return out;
}

std::string ConditionBlock(const std::wstring& expression) {
    const std::string e = Narrow(expression);
    return "begin\n  :o1 := case when (" + e + ") then 'Y' when not (" + e + ") then 'N' else 'U' end;\nend;";
}

}  // namespace sqc::debug
