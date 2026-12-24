#include "Completion.h"

#include <algorithm>
#include <cwctype>

namespace sqc::complete {

namespace {

bool WordChar(wchar_t c) { return std::iswalnum(c) || c == L'_' || c == L'$' || c == L'#'; }

std::wstring Upper(std::wstring_view s) {
    std::wstring u(s);
    for (auto& c : u) c = static_cast<wchar_t>(std::towupper(c));
    return u;
}

bool Significant(TokenKind k) { return k != TokenKind::Whitespace && k != TokenKind::Newline && k != TokenKind::Comment; }

// A quoted identifier without its quotes ("a""b" -> a"b, `x` -> x, [x] -> x).
std::wstring Unquote(std::wstring_view s) {
    if (s.size() >= 2) {
        const wchar_t open = s.front();
        const wchar_t close = open == L'[' ? L']' : open;
        if ((open == L'"' || open == L'`' || open == L'[') && s.back() == close) {
            std::wstring out;
            for (size_t i = 1; i + 1 < s.size(); ++i) {
                out += s[i];
                if (s[i] == close && i + 2 < s.size() && s[i + 1] == close) ++i;
            }
            return out;
        }
    }
    return std::wstring(s);
}

// The words after which a name is a table's, and those that end a FROM list's table names.
bool ObjectKeyword(const std::wstring& k) {
    return k == L"FROM" || k == L"JOIN" || k == L"UPDATE" || k == L"INTO" || k == L"TABLE" || k == L"DESCRIBE" || k == L"CALL" ||
           k == L"EXEC" || k == L"EXECUTE";
}
bool ColumnKeyword(const std::wstring& k) {
    static const wchar_t* words[] = {L"SELECT", L"WHERE", L"ON", L"BY", L"SET", L"HAVING", L"AND", L"OR", L"NOT", L"WHEN",
                                     L"THEN", L"ELSE", L"CASE", L"IN", L"VALUES", L"RETURNING", L"DISTINCT", L"USING",
                                     L"BETWEEN", L"LIKE", L"IS", L"ALL", L"ANY", L"EXISTS"};
    return std::any_of(std::begin(words), std::end(words), [&](const wchar_t* w) { return k == w; });
}
bool StopKeyword(const std::wstring& k) {
    static const wchar_t* words[] = {L"WHERE", L"ON", L"JOIN", L"INNER", L"LEFT", L"RIGHT", L"FULL", L"CROSS", L"OUTER",
                                     L"NATURAL", L"SELECT", L"SET", L"VALUES", L"GROUP", L"ORDER", L"HAVING", L"LIMIT",
                                     L"UNION", L"AS", L"USING", L"WITH", L"LATERAL", L"STRAIGHT_JOIN", L"MINUS", L"EXCEPT",
                                     L"INTERSECT", L"CONNECT", L"START", L"FETCH", L"OFFSET", L"FOR", L"WINDOW", L"PARTITION",
                                     L"RETURNING", L"DEFAULT", L"SELECT", L"FROM"};
    return std::any_of(std::begin(words), std::end(words), [&](const wchar_t* w) { return k == w; });
}

struct Lexed {
    std::wstring_view text;
    std::vector<Token> all;
    std::vector<size_t> sig;  // indices of the significant tokens, in order

