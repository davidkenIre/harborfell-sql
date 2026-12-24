#include "Code.h"

#include <algorithm>
#include <cwctype>

#include "Text.h"

namespace sqc::code {

namespace {

struct KindInfo {
    const wchar_t* name;
    const wchar_t* folder;
    const wchar_t* key;
    const wchar_t* keyword;  // as ParseHeader reports the kind
};

const KindInfo kKinds[kKindCount] = {
    {L"View", L"view", L"View", L"VIEW"},
    {L"Procedure", L"procedure", L"Procedure", L"PROCEDURE"},
    {L"Function", L"function", L"Function", L"FUNCTION"},
    {L"Trigger", L"trigger", L"Trigger", L"TRIGGER"},
    {L"Package specification", L"package\\spec", L"PackageSpec", L"PACKAGE"},
    {L"Package body", L"package\\body", L"PackageBody", L"PACKAGE BODY"},
    {L"Type specification", L"type\\spec", L"TypeSpec", L"TYPE"},
    {L"Type body", L"type\\body", L"TypeBody", L"TYPE BODY"},
    {L"Event", L"event", L"Event", L"EVENT"},
};

const KindInfo& Info(Kind k) { return kKinds[static_cast<int>(k)]; }

bool IsWord(const Token& t) {
    return t.kind == TokenKind::Keyword || t.kind == TokenKind::Identifier || t.kind == TokenKind::Function;
}
bool IsSpace(const Token& t) {
    return t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline || t.kind == TokenKind::Comment;
}

std::wstring_view TokenText(std::wstring_view text, const Token& t) { return text.substr(t.begin, t.end - t.begin); }

std::wstring Unquote(std::wstring_view s) {
    if (s.size() >= 2 && (s.front() == L'"' || s.front() == L'`')) {
        const wchar_t q = s.front();
        std::wstring out;
        for (size_t i = 1; i + 1 < s.size(); ++i) {
            out += s[i];
            if (s[i] == q && i + 2 < s.size() && s[i + 1] == q) ++i;  // a doubled quote is one
        }
        return out;
    }
    if (s.size() >= 2 && s.front() == L'[' && s.back() == L']') {  // T-SQL [name], "]" doubled (issue #124)
        std::wstring out;
        for (size_t i = 1; i + 1 < s.size(); ++i) {
            out += s[i];
            if (s[i] == L']' && i + 2 < s.size() && s[i + 1] == L']') ++i;
        }
        return out;
    }
    return std::wstring(s);
}

std::vector<std::wstring_view> SplitLines(std::wstring_view s) {
    std::vector<std::wstring_view> lines;
    size_t start = 0;
    for (;;) {
        const size_t nl = s.find(L'\n', start);
        std::wstring_view line = s.substr(start, nl == std::wstring_view::npos ? std::wstring_view::npos : nl - start);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        lines.push_back(line);
        if (nl == std::wstring_view::npos) break;
        start = nl + 1;
    }
    return lines;
}

// Line endings to \n, trailing whitespace off every line, blank lines at either end gone.
std::wstring NormalizeLines(std::wstring_view s) {
    std::vector<std::wstring_view> lines = SplitLines(s);
    for (auto& l : lines)
        while (!l.empty() && (l.back() == L' ' || l.back() == L'\t')) l.remove_suffix(1);
    size_t first = 0, last = lines.size();
    while (first < last && lines[first].empty()) ++first;
    while (last > first && lines[last - 1].empty()) --last;
    std::wstring out;
    for (size_t i = first; i < last; ++i) {
        if (i > first) out += L'\n';
        out += lines[i];
    }
    return out;
}

bool ValidExtensionChar(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'-'; }

int HexValue(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

bool ReservedDeviceName(std::wstring_view stem) {
    const std::wstring up = ToUpperAscii(stem);
    if (up == L"CON" || up == L"PRN" || up == L"AUX" || up == L"NUL") return true;
    return up.size() == 4 && (up.starts_with(L"COM") || up.starts_with(L"LPT")) && up[3] >= L'1' && up[3] <= L'9';
}

void AppendEscape(std::wstring& out, wchar_t c) {
    static const wchar_t hex[] = L"0123456789ABCDEF";
    if (c < 0x100) {
        out += L'%';
        out += hex[(c >> 4) & 15];
        out += hex[c & 15];
    } else {
        out += L"%u";
        for (int shift = 12; shift >= 0; shift -= 4) out += hex[(c >> shift) & 15];
    }
}

}  // namespace

const wchar_t* KindName(Kind kind) { return Info(kind).name; }
const wchar_t* KindFolder(Kind kind) { return Info(kind).folder; }
const wchar_t* KindKey(Kind kind) { return Info(kind).key; }

bool EngineHas(EngineKind engine, Kind kind) {
    switch (engine) {
        case EngineKind::Oracle: return kind != Kind::Event;
        case EngineKind::MySql:
            return kind == Kind::View || kind == Kind::Procedure || kind == Kind::Function || kind == Kind::Trigger ||
                   kind == Kind::Event;
        case EngineKind::Sqlite: return kind == Kind::View || kind == Kind::Trigger;
        case EngineKind::SqlServer:  // issue #115
            return kind == Kind::View || kind == Kind::Procedure || kind == Kind::Function || kind == Kind::Trigger;
    }
    return false;
}

std::optional<Kind> KindOf(ObjectType type, bool body) {
    switch (type) {
        case ObjectType::View: return Kind::View;
        case ObjectType::Procedure: return Kind::Procedure;
        case ObjectType::Function: return Kind::Function;
        case ObjectType::Trigger: return Kind::Trigger;
        case ObjectType::Package: return body ? Kind::PackageBody : Kind::PackageSpec;
        case ObjectType::Type: return body ? Kind::TypeBody : Kind::TypeSpec;
        case ObjectType::Event: return Kind::Event;
        default: return std::nullopt;
    }
}

ObjectType ObjectTypeOf(Kind kind) {
    switch (kind) {
        case Kind::View: return ObjectType::View;
        case Kind::Procedure: return ObjectType::Procedure;
        case Kind::Function: return ObjectType::Function;
        case Kind::Trigger: return ObjectType::Trigger;
        case Kind::PackageSpec:
        case Kind::PackageBody: return ObjectType::Package;
        case Kind::TypeSpec:
        case Kind::TypeBody: return ObjectType::Type;
        case Kind::Event: return ObjectType::Event;
    }
    return ObjectType::View;
}

bool IsBody(Kind kind) { return kind == Kind::PackageBody || kind == Kind::TypeBody; }
bool HasBody(ObjectType type) { return type == ObjectType::Package || type == ObjectType::Type; }
bool IsCode(ObjectType type) { return KindOf(type, false).has_value(); }

Extensions DefaultExtensions(EngineKind engine) {
    Extensions e;
    if (engine == EngineKind::Oracle) {
        // The common Oracle conventions (Toad's and SQL Developer's defaults among them);
        // "sql" last everywhere, so a repo that just uses .sql is read too.
        e[Kind::View] = {L"vw", L"sql"};
        e[Kind::Procedure] = {L"prc", L"sql"};
        e[Kind::Function] = {L"fnc", L"sql"};
        e[Kind::Trigger] = {L"trg", L"sql"};
        e[Kind::PackageSpec] = {L"pls", L"pks", L"sql"};
        e[Kind::PackageBody] = {L"pkb", L"plb", L"sql"};
        e[Kind::TypeSpec] = {L"tps", L"sql"};
        e[Kind::TypeBody] = {L"tpb", L"sql"};
    } else {
        for (int k = 0; k < kKindCount; ++k)
            if (EngineHas(engine, static_cast<Kind>(k))) e.lists[k] = {L"sql"};
    }
    return e;
}

ExtensionList ParseExtensions(std::wstring_view text) {
    ExtensionList out;
    std::wstring cur;
    auto flush = [&] {
        if (!cur.empty() && std::find(out.begin(), out.end(), cur) == out.end()) out.push_back(cur);
        cur.clear();
    };
    for (wchar_t c : text) {
        const wchar_t lower = static_cast<wchar_t>(std::towlower(c));
        if (ValidExtensionChar(lower))
            cur += lower;
        else if (c == L'.' && cur.empty())
            continue;  // ".trg": the dot is not part of it
        else
            flush();
    }
    flush();
    return out;
}

std::wstring FormatExtensions(const ExtensionList& list) {
    std::wstring out;
    for (const auto& e : list) out += (out.empty() ? L"" : L", ") + e;
    return out;
}

std::wstring EncodeFileName(std::wstring_view name) {
    std::wstring out;
    for (size_t i = 0; i < name.size(); ++i) {
        const wchar_t c = name[i];
        const bool bad = c < 0x20 || std::wstring_view(L"<>:\"/\\|?*%").find(c) != std::wstring_view::npos ||
                         // Windows drops a trailing dot or space from a file name.
                         (i + 1 == name.size() && (c == L'.' || c == L' ')) ||
                         (i == 0 && ReservedDeviceName(name));
        if (bad)
            AppendEscape(out, c);
        else
            out += c;
    }
    return out;
}

std::wstring DecodeFileName(std::wstring_view file) {
    std::wstring out;
    for (size_t i = 0; i < file.size(); ++i) {
        if (file[i] == L'%' && i + 5 < file.size() && file[i + 1] == L'u') {
            int v = 0;
            bool ok = true;
            for (size_t k = 2; k < 6 && ok; ++k) {
                const int h = HexValue(file[i + k]);
                ok = h >= 0;
                v = v * 16 + h;
            }
            if (ok) {
                out += static_cast<wchar_t>(v);
                i += 5;
                continue;
            }
        }
        if (file[i] == L'%' && i + 2 < file.size() && HexValue(file[i + 1]) >= 0 && HexValue(file[i + 2]) >= 0) {
            out += static_cast<wchar_t>(HexValue(file[i + 1]) * 16 + HexValue(file[i + 2]));
            i += 2;
            continue;
        }
        out += file[i];
    }
    return out;
}

std::wstring RelativePath(std::wstring_view schema, Kind kind, std::wstring_view name, std::wstring_view extension) {
    return EncodeFileName(schema) + L"\\" + KindFolder(kind) + L"\\" + EncodeFileName(name) + L"." + std::wstring(extension);
}

std::vector<std::wstring> CandidatePaths(std::wstring_view schema, Kind kind, std::wstring_view name, const ExtensionList& list) {
    std::vector<std::wstring> out;
    for (const auto& ext : list) out.push_back(RelativePath(schema, kind, name, ext));
    return out;
}

std::optional<PathInfo> ParsePath(std::wstring_view relative, EngineKind engine, const Extensions& extensions) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t c : relative) {
        if (c == L'\\' || c == L'/') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    if (parts.size() < 3 || parts.size() > 4) return std::nullopt;
    // The change-request scripts' folder (issue #71) sits beside the schema folders but is no
    // schema: "_Scripts\2026\1234\x.sql" only misses the layout because 2026\1234 isn't a kind
    // folder, and a 3-part "_Scripts\view\x.vw" would not. Said outright, so the Database
    // export page, git_compare_database and the code-tab lookups never take it for one (issue #72).
    if (EqualsNoCase(parts[0], kScriptsFolder)) return std::nullopt;
    std::wstring folder;
    for (size_t i = 1; i + 1 < parts.size(); ++i) folder += (folder.empty() ? L"" : L"\\") + parts[i];
    const std::wstring& file = parts.back();
    const size_t dot = file.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return std::nullopt;
    std::wstring ext = file.substr(dot + 1);
    for (auto& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    for (int k = 0; k < kKindCount; ++k) {
        const Kind kind = static_cast<Kind>(k);
        if (!EngineHas(engine, kind) || !EqualsNoCase(folder, KindFolder(kind))) continue;
        const ExtensionList& list = extensions[kind];
        if (std::find(list.begin(), list.end(), ext) == list.end()) return std::nullopt;
        return PathInfo{DecodeFileName(parts[0]), DecodeFileName(std::wstring_view(file).substr(0, dot)), kind};
    }
    return std::nullopt;
}

std::wstring TablePath(std::wstring_view schema, std::wstring_view name) {
    return EncodeFileName(schema) + L"\\" + kTableFolder + L"\\" + EncodeFileName(name) + L".sql";
}

std::optional<TablePathInfo> ParseTablePath(std::wstring_view relative) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t c : relative) {
        if (c == L'\\' || c == L'/') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    if (parts.size() != 3 || EqualsNoCase(parts[0], kScriptsFolder) || !EqualsNoCase(parts[1], kTableFolder)) return std::nullopt;
    const std::wstring& file = parts[2];
    if (file.size() <= 4 || !EqualsNoCase(std::wstring_view(file).substr(file.size() - 4), L".sql")) return std::nullopt;
    return TablePathInfo{DecodeFileName(parts[0]), DecodeFileName(std::wstring_view(file).substr(0, file.size() - 4))};
}

Header ParseHeader(std::wstring_view s, Dialect dialect) {
    Header h;
    const std::vector<Token> tokens = Lex(s, dialect);
    size_t i = 0;
    auto skipSpace = [&] {
        while (i < tokens.size() && IsSpace(tokens[i])) ++i;
    };
    auto wordIs = [&](size_t at, std::wstring_view w) {
        return at < tokens.size() && IsWord(tokens[at]) && EqualsNoCase(TokenText(s, tokens[at]), w);
    };
    skipSpace();
    if (!wordIs(i, L"CREATE")) return h;
    h.createEnd = tokens[i].end;
    ++i;
    // Everything up to the kind keyword is the part every engine rewrites: OR REPLACE,
    // EDITIONABLE, FORCE, ALGORITHM=, SQL SECURITY, TEMP, DEFINER=... Bounded, so a CREATE
    // TABLE never wanders through a whole column list looking for a VIEW.
    for (int guard = 0; i < tokens.size() && guard < 40; ++guard) {
        skipSpace();
        if (i >= tokens.size()) return h;
        const std::wstring_view w = TokenText(s, tokens[i]);
        if (IsWord(tokens[i])) {
            for (std::wstring_view k : {L"PROCEDURE", L"FUNCTION", L"TRIGGER", L"VIEW", L"EVENT", L"PACKAGE", L"TYPE"}) {
                if (!EqualsNoCase(w, k)) continue;
                h.kind = std::wstring(k);
                ++i;
                if (k == L"PACKAGE" || k == L"TYPE") {
                    const size_t save = i;
                    skipSpace();
                    if (wordIs(i, L"BODY")) {
                        h.kind += L" BODY";
                        ++i;
                    } else {
                        i = save;
                    }
                }
                break;
            }
            if (!h.kind.empty()) break;
            if (dialect == Dialect::SqlServer && EqualsNoCase(w, L"PROC")) {  // T-SQL's short form (issue #124)
                h.kind = L"PROCEDURE";
                ++i;
                break;
            }
            if (EqualsNoCase(w, L"TABLE") || EqualsNoCase(w, L"INDEX") || EqualsNoCase(w, L"SEQUENCE")) return h;
            if (EqualsNoCase(w, L"OR")) {
                const size_t save = ++i;
                skipSpace();
                if (wordIs(i, L"REPLACE") || wordIs(i, L"ALTER")) {
                    h.orReplace = true;
                    ++i;
                } else {
                    i = save;
                }
                continue;
            }
            if (EqualsNoCase(w, L"DEFINER")) {
                // DEFINER = `user`@`host` (or CURRENT_USER): up to the next blank. Only with
                // the "=": a view's "SQL SECURITY DEFINER" is the same word and no clause.
                size_t j = i + 1;
                while (j < tokens.size() && IsSpace(tokens[j])) ++j;
                if (j < tokens.size() && TokenText(s, tokens[j]) == L"=") {
                    h.definerBegin = tokens[i].begin;
                    i = j + 1;
                    skipSpace();
                    while (i < tokens.size() && !IsSpace(tokens[i])) ++i;
                    h.definerEnd = i < tokens.size() ? tokens[i].begin : static_cast<uint32_t>(s.size());
                    continue;
                }
            }
        }
        ++i;
    }
    if (h.kind.empty()) return h;
    skipSpace();
    // SQLite and MySQL 8: CREATE VIEW IF NOT EXISTS name.
    if (wordIs(i, L"IF")) {
        size_t j = i + 1;
        while (j < tokens.size() && IsSpace(tokens[j])) ++j;
        if (wordIs(j, L"NOT")) {
            ++j;
            while (j < tokens.size() && IsSpace(tokens[j])) ++j;
            if (wordIs(j, L"EXISTS")) {
                i = j + 1;
                skipSpace();
            }
        }
    }
    bool first = true;
    while (i < tokens.size() && (IsWord(tokens[i]) || tokens[i].kind == TokenKind::Quoted)) {
        if (first) h.nameBegin = tokens[i].begin;
        first = false;
        if (h.qualified) h.schema = h.name;  // the part before this one
        h.name = Unquote(TokenText(s, tokens[i]));
        h.nameEnd = tokens[i].end;
        ++i;
        if (i < tokens.size() && TokenText(s, tokens[i]) == L".") {
            h.qualified = true;
            ++i;
            continue;
        }
        break;
    }
    h.found = !first;
    return h;
}

std::wstring Normalize(std::wstring_view script, Dialect dialect) {
    for (const Statement& st : SplitStatements(script, dialect)) {
        const std::wstring_view text = script.substr(st.begin, st.end - st.begin);
        const Header h = ParseHeader(text, dialect);
        if (!h.found) continue;
        std::wstring head = h.kind + L" " + ToUpperAscii(h.name);
        std::wstring_view rest = text.substr(h.nameEnd);
        const bool view = h.kind == L"VIEW";
        if (view) {
            // Skip the column list Oracle and MySQL rewrite: from the first AS outside
            // brackets, the query is the stored text.
            const std::vector<Token> tokens = Lex(rest, dialect);
            int depth = 0;
            for (const Token& t : tokens) {
                const std::wstring_view w = TokenText(rest, t);
                if (w == L"(") ++depth;
                if (w == L")") --depth;
                if (depth == 0 && IsWord(t) && EqualsNoCase(w, L"AS")) {
                    rest = rest.substr(t.end);
                    break;
                }
            }
            head += L" AS";
        }
        // The terminator is not code: Oracle's PL/SQL keeps "END;" in the statement and the
        // database's own copy may or may not have it.
        while (!rest.empty() && std::iswspace(rest.back())) rest.remove_suffix(1);
        if (!rest.empty() && rest.back() == L';') rest.remove_suffix(1);
        while (!rest.empty() && (rest.front() == L' ' || rest.front() == L'\t')) rest.remove_prefix(1);
        if (view) {
            while (!rest.empty() && std::iswspace(rest.front())) rest.remove_prefix(1);
            return NormalizeLines(head + L"\n" + std::wstring(rest));
        }
        if (!rest.empty() && rest.front() != L'\n' && rest.front() != L'\r') head += L" ";
        return NormalizeLines(head + std::wstring(rest));
    }
    return NormalizeLines(script);
}

bool SameCode(std::wstring_view a, std::wstring_view b, Dialect dialect) { return Normalize(a, dialect) == Normalize(b, dialect); }

std::wstring LineDiff(std::wstring_view before, std::wstring_view after, std::wstring_view beforeLabel,
                      std::wstring_view afterLabel) {
    const auto a = SplitLines(before), b = SplitLines(after);
    // Common head and tail first: most changes are small, and this keeps the table small.
    size_t pre = 0;
    while (pre < a.size() && pre < b.size() && a[pre] == b[pre]) ++pre;
    size_t suf = 0;
    while (suf < a.size() - pre && suf < b.size() - pre && a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) ++suf;
    if (pre == a.size() && pre == b.size()) return {};
    const size_t n = a.size() - pre - suf, m = b.size() - pre - suf;

    std::vector<wchar_t> ops(pre, L' ');
    if (n * m <= 4'000'000) {
        // Longest common subsequence: min(n, m) <= 2000 here, so 16 bits hold every length.
        std::vector<uint16_t> dp((n + 1) * (m + 1), 0);
        auto at = [&](size_t i, size_t j) -> uint16_t& { return dp[i * (m + 1) + j]; };
        for (size_t i = n; i-- > 0;)
            for (size_t j = m; j-- > 0;)
                at(i, j) = a[pre + i] == b[pre + j] ? static_cast<uint16_t>(at(i + 1, j + 1) + 1)
                                                    : std::max(at(i + 1, j), at(i, j + 1));
        size_t i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a[pre + i] == b[pre + j]) {
                ops.push_back(L' ');
                ++i, ++j;
            } else if (j == m || (i < n && at(i + 1, j) >= at(i, j + 1))) {
                ops.push_back(L'-');
                ++i;
            } else {
                ops.push_back(L'+');
                ++j;
            }
        }
    } else {
        ops.insert(ops.end(), n, L'-');
        ops.insert(ops.end(), m, L'+');
    }
    ops.insert(ops.end(), suf, L' ');

    std::wstring out = L"--- " + std::wstring(beforeLabel) + L"\n+++ " + std::wstring(afterLabel) + L"\n";
    constexpr size_t kContext = 3;
    // Walk the ops with a line number on each side; print each change with its context.
    std::vector<size_t> ai(ops.size()), bi(ops.size());
    for (size_t k = 0, x = 0, y = 0; k < ops.size(); ++k) {
        ai[k] = x;
        bi[k] = y;
        if (ops[k] != L'+') ++x;
        if (ops[k] != L'-') ++y;
    }
    size_t k = 0;
    while (k < ops.size()) {
        if (ops[k] == L' ') {
            ++k;
            continue;
        }
        size_t start = k >= kContext ? k - kContext : 0;
        size_t end = k;
        // Extend the hunk while the next change is within two contexts.
        for (;;) {
            while (end < ops.size() && ops[end] != L' ') ++end;
            size_t next = end;
            while (next < ops.size() && ops[next] == L' ') ++next;
            if (next < ops.size() && next - end <= 2 * kContext) {
                end = next;
                continue;
            }
            break;
        }
        const size_t stop = std::min(ops.size(), end + kContext);
        out += L"@@ line " + std::to_wstring(ai[start] + 1) + L" / " + std::to_wstring(bi[start] + 1) + L" @@\n";
        for (size_t q = start; q < stop; ++q) {
            const std::wstring_view line = ops[q] == L'+' ? b[bi[q]] : a[ai[q]];
            out += ops[q] == L' ' ? L"  " : ops[q] == L'-' ? L"- " : L"+ ";
            out += line;
            out += L'\n';
        }
        k = stop;
    }
    return out;
}

