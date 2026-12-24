#include "Variables.h"

#include <algorithm>
#include <cwctype>

#include "Text.h"

namespace sqc::vars {

namespace {

bool NameChar(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'$' ||
           c == L'#';
}

// "SET DEFINE OFF", "set def on;" - the SQL*Plus line, alone. Anything else SET DEFINE takes
// (a different prefix character, "SET DEFINE '^'") is not understood here, so it is left for
// the server to refuse rather than quietly treated as ON or OFF.
bool DefineLine(std::wstring_view line, bool& on) {
    std::wstring s = ToUpperAscii(TrimView(line));
    while (!s.empty() && (s.back() == L';' || s.back() == L' ' || s.back() == L'\t')) s.pop_back();
    std::vector<std::wstring> words;
    for (size_t i = 0; i < s.size();) {
        while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
        const size_t b = i;
        while (i < s.size() && s[i] != L' ' && s[i] != L'\t') ++i;
        if (i > b) words.push_back(s.substr(b, i - b));
    }
    if (words.size() != 3 || words[0] != L"SET" || (words[1] != L"DEFINE" && words[1] != L"DEF")) return false;
    if (words[2] != L"ON" && words[2] != L"OFF") return false;
    on = words[2] == L"ON";
    return true;
}

// Takes SET DEFINE lines off the front of a statement: the splitter, knowing nothing of SQL*Plus
// commands, runs one written without a ";" into the statement after it.
std::wstring TakeDefineLines(std::wstring_view text, bool& define) {
    for (;;) {
        const size_t nl = text.find(L'\n');
        const std::wstring_view line = text.substr(0, nl);
        bool on = false;
        if (!DefineLine(line, on)) break;
        define = on;
        text = nl == std::wstring_view::npos ? std::wstring_view() : text.substr(nl + 1);
    }
    return std::wstring(TrimView(text));
}

// The text's comments: no variable is looked for in one. (SQL*Plus does substitute in them,
// which is a well-known nuisance; a commented-out "&x" asking for a value helps no one.)
std::vector<std::pair<uint32_t, uint32_t>> Comments(const std::vector<Token>& tokens) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const Token& t : tokens)
        if (t.kind == TokenKind::Comment) out.emplace_back(t.begin, t.end);
    return out;
}

// &name or &&name at i (text[i] == '&'): its extent, and the name. False when no name follows
// ("Tom & Jerry", a lone "&").
bool SubstitutionAt(std::wstring_view text, size_t i, size_t& end, std::wstring& name) {
    size_t j = i + 1;
    if (j < text.size() && text[j] == L'&') ++j;
    const size_t b = j;
    while (j < text.size() && NameChar(text[j])) ++j;
    if (j == b) return false;
    name.assign(text.substr(b, j - b));
    if (j < text.size() && text[j] == L'.') ++j;  // "&x." ends the name: the "." is not kept
    end = j;
    return true;
}

template <class F>
void ForEachSubstitution(std::wstring_view text, Dialect dialect, F f) {
    const auto comments = Comments(Lex(text, dialect));
    size_t c = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        while (c < comments.size() && comments[c].second <= i) ++c;
        if (c < comments.size() && comments[c].first <= i) {
            i = comments[c].second - 1;
            continue;
        }
        if (text[i] != L'&') continue;
        size_t end = 0;
        std::wstring name;
        if (!SubstitutionAt(text, i, end, name)) continue;
        f(i, end, name);
        i = end - 1;
    }
}

std::wstring SubstitutionKey(std::wstring_view name) { return L"&" + ToUpperAscii(name); }

}  // namespace