    std::wstring_view Text(size_t s) const {
        const Token& t = all[sig[s]];
        return text.substr(t.begin, t.end - t.begin);
    }
    TokenKind KindOf(size_t s) const { return all[sig[s]].kind; }
    bool Is(size_t s, wchar_t c) const { return s < sig.size() && KindOf(s) != TokenKind::String && Text(s).size() == 1 && Text(s)[0] == c; }
    // Past the last token is "nothing there", not an error: the parsers look one ahead freely.
    std::wstring Key(size_t s) const {
        if (s >= sig.size()) return L"";
        return KindOf(s) == TokenKind::Keyword || KindOf(s) == TokenKind::Function ? Upper(Text(s)) : L"";
    }
    bool Name(size_t s) const {
        if (s >= sig.size()) return false;
        const TokenKind k = KindOf(s);
        if (k == TokenKind::Identifier || k == TokenKind::Quoted || k == TokenKind::Function) return true;
        return k == TokenKind::Keyword && !StopKeyword(Upper(Text(s)));
    }
    bool AliasName(size_t s) const {
        return s < sig.size() && (KindOf(s) == TokenKind::Identifier || KindOf(s) == TokenKind::Quoted);
    }
};

Lexed LexText(std::wstring_view text, Dialect dialect) {
    Lexed l{text, Lex(text, dialect), {}};
    for (size_t i = 0; i < l.all.size(); ++i)
        if (Significant(l.all[i].kind)) l.sig.push_back(i);
    return l;
}

}  // namespace

std::vector<TableRef> StatementTables(std::wstring_view text, Dialect dialect) {
    const Lexed l = LexText(text, dialect);
    std::vector<TableRef> out;
    const size_t n = l.sig.size();
    for (size_t i = 0; i < n; ++i) {
        const std::wstring k = l.Key(i);
        if (k != L"FROM" && k != L"JOIN" && k != L"UPDATE" && k != L"INTO") continue;
        size_t j = i + 1;
        for (;;) {
            if (l.Is(j, L'(')) {
                // A subquery or a derived table: no name of its own; skip it and its alias.
                int depth = 0;
                for (; j < n; ++j) {
                    if (l.Is(j, L'(')) ++depth;
                    if (l.Is(j, L')') && --depth == 0) break;
                }
                ++j;
                if (l.Key(j) == L"AS") ++j;
                if (l.AliasName(j)) ++j;
            } else if (l.Name(j)) {
                std::vector<std::wstring> parts{Unquote(l.Text(j))};
                ++j;
                while (l.Is(j, L'.') && l.Name(j + 1)) {
                    parts.push_back(Unquote(l.Text(j + 1)));
                    j += 2;
                }
                // FROM f(x) is a table function, not a table; INSERT INTO t (a, b) is a table.
                if (k != L"INTO" && l.Is(j, L'(')) break;
                TableRef t;
                t.name = parts.back();
                if (parts.size() > 1) t.schema = parts[parts.size() - 2];
                if (l.Key(j) == L"AS") ++j;
                if (k != L"INTO" && l.AliasName(j)) t.alias = Unquote(l.Text(j++));
                out.push_back(std::move(t));
            } else {
                break;
            }
            // FROM a, b, c
            if (k == L"FROM" && l.Is(j, L',')) {
                ++j;
                continue;
            }
            break;
        }
    }
    return out;
}

const TableRef* Resolve(const std::vector<TableRef>& tables, std::wstring_view name) {
    const std::wstring u = Upper(name);
    for (const auto& t : tables)
        if (!t.alias.empty() && Upper(t.alias) == u) return &t;
    for (const auto& t : tables)
        if (Upper(t.name) == u) return &t;
    return nullptr;
}

Context Analyze(std::wstring_view text, size_t caret, Dialect dialect) {
    Context c;
    caret = std::min(caret, text.size());
    const Lexed l = LexText(text, dialect);
    // Nothing to offer inside a string or a comment.
    for (const Token& t : l.all) {
        if (t.begin >= caret) break;
        if (t.kind == TokenKind::String || t.kind == TokenKind::Quoted) {
            const bool closed = t.end - t.begin >= 2 && text[t.end - 1] == (text[t.begin] == L'[' ? L']' : text[t.begin]);
            if (caret < t.end || (caret == t.end && !closed)) return c;
        }
        if (t.kind == TokenKind::Comment) {
            const bool line = text[t.begin] == L'-' || text[t.begin] == L'#';
            if (caret < t.end || (caret == t.end && line)) return c;
        }
    }
    size_t begin = caret;
    while (begin > 0 && WordChar(text[begin - 1])) --begin;
    if (begin < caret && std::iswdigit(text[begin])) return c;  // a number
    c.wordBegin = begin;
    c.prefix = std::wstring(text.substr(begin, caret - begin));
    c.tables = StatementTables(text, dialect);

    // The significant tokens before the word.
    size_t before = 0;
    while (before < l.sig.size() && l.all[l.sig[before]].end <= begin) ++before;
    // ("before" is now the count of tokens ending at or before the word.)
    if (before > 0 && l.Is(before - 1, L'.') && l.all[l.sig[before - 1]].end == begin) {
        if (before >= 2 && l.Name(before - 2)) {
            c.kind = Kind::Member;
            c.qualifier = Unquote(l.Text(before - 2));
            if (before >= 4 && l.Is(before - 3, L'.') && l.Name(before - 4)) c.outer = Unquote(l.Text(before - 4));
        }
        return c;
    }
    if (before == 0) {
        c.kind = Kind::Keyword;
        return c;
    }
    const size_t prev = before - 1;
    const std::wstring pk = l.Key(prev);
    // DESC after ORDER BY x is the sort order, not DESCRIBE: only at the start of a statement.
    if (ObjectKeyword(pk) || (pk == L"DESC" && prev == 0)) {
        c.kind = Kind::Object;
        return c;
    }
    // The clause the word is in: the nearest clause keyword back, skipping (...) groups.
    std::wstring clause;
    int depth = 0;
    for (size_t s = before; s-- > 0;) {
        if (l.Is(s, L')')) {
            ++depth;
            continue;
        }
        if (l.Is(s, L'(')) {
            if (depth > 0) --depth;
            continue;
        }
        if (depth > 0) continue;
        const std::wstring k = l.Key(s);
        if (ObjectKeyword(k) || ColumnKeyword(k) || k == L"WITH") {
            clause = k;
            break;
        }
    }
    if (l.Is(prev, L',')) {
        c.kind = clause == L"FROM" ? Kind::Object : Kind::Column;
        return c;
    }
    const TokenKind prevKind = l.KindOf(prev);
    const bool afterOperand = prevKind == TokenKind::Identifier || prevKind == TokenKind::Quoted || prevKind == TokenKind::Number ||
                              prevKind == TokenKind::String || l.Is(prev, L')');
    if (!afterOperand && (ColumnKeyword(clause) || prevKind == TokenKind::Operator || l.Is(prev, L'('))) {
        c.kind = Kind::Column;
        return c;
    }
    c.kind = Kind::Keyword;
    return c;
}

std::vector<size_t> Match(const std::vector<std::wstring>& names, std::wstring_view prefix, size_t max) {
    const std::wstring p = Upper(prefix);
    std::vector<std::pair<int, size_t>> hits;  // (rank, index): 0 starts with it, 1 contains it
    std::vector<std::wstring> upper(names.size());
    for (size_t i = 0; i < names.size(); ++i) {
        upper[i] = Upper(names[i]);
        if (p.empty() || upper[i].rfind(p, 0) == 0)
            hits.push_back({0, i});
        else if (p.size() >= 2 && upper[i].find(p) != std::wstring::npos)
            hits.push_back({1, i});
    }
    std::stable_sort(hits.begin(), hits.end(), [&](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return upper[a.second] < upper[b.second];
    });
    std::vector<size_t> out;
    for (const auto& h : hits) {
        // The same name twice (a table and its synonym) is one entry.
        if (!out.empty() && upper[out.back()] == upper[h.second] && names[out.back()] == names[h.second]) continue;
        out.push_back(h.second);
        if (out.size() >= max) break;
    }
    return out;
}

std::wstring InsertText(std::wstring_view name, std::wstring_view typed, Dialect dialect, bool keyword) {
    bool lower = false, upper = false;
    for (wchar_t ch : typed) {
        lower = lower || std::iswlower(ch);
        upper = upper || std::iswupper(ch);
    }
    auto lowered = [](std::wstring_view s) {
        std::wstring out(s);
        for (auto& ch : out) ch = static_cast<wchar_t>(std::towlower(ch));
        return out;
    };
    if (keyword) return lower && !upper ? lowered(name) : std::wstring(name);
    bool plain = !name.empty() && (std::iswalpha(name[0]) || name[0] == L'_');
    for (wchar_t ch : name)
        plain = plain && (std::iswalnum(ch) || ch == L'_' || ((ch == L'$' || ch == L'#') && dialect == Dialect::Oracle) ||
                          (ch == L'$' && dialect == Dialect::MySql));
    if (!plain) return QuoteIdentifier(name, dialect);
    if (dialect == Dialect::Oracle) {
        // Unquoted Oracle names are upper case: a stored "Mixed" needs its quotes.
        bool allUpper = true;
        for (wchar_t ch : name) allUpper = allUpper && !std::iswlower(ch);
        if (!allUpper) return QuoteIdentifier(name, dialect);
        return lower && !upper ? lowered(name) : std::wstring(name);
    }
    return std::wstring(name);
}

}  // namespace sqc::complete