std::vector<std::wstring> DeployStatements(std::wstring_view script, Dialect dialect, std::wstring_view schema, Kind kind) {
    std::vector<std::wstring> out;
    bool done = false;
    for (const Statement& st : SplitStatements(script, dialect)) {
        std::wstring text(script.substr(st.begin, st.end - st.begin));
        const Header h = done ? Header{} : ParseHeader(text, dialect);
        if (h.found && h.kind == Info(kind).keyword) {
            done = true;
            // Qualify the name with its schema folder, so the object lands where the file
            // says whatever the session's default schema is. SQLite's "main" is implied.
            const bool qualify = !h.qualified && !schema.empty() && !(dialect == Dialect::Sqlite && EqualsNoCase(schema, L"main"));
            std::wstring name = text.substr(h.nameBegin, h.nameEnd - h.nameBegin);
            if (qualify) {
                name = Identifier(schema, dialect) + L"." + name;
                text.replace(h.nameBegin, h.nameEnd - h.nameBegin, name);
            }
            if (dialect == Dialect::SqlServer) {
                // CREATE OR ALTER (2016 SP1 on) keeps the object's permissions, as OR REPLACE does.
                if (!h.orReplace) text.insert(h.createEnd, L" OR ALTER");
            } else if (dialect == Dialect::Oracle || (dialect == Dialect::MySql && kind == Kind::View)) {
                if (!h.orReplace) text.insert(h.createEnd, L" OR REPLACE");
            } else {
                const bool dropped = !out.empty() && EqualsNoCase(FirstKeyword(out.back()), L"DROP");
                if (!dropped) out.push_back(L"DROP " + h.kind + L" IF EXISTS " + name);
            }
        }
        out.push_back(std::move(text));
    }
    return out;
}