Scan Find(const std::vector<std::wstring>& statements, Dialect dialect, bool binds) {
    Scan scan;
    bool define = true;
    int anonymous = 0;  // "?" placeholders, numbered across the whole run: each its own value
    auto note = [&](const std::wstring& key, const std::wstring& name, bool bind) {
        for (const Variable& v : scan.variables)
            if (v.key == key) return;
        scan.variables.push_back({key, name, bind});
    };
    for (const std::wstring& given : statements) {
        Statement s;
        s.text = dialect == Dialect::Oracle ? TakeDefineLines(given, define) : given;
        if (s.text.empty()) continue;
        s.define = dialect == Dialect::Oracle && define;
        if (s.define)
            ForEachSubstitution(s.text, dialect, [&](size_t, size_t, const std::wstring& name) {
                note(SubstitutionKey(name), L"&" + name, false);
            });
        // DDL takes no binds, and a trigger's body is full of :new and :old, which are not
        // binds either.
        const bool ddl = EqualsNoCase(FirstKeyword(s.text), L"CREATE") || EqualsNoCase(FirstKeyword(s.text), L"ALTER");
        if (binds && !ddl) {
            const std::wstring_view text = s.text;
            for (const Token& t : Lex(text, dialect)) {
                const std::wstring_view w = text.substr(t.begin, t.end - t.begin);
                Bind b;
                if (dialect == Dialect::Oracle && t.kind == TokenKind::Variable && w.size() > 1 && w[0] == L':') {
                    b = {L":" + ToUpperAscii(w.substr(1)), ToUpperAscii(w.substr(1))};  // Oracle folds them
                } else if (dialect == Dialect::Sqlite && t.kind == TokenKind::Variable && !w.empty() &&
                           (w[0] == L':' || w[0] == L'$' || w[0] == L'@' || w[0] == L'?')) {
                    if (w == L"?")
                        b = {L"?#" + std::to_wstring(++anonymous), {}};
                    else
                        b = {std::wstring(w), std::wstring(w)};  // SQLite compares them exactly
                } else if ((dialect == Dialect::MySql || dialect == Dialect::SqlServer) && w == L"?" &&
                           t.kind != TokenKind::String &&
                           t.kind != TokenKind::Comment && t.kind != TokenKind::Quoted) {
                    b = {L"?#" + std::to_wstring(++anonymous), {}};
                } else {
                    continue;
                }
                // Once per statement for a name: one value binds every place it appears.
                const bool seen = !b.driverName.empty() &&
                                  std::any_of(s.binds.begin(), s.binds.end(), [&](const Bind& x) { return x.key == b.key; });
                if (!seen) s.binds.push_back(b);
                note(b.key, b.key.rfind(L"?#", 0) == 0 ? L"?" + b.key.substr(2) : std::wstring(w), true);
            }
        }
        scan.statements.push_back(std::move(s));
    }
    scan.definesOnly = scan.statements.empty() && !statements.empty();
    return scan;
}

std::wstring Substitute(const Statement& statement, Dialect dialect, const std::map<std::wstring, std::wstring>& values) {
    if (!statement.define) return statement.text;
    const std::wstring& text = statement.text;
    std::wstring out;
    size_t copied = 0;
    ForEachSubstitution(text, dialect, [&](size_t begin, size_t end, const std::wstring& name) {
        const auto v = values.find(SubstitutionKey(name));
        if (v == values.end()) return;  // not given: left as written, for the server to refuse
        out.append(text, copied, begin - copied);
        out += v->second;
        copied = end;
    });
    out.append(text, copied, std::wstring::npos);
    return out;
}

bool ParseDate(std::wstring_view text, int& year, int& month, int& day, int& hour, int& minute, int& second) {
    const std::wstring s(TrimView(text));
    year = month = day = hour = minute = second = 0;
    size_t i = 0;
    auto number = [&](int digits, int& v) {
        if (i + digits > s.size()) return false;
        v = 0;
        for (int k = 0; k < digits; ++k, ++i) {
            if (s[i] < L'0' || s[i] > L'9') return false;
            v = v * 10 + (s[i] - L'0');
        }
        return true;
    };
    auto sep = [&](wchar_t c) { return i < s.size() && s[i] == c && (++i, true); };
    if (!number(4, year) || !sep(L'-') || !number(2, month) || !sep(L'-') || !number(2, day)) return false;
    if (i < s.size()) {
        if (!(sep(L' ') || sep(L'T')) || !number(2, hour) || !sep(L':') || !number(2, minute)) return false;
        if (i < s.size() && (!sep(L':') || !number(2, second))) return false;
    }
    if (i != s.size()) return false;
    static const int days[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (month < 1 || month > 12 || day < 1 || day > days[month - 1] || (month == 2 && day == 29 && !leap)) return false;
    return hour < 24 && minute < 60 && second < 60;
}

std::wstring CheckValue(BindValue::Type type, std::wstring_view text) {
    const std::wstring s(TrimView(text));
    if (type == BindValue::Type::Number) {
        // Digits, one ".", an exponent: what all three engines read as a number literal.
        size_t i = 0;
        if (i < s.size() && (s[i] == L'-' || s[i] == L'+')) ++i;
        size_t digits = 0;
        while (i < s.size() && iswdigit(s[i])) ++i, ++digits;
        if (i < s.size() && s[i] == L'.') {
            ++i;
            while (i < s.size() && iswdigit(s[i])) ++i, ++digits;
        }
        if (digits > 0 && i < s.size() && (s[i] == L'e' || s[i] == L'E')) {
            ++i;
            if (i < s.size() && (s[i] == L'-' || s[i] == L'+')) ++i;
            size_t e = 0;
            while (i < s.size() && iswdigit(s[i])) ++i, ++e;
            if (e == 0) digits = 0;
        }
        return digits > 0 && i == s.size() ? std::wstring() : L"Not a number";
    }
    if (type == BindValue::Type::Date) {
        int y, mo, d, h, mi, se;
        return ParseDate(s, y, mo, d, h, mi, se) ? std::wstring() : L"Not a date: YYYY-MM-DD, with HH:MI[:SS] if wanted";
    }
    return {};
}

}  // namespace sqc::vars
