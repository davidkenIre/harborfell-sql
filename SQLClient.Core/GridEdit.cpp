#include "GridEdit.h"

#include <algorithm>
#include <cwctype>

#include "Text.h"

namespace sqc::edit {

namespace {

std::wstring Upper(std::wstring_view s) {
    std::wstring u(s);
    for (auto& c : u) c = static_cast<wchar_t>(std::towupper(c));
    return u;
}

std::vector<std::wstring> SplitColumns(const std::string& list) {
    std::vector<std::wstring> out;
    size_t start = 0;
    while (start <= list.size()) {
        size_t comma = list.find(',', start);
        std::string part = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        while (!part.empty() && part.front() == ' ') part.erase(part.begin());
        while (!part.empty() && part.back() == ' ') part.pop_back();
        if (!part.empty()) out.push_back(Widen(part));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

}  // namespace

constexpr size_t kOracleChunk = 1900;

std::string Literal(const Cell& cell, bool numeric, Dialect dialect) {
    if (cell.binary && !cell.null) {
        // Issue #97: bytes as a hex literal - X'..' on MySQL and SQLite, HEXTORAW on Oracle
        // (which turns RAW into a BLOB where one is wanted). The grid's hex is checked here, so a
        // cell's text can only ever become hex digits in the SQL.
        std::string bytes;
        // Not the whole value, or not hex: never NULL (that would wipe the value) but text no
        // engine parses, so the statement fails and the save stops there.
        if (cell.truncated || !value::ParseHex(cell.text, bytes)) return "(value not available)";
        const std::string hex = value::ToHex(bytes);
        if (dialect == Dialect::SqlServer) return "0x" + hex;  // issue #115
        return dialect == Dialect::Oracle ? "HEXTORAW('" + hex + "')" : "X'" + hex + "'";
    }
    if (dialect == Dialect::Oracle && !numeric && !cell.null && cell.text.size() > kOracleChunk) {
        // Oracle refuses a string literal over 4,000 bytes (ORA-01704), so a long value - a CLOB
        // loaded from a file - goes as CLOB pieces joined with ||. Each piece is at most 1,900
        // bytes before its quotes are doubled, cut between UTF-8 characters.
        const std::string& s = cell.text;
        std::string out;
        size_t i = 0;
        while (i < s.size()) {
            size_t n = std::min(kOracleChunk, s.size() - i);
            while (n > 1 && i + n < s.size() && (static_cast<unsigned char>(s[i + n]) & 0xC0) == 0x80) --n;
            out += (out.empty() ? "" : " || ") + std::string("TO_CLOB(") + SqlLiteral(Cell{s.substr(i, n)}, false) + ")";
            i += n;
        }
        return out;
    }
    std::string out = SqlLiteral(cell, numeric);
    // T-SQL: a plain '...' is the database's code page, so anything outside it would arrive as
    // "?". N'...' is Unicode, and converts to VARCHAR where the column is one (issue #115).
    if (dialect == Dialect::SqlServer && !out.empty() && out[0] == '\'') out.insert(0, 1, 'N');
    return out;
}

bool KeyUsable(const Target& target, const Row& original) {
    for (int c : target.key)
        if (c < 0 || static_cast<size_t>(c) >= original.size() || (original[c].binary && original[c].truncated)) return false;
    return !target.key.empty();
}

std::wstring KeyWhere(const Target& target, const Row& original, Dialect dialect) {
    std::wstring w;
    for (size_t k = 0; k < target.key.size(); ++k) {
        const int c = target.key[k];
        const Cell& v = original[c];
        w += (k ? L" AND " : L"") + target.keyNames[k] +
             (v.null ? std::wstring(L" IS NULL") : L" = " + Widen(Literal(v, target.numeric[c], dialect)));
    }
    return w;
}

std::wstring ValueQuery(const Target& target, int column, const Row& original, Dialect dialect) {
    if (column < 0 || static_cast<size_t>(column) >= target.columns.size() || target.columns[column].empty() ||
        !KeyUsable(target, original))
        return {};
    return L"SELECT " + target.columns[column] + L" FROM " + target.table + L" WHERE " + KeyWhere(target, original, dialect);
}

bool SingleTable(std::wstring_view sql, Dialect dialect, complete::TableRef& table, std::wstring& why) {
    if (FirstKeyword(sql) != L"SELECT") {
        why = L"Only the rows of a SELECT can be edited.";
        return false;
    }
    int depth = 0;
    for (const Token& t : Lex(sql, dialect)) {
        const std::wstring_view s = sql.substr(t.begin, t.end - t.begin);
        if (t.kind == TokenKind::Punctuation && s == L"(") ++depth;
        if (t.kind == TokenKind::Punctuation && s == L")") --depth;
        if (t.kind != TokenKind::Keyword || depth > 0) continue;
        const std::wstring k = Upper(s);
        if (k == L"JOIN" || k == L"UNION" || k == L"INTERSECT" || k == L"MINUS" || k == L"EXCEPT") {
            why = L"The result comes from more than one table (" + k + L").";
            return false;
        }
        if (k == L"GROUP" || k == L"DISTINCT" || k == L"HAVING") {
            why = L"Its rows are computed (" + k + L"), not a table's rows.";
            return false;
        }
    }
    const auto tables = complete::StatementTables(sql, dialect);
    if (tables.size() != 1) {
        why = tables.empty() ? L"The result does not come from a table." : L"The result comes from more than one table.";
        return false;
    }
    table = tables.front();
    return true;
}

bool MakeTarget(const ResultData& result, const std::wstring& quotedTable, const std::vector<ColumnInfo>& tableColumns,
                const std::vector<IndexInfo>& indexes, Dialect dialect, Target& target, std::wstring& why) {
    target = Target{};
    target.table = quotedTable;
    const size_t n = result.columns.size();
    target.columns.assign(n, L"");
    target.numeric.assign(n, false);
    // Each result column to its table column, by name; a name the result has twice is neither.
    std::vector<int> tableIndex(n, -1);
    for (size_t c = 0; c < n; ++c) {
        const std::wstring name = Upper(Widen(result.columns[c].name));
        int dup = 0;
        for (size_t o = 0; o < n; ++o) dup += Upper(Widen(result.columns[o].name)) == name ? 1 : 0;
        if (dup > 1) continue;
        for (size_t t = 0; t < tableColumns.size(); ++t)
            if (Upper(Widen(tableColumns[t].name)) == name) {
                tableIndex[c] = static_cast<int>(t);
                target.columns[c] = QuoteIdentifier(Widen(tableColumns[t].name), dialect);
                target.numeric[c] = result.columns[c].numeric;
            }
    }
    auto resultColumn = [&](const std::wstring& tableColumn) {
        for (size_t c = 0; c < n; ++c)
            if (tableIndex[c] >= 0 && Upper(Widen(tableColumns[tableIndex[c]].name)) == Upper(tableColumn)) return static_cast<int>(c);
        return -1;
    };
    auto useKey = [&](const std::vector<std::wstring>& cols, const std::wstring& label) {
        std::vector<int> key;
        for (const auto& k : cols) {
            const int c = resultColumn(k);
            if (c < 0) return false;
            key.push_back(c);
        }
        if (key.empty()) return false;
        target.key = key;
        for (int c : key) target.keyNames.push_back(target.columns[c]);
        std::wstring list;
        for (const auto& k : cols) list += (list.empty() ? L"" : L", ") + k;
        target.keyLabel = label + L" (" + list + L")";
        return true;
    };
    // The primary key: the columns flagged so (SQLite's INTEGER PRIMARY KEY has no index).
    std::vector<std::wstring> primary;
    for (const auto& c : tableColumns)
        if (c.key == "PRI" || c.key == "P") primary.push_back(Widen(c.name));
    if (primary.empty())
        for (const auto& i : indexes)
            if (i.primary) primary = SplitColumns(i.columns);
    if (useKey(primary, L"primary key")) return true;
    // A unique key whose columns cannot be NULL: "WHERE x IS NULL" would find every such row.
    for (const auto& i : indexes) {
        if (!i.unique || i.primary) continue;
        const auto cols = SplitColumns(i.columns);
        const bool notNull = std::all_of(cols.begin(), cols.end(), [&](const std::wstring& k) {
            return std::any_of(tableColumns.begin(), tableColumns.end(),
                               [&](const ColumnInfo& c) { return Upper(Widen(c.name)) == Upper(k) && !c.nullable; });
        });
        if (notNull && useKey(cols, L"unique key " + Widen(i.name))) return true;
    }
    // Oracle's ROWID, SQLite's rowid, when the query selected it.
    if (dialect == Dialect::Oracle || dialect == Dialect::Sqlite) {
        const std::wstring pseudo = dialect == Dialect::Oracle ? L"ROWID" : L"rowid";
        for (size_t c = 0; c < n; ++c)
            if (Upper(Widen(result.columns[c].name)) == L"ROWID") {
                target.key = {static_cast<int>(c)};
                target.keyNames = {pseudo};
                target.keyLabel = pseudo;
                target.columns[c].clear();  // not a column to edit
                return true;
            }
    }
    if (primary.empty()) {
        why = L"The table has no primary key or unique NOT NULL key";
        if (dialect == Dialect::Oracle) why += L"; add ROWID to the select list to edit by it";
        if (dialect == Dialect::Sqlite) why += L"; add rowid to the select list to edit by it";
        why += L".";
    } else {
        std::wstring list;
        for (const auto& k : primary) list += (list.empty() ? L"" : L", ") + k;
        why = L"The result leaves out the primary key (" + list + L"): select it too to edit the rows.";
    }
    return false;
}

std::vector<std::wstring> Statements(const Target& target, const std::vector<Change>& changes, Dialect dialect) {
    auto where = [&](const Row& original) { return KeyWhere(target, original, dialect); };
    std::vector<std::wstring> out;
    for (const auto& ch : changes)
        if (ch.kind == Change::Kind::Delete) out.push_back(L"DELETE FROM " + target.table + L" WHERE " + where(ch.original));
    for (const auto& ch : changes) {
        if (ch.kind != Change::Kind::Update) continue;
        std::wstring set;
        for (size_t c = 0; c < ch.values.size() && c < target.columns.size(); ++c)
            if (c < ch.set.size() && ch.set[c] && !target.columns[c].empty())
                set += (set.empty() ? L"" : L", ") + target.columns[c] + L" = " + Widen(Literal(ch.values[c], target.numeric[c], dialect));
        if (!set.empty()) out.push_back(L"UPDATE " + target.table + L" SET " + set + L" WHERE " + where(ch.original));
    }
    for (const auto& ch : changes) {
        if (ch.kind != Change::Kind::Insert) continue;
        std::wstring cols, vals;
        for (size_t c = 0; c < ch.values.size() && c < target.columns.size(); ++c)
            if (c < ch.set.size() && ch.set[c] && !target.columns[c].empty()) {
                cols += (cols.empty() ? L"" : L", ") + target.columns[c];
                vals += (vals.empty() ? L"" : L", ") + Widen(Literal(ch.values[c], target.numeric[c], dialect));
            }
        // Nothing typed in: a row of defaults, as each engine spells it.
        out.push_back(cols.empty() ? (dialect == Dialect::MySql ? L"INSERT INTO " + target.table + L" () VALUES ()"
                                                                 : L"INSERT INTO " + target.table + L" DEFAULT VALUES")
                                   : L"INSERT INTO " + target.table + L" (" + cols + L") VALUES (" + vals + L")");
    }
    return out;
}

}  // namespace sqc::edit