std::wstring StripDefiner(std::wstring_view statement) {
    const Header h = ParseHeader(statement, Dialect::MySql);
    if (h.definerEnd <= h.definerBegin) return std::wstring(statement);
    size_t end = h.definerEnd;
    while (end < statement.size() && (statement[end] == L' ' || statement[end] == L'\t')) ++end;
    return std::wstring(statement.substr(0, h.definerBegin)) + std::wstring(statement.substr(end));
}

std::wstring Identifier(std::wstring_view name, Dialect dialect) {
    bool bare = !name.empty() && !IsKeyword(name);
    for (size_t i = 0; i < name.size() && bare; ++i) {
        const wchar_t c = name[i];
        const bool letter = dialect == Dialect::Oracle ? (c >= L'A' && c <= L'Z') : std::iswalpha(c) && c < 0x80;
        const bool digit = c >= L'0' && c <= L'9';
        const bool extra = c == L'_' || c == L'$' || (dialect == Dialect::Oracle && c == L'#');
        bare = letter || (i > 0 && (digit || extra)) || (i == 0 && c == L'_' && dialect != Dialect::Oracle);
    }
    return bare ? std::wstring(name) : QuoteIdentifier(name, dialect);
}

// --- Comparing an export with the branch (issue #28) ---------------------------------------

namespace {

// Line endings, a BOM, trailing blanks and trailing blank lines gone (see Code.h).
std::string PlainText(std::string_view s) {
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF && static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF)
        s.remove_prefix(3);
    std::string out, line;
    out.reserve(s.size());
    auto flush = [&] {
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        out += line;
        out += '\n';
        line.clear();
    };
    for (char c : s) {
        if (c == '\r') continue;
        if (c == '\n')
            flush();
        else
            line += c;
    }
    if (!line.empty()) flush();
    while (out.size() >= 2 && out[out.size() - 1] == '\n' && out[out.size() - 2] == '\n') out.pop_back();
    if (out == "\n") out.clear();
    return out;
}

std::wstring PathKey(const std::wstring& path) {
    std::wstring k = ToUpperAscii(path);
    for (auto& c : k)
        if (c == L'/') c = L'\\';
    return k;
}

}  // namespace

bool SameFileText(std::string_view a, std::string_view b) { return PlainText(a) == PlainText(b); }

std::vector<ExportDifference> CompareExport(const FileTexts& exported, const FileTexts& committed, Dialect dialect, size_t* same) {
    std::map<std::wstring, const FileTexts::value_type*> branch;
    for (const auto& f : committed) branch[PathKey(f.first)] = &f;
    std::vector<ExportDifference> out;
    size_t matched = 0;
    for (const auto& [path, text] : exported) {
        const auto it = branch.find(PathKey(path));
        if (it == branch.end()) {
            out.push_back({ExportDifference::State::New, path, text, {}});
            continue;
        }
        const auto& [committedPath, committedText] = *it->second;
        branch.erase(it);
        if (SameFileText(text, committedText) || SameCode(Widen(text), Widen(committedText), dialect)) {
            ++matched;
            continue;
        }
        out.push_back({ExportDifference::State::Changed, committedPath, text, committedText});
    }
    for (const auto& [key, f] : branch) out.push_back({ExportDifference::State::NotInDatabase, f->first, {}, f->second});
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return PathKey(a.path) < PathKey(b.path); });
    if (same) *same = matched;
    return out;
}

}  // namespace sqc::code