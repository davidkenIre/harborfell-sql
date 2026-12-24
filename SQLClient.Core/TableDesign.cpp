#include "TableDesign.h"

#include <algorithm>
#include <cctype>
#include <map>

#include "GridEdit.h"
#include "Sql.h"
#include "Text.h"

namespace sqc::design {

namespace {

std::string Upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool Same(std::string_view a, std::string_view b) {  // case-insensitive, ASCII
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::toupper(static_cast<unsigned char>(x)) == std::toupper(static_cast<unsigned char>(y)); });
}

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool Plain(std::string_view s) {
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_' || static_cast<unsigned char>(s[0]) >= 0x80)) return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || c == '#' || static_cast<unsigned char>(c) >= 0x80;
    });
}

bool Quoted(std::string_view s) {
    return s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '`' && s.back() == '`') || (s.front() == '[' && s.back() == ']'));
}

std::string Q(std::string_view name, Dialect d) { return Narrow(QuoteIdentifier(Widen(name), d)); }

std::string Lit(const std::string& s, Dialect d) { return edit::Literal(Cell{s, false}, false, d); }

// A loaded part under its own name is written exactly so; a name typed in the designer as
// Name() makes it.
std::string ColumnName(const Column& c, Dialect d) {
    return !c.original.empty() && c.name == c.original ? Q(c.original, d) : Name(c.name, d);
}

std::string TableName(const std::string& schema, const std::string& name, Dialect d, bool loaded) {
    const std::string n = loaded ? Q(name, d) : Name(name, d);
    if (schema.empty() || (d == Dialect::Sqlite && schema == "main")) return n;
    return Q(schema, d) + "." + n;
}

// A table named in a foreign key: "table" or "schema.table".
std::string RefName(std::string_view ref, Dialect d) {
    std::string r = Trim(ref);
    const size_t dot = r.find('.');
    auto part = [&](std::string_view p) { return Quoted(p) ? std::string(p) : Name(p, d); };
    if (dot == std::string::npos || Quoted(r)) return part(r);
    return part(Trim(std::string_view(r).substr(0, dot))) + "." + part(Trim(std::string_view(r).substr(dot + 1)));
}

bool IsConstant(std::string_view v) {  // a default SQLite takes bare: a literal, not an expression
    const std::string u = Upper(std::string(v));
    if (u == "NULL" || u == "TRUE" || u == "FALSE" || u == "CURRENT_TIME" || u == "CURRENT_DATE" || u == "CURRENT_TIMESTAMP") return true;
    if (v.size() >= 2 && v.front() == '\'' && v.back() == '\'') return true;
    if (v.size() >= 3 && (v[0] == 'X' || v[0] == 'x') && v[1] == '\'' && v.back() == '\'') return true;
    if (!v.empty() && v.front() == '(' && v.back() == ')') return true;  // already an expression in brackets
    size_t i = 0;
    if (i < v.size() && (v[i] == '-' || v[i] == '+')) ++i;
    bool digit = false, dot = false;
    for (; i < v.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(v[i]))) digit = true;
        else if (v[i] == '.' && !dot) dot = true;
        else return false;
    }
    return digit;
}

std::string SqliteDefault(const std::string& v) { return IsConstant(v) ? v : "(" + v + ")"; }

std::string KeyList(const Table& t, Dialect d) {
    std::string out;
    for (const auto& c : t.columns)
        if (c.key) out += (out.empty() ? "" : ", ") + ColumnName(c, d);
    return out;
}

std::string ForeignKeySql(const ForeignKey& f, const Table& t, Dialect d) {
    std::string s = f.name.empty() ? "" : "CONSTRAINT " + Name(f.name, d) + " ";
    // SQL Server resolves a bare table name in the login's default schema (dbo), not the
    // referencing table's: a key to "parent" from sales.child must say sales.parent (issue #120;
    // the designer's own test, in dbo, could not see it). Oracle and MySQL resolve it in the
    // current schema, which is the one the statements run in.
    std::string ref = RefName(f.refTable, d);
    if (d == Dialect::SqlServer && !t.schema.empty() && Trim(f.refTable).find('.') == std::string::npos) ref = Q(t.schema, d) + "." + ref;
    s += "FOREIGN KEY (" + NameList(f.columns, d, &t) + ") REFERENCES " + ref + " (" + NameList(f.refColumns, d) + ")";
    if (!Trim(f.onDelete).empty()) s += " ON DELETE " + Upper(Trim(f.onDelete));
    return s;
}

std::string CheckSql(const Check& c, Dialect d) {
    return (c.name.empty() ? "" : "CONSTRAINT " + Name(c.name, d) + " ") + "CHECK (" + Trim(c.expression) + ")";
}

std::string IndexName(const Table& t, const Index& i, Dialect d) {
    if (!i.name.empty()) return !i.original.empty() && i.name == i.original ? Q(i.name, d) : Name(i.name, d);
    // Unnamed: the table's name and the first column's.
    const auto cols = SplitList(i.columns);
    std::string first = cols.empty() ? "cols" : cols[0];
    first = first.substr(0, first.find_first_of(" ("));  // "placed DESC": placed
    first.erase(std::remove_if(first.begin(), first.end(), [](char c) { return !std::isalnum(static_cast<unsigned char>(c)) && c != '_'; }),
                first.end());
    return Name(t.name + "_" + first + (i.unique ? "_uk" : "_ix"), d);
}

std::string CreateIndexSql(const Table& t, const Index& i, Dialect d, bool loadedName) {
    std::string s = std::string("CREATE ") + (i.unique ? "UNIQUE " : "") + "INDEX ";
    const std::string name = IndexName(t, i, d);
    const std::string table = TableName(t.schema, t.name, d, loadedName);
    switch (d) {
        case Dialect::Oracle: s += (t.schema.empty() ? "" : Q(t.schema, d) + ".") + name + " ON " + table; break;
        // SQLite: the index's schema is the table's, and ON names the table bare.
        case Dialect::Sqlite:
            s += (t.schema.empty() || t.schema == "main" ? "" : Q(t.schema, d) + ".") + name + " ON " + (loadedName ? Q(t.name, d) : Name(t.name, d));
            break;
        default: s += name + " ON " + table; break;
    }
    return s + " (" + NameList(i.columns, d, &t) + ")";
}

std::string DropIndexSql(const Table& t, const std::string& name, Dialect d, const std::string& table) {
    switch (d) {
        case Dialect::MySql:
        case Dialect::SqlServer: return "DROP INDEX " + Q(name, d) + " ON " + table;
        default: return "DROP INDEX " + (t.schema.empty() ? "" : Q(t.schema, d) + ".") + Q(name, d);
    }
}

// The CREATE TABLE alone; under another name for a rebuild.
std::string CreateTableSql(const Table& t, Dialect d, bool loadedName) {
    std::vector<std::string> parts;
    for (const auto& c : t.columns) parts.push_back(ColumnDefinition(c, d));
    const std::string keys = KeyList(t, d);
    if (!keys.empty()) parts.push_back((t.keyName.empty() ? "" : "CONSTRAINT " + Q(t.keyName, d) + " ") + "PRIMARY KEY (" + keys + ")");
    for (const auto& i : t.indexes)
        if (i.constraint)
            parts.push_back((d == Dialect::SqlServer && !i.name.empty() ? "CONSTRAINT " + IndexName(t, i, d) + " " : std::string()) + "UNIQUE (" +
                            NameList(i.columns, d, &t) + ")");
    for (const auto& f : t.foreignKeys) parts.push_back(ForeignKeySql(f, t, d));
    for (const auto& c : t.checks) parts.push_back(CheckSql(c, d));
    std::string s = "CREATE TABLE " + TableName(t.schema, t.name, d, loadedName) + " (";
    for (size_t k = 0; k < parts.size(); ++k) s += (k ? ",\n    " : "\n    ") + parts[k];
    s += "\n)";
    if (d == Dialect::Sqlite && !Trim(t.options).empty()) s += " " + Trim(t.options);
    if (d == Dialect::MySql && !t.comment.empty()) s += " COMMENT = " + Lit(t.comment, d);
    return s;
}

std::string Validate(const Table& t, Dialect d) {
    if (Trim(t.name).empty()) return "The table needs a name.";
    if (t.columns.empty()) return "The table needs a column.";
    std::vector<std::string> seen;
    for (const auto& c : t.columns) {
        if (Trim(c.name).empty()) return "Every column needs a name.";
        if (Trim(c.type).empty() && d != Dialect::Sqlite) return "Column " + c.name + " needs a type.";
        for (const auto& s : seen)
            if (Same(s, c.name)) return "Two columns are called " + c.name + ".";
        seen.push_back(c.name);
    }
    for (const auto& i : t.indexes)
        if (SplitList(i.columns).empty()) return "Index " + (i.name.empty() ? std::string("(new)") : i.name) + " needs its columns.";
    for (const auto& f : t.foreignKeys) {
        if (SplitList(f.columns).empty() || Trim(f.refTable).empty() || SplitList(f.refColumns).empty())
            return "Foreign key " + (f.name.empty() ? std::string("(new)") : f.name) + " needs its columns, the table it references and that table's columns.";
        if (SplitList(f.columns).size() != SplitList(f.refColumns).size())
            return "Foreign key " + (f.name.empty() ? std::string("(new)") : f.name) + " has a different number of columns on each side.";
    }
    for (const auto& c : t.checks)
        if (Trim(c.expression).empty()) return "Check " + (c.name.empty() ? std::string("(new)") : c.name) + " needs its condition.";
    return {};
}

const Column* Find(const Table& t, const std::string& name) {
    for (const auto& c : t.columns)
        if (c.name == name) return &c;
    return nullptr;
}

// What of MySQL's EXTRA a column definition says: AUTO_INCREMENT and ON UPDATE. The rest
// (DEFAULT_GENERATED, VIRTUAL GENERATED) is the catalog describing, not syntax.
std::string DefinedExtra(const std::string& extra) {
    const std::string u = Upper(extra);
    // SQL Server (issues #119, #120): IDENTITY(seed,step) and a computed column's AS ... are
    // the definition itself; a difference in them is a change (one Alter then refuses).
    if (const std::string t = Trim(u); t.rfind("IDENTITY", 0) == 0 || t.rfind("AS ", 0) == 0) return t;
    std::string out;
    if (u.find("AUTO_INCREMENT") != std::string::npos) out += "AUTO_INCREMENT";
    if (const size_t on = u.find("ON UPDATE "); on != std::string::npos) out += " " + Trim(std::string_view(u).substr(on));
    return out;
}

bool ColumnChanged(const Column& a, const Column& b) {  // other than its name
    return a.type != b.type || a.nullable != b.nullable || Trim(a.defaultValue) != Trim(b.defaultValue) || a.comment != b.comment ||
           DefinedExtra(a.extra) != DefinedExtra(b.extra);
}

// The key as the loaded columns it is made of: the same list means the same key.
std::vector<std::string> KeyIdentity(const Table& t, bool after) {
    std::vector<std::string> out;
    for (const auto& c : t.columns)
        if (c.key) out.push_back(after ? (c.original.empty() ? "\x01" + c.name : c.original) : c.name);
    return out;
}

template <class T>
const T* Original(const std::vector<T>& before, const std::string& original) {
    if (original.empty()) return nullptr;
    for (const auto& b : before)
        if (b.original == original) return &b;
    return nullptr;
}

bool Equal(const Index& a, const Index& b) { return a.name == b.name && Trim(a.columns) == Trim(b.columns) && a.unique == b.unique; }
bool Equal(const ForeignKey& a, const ForeignKey& b) {
    return a.name == b.name && Trim(a.columns) == Trim(b.columns) && Trim(a.refTable) == Trim(b.refTable) &&
           Trim(a.refColumns) == Trim(b.refColumns) && Upper(Trim(a.onDelete)) == Upper(Trim(b.onDelete));
}
bool Equal(const Check& a, const Check& b) { return a.name == b.name && Trim(a.expression) == Trim(b.expression); }

// Parts of before that after no longer has as they were (removed, or changed: dropped and
// made again), and parts of after that are new or changed.
template <class T>
void Diff(const std::vector<T>& before, const std::vector<T>& after, std::vector<const T*>& gone, std::vector<const T*>& made) {
    for (const auto& b : before) {
        bool kept = false;
        for (const auto& a : after)
            if (a.original == b.original && Equal(a, b)) kept = true;
        if (!kept) gone.push_back(&b);
    }
    for (const auto& a : after) {
        const T* b = Original(before, a.original);
        if (!b || !Equal(a, *b)) made.push_back(&a);
    }
}

bool Mentions(std::string_view text, const std::string& name) {  // a name in a list or an expression
    const std::string u = Upper(std::string(text)), n = Upper(name);
    for (size_t at = u.find(n); at != std::string::npos; at = u.find(n, at + 1)) {
        const bool startOk = at == 0 || !(std::isalnum(static_cast<unsigned char>(u[at - 1])) || u[at - 1] == '_');
        const size_t e = at + n.size();
        const bool endOk = e >= u.size() || !(std::isalnum(static_cast<unsigned char>(u[e])) || u[e] == '_');
        if (startOk && endOk) return true;
    }
    return false;
}

Script SqliteRebuild(const Table& before, const Table& after) {
    Script s;
    s.rebuild = true;
    s.outsideTransaction = true;
    if (!before.unsupported.empty()) {
        s.error = "SQLite cannot make this change in place, and rebuilding the table would lose what the designer does not "
                  "show: " + before.unsupported + ". Change it with SQL in the editor.";
        return s;
    }
    const Dialect d = Dialect::Sqlite;
    const std::string old = TableName(before.schema, before.name, d, true);
    Table made = after;  // created under a name of its own, renamed once the old one is gone
    made.name = after.name + "__rebuild";
    const std::string newName = TableName(after.schema, made.name, d, true);
    auto& st = s.statements;
    st.push_back("PRAGMA foreign_keys = OFF");
    st.push_back("BEGIN");
    st.push_back(CreateTableSql(made, d, true));
    std::string to, from;
    for (const auto& c : after.columns)
        if (!c.original.empty() && Find(before, c.original)) {
            to += (to.empty() ? "" : ", ") + ColumnName(c, d);
            from += (from.empty() ? "" : ", ") + Q(c.original, d);
        }
    if (!to.empty()) st.push_back("INSERT INTO " + newName + " (" + to + ")\nSELECT " + from + " FROM " + old);
    st.push_back("DROP TABLE " + old);
    // legacy_alter_table: the rename does not check the views and triggers that name the old
    // table (gone for the moment), which it otherwise refuses to rename past.
    st.push_back("PRAGMA legacy_alter_table = ON");
    st.push_back("ALTER TABLE " + newName + " RENAME TO " + (after.name == before.name ? Q(before.name, d) : Name(after.name, d)));
    st.push_back("PRAGMA legacy_alter_table = OFF");
    for (const auto& i : after.indexes)
        if (!i.constraint) st.push_back(CreateIndexSql(after, i, d, after.name == before.name));
    for (const auto& t : before.triggers) st.push_back(t);
    st.push_back("COMMIT");
    st.push_back("PRAGMA foreign_keys = ON");
    s.notes.push_back("SQLite cannot change this in place, so the table is rebuilt: created again as designed, its rows copied across, the "
                      "old one dropped. Its indexes and triggers are made again. Foreign keys are off while it runs, and it commits.");
    return s;
}

}  // namespace

std::string Name(std::string_view name, Dialect d) {
    std::string n = Trim(name);
    if (Quoted(n)) return n;
    // Oracle folds an unquoted name to upper case; a name typed in lower case means that. One
    // with capitals in it was meant as written.
    if (d == Dialect::Oracle && Plain(n) && Upper(n) != n && std::none_of(n.begin(), n.end(), [](char c) { return std::isupper(static_cast<unsigned char>(c)); }))
        n = Upper(n);
    return Q(n, d);
}

std::vector<std::string> SplitList(std::string_view list) {
    std::vector<std::string> out;
    int depth = 0;
    char quote = 0;
    size_t start = 0;
    for (size_t i = 0; i <= list.size(); ++i) {
        const char c = i < list.size() ? list[i] : ',';
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') quote = c;
        else if (c == '(') ++depth;
        else if (c == ')') --depth;
        else if (c == ',' && depth == 0) {
            std::string item = Trim(list.substr(start, i - start));
            if (!item.empty()) out.push_back(std::move(item));
            start = i + 1;
        }
    }
    return out;
}

std::string NameList(std::string_view list, Dialect d, const Table* table) {
    std::string out;
    for (const auto& item : SplitList(list)) {
        // "name" or "name ASC|DESC": the name quoted; anything else is an expression, as typed.
        std::string head = item, tail;
        if (const size_t sp = item.find_last_of(' '); sp != std::string::npos) {
            const std::string dir = Upper(Trim(item.substr(sp + 1)));
            if (dir == "ASC" || dir == "DESC") {
                head = Trim(item.substr(0, sp));
                tail = " " + dir;
            }
        }
        std::string sql;
        if (Plain(head)) {
            const Column* match = nullptr;
            // A column's name, or the name it was loaded under: an index or key written before a
            // rename means the renamed column (the server renames it in them too).
            if (table) {
                for (const auto& c : table->columns)
                    if (!match && Same(c.name, head)) match = &c;
                for (const auto& c : table->columns)
                    if (!match && !c.original.empty() && Same(c.original, head)) match = &c;
            }
            sql = match ? ColumnName(*match, d) : Name(head, d);
        } else {
            sql = head;
        }
        out += (out.empty() ? "" : ", ") + sql + tail;
    }
    return out;
}

std::string ColumnDefinition(const Column& c, Dialect d) {
    std::string s = ColumnName(c, d);
    if (!Trim(c.type).empty()) s += " " + Trim(c.type);
    const std::string def = Trim(c.defaultValue);
    const std::string extra = Upper(c.extra);
    switch (d) {
        case Dialect::MySql: {
            s += c.nullable ? " NULL" : " NOT NULL";
            if (!def.empty()) s += " DEFAULT " + def;
            if (extra.find("AUTO_INCREMENT") != std::string::npos) s += " AUTO_INCREMENT";
            if (const size_t on = extra.find("ON UPDATE "); on != std::string::npos) s += " " + Trim(std::string_view(c.extra).substr(on));
            if (!c.comment.empty()) s += " COMMENT " + Lit(c.comment, d);
            break;
        }
        case Dialect::Oracle:
            if (!def.empty()) s += " DEFAULT " + def;
            if (!c.nullable) s += " NOT NULL";
            break;
        case Dialect::SqlServer:  // issue #119
            // A computed column is its expression, no type; IDENTITY(seed,step) goes after the type.
            if (Trim(c.extra).rfind("AS ", 0) == 0) return ColumnName(c, d) + " " + Trim(c.extra);
            if (extra.rfind("IDENTITY", 0) == 0) s += " " + Trim(c.extra);
            s += c.nullable ? " NULL" : " NOT NULL";
            if (!def.empty()) s += " DEFAULT " + def;
            break;
        default:
            if (!c.nullable) s += " NOT NULL";
            if (!def.empty()) s += " DEFAULT " + SqliteDefault(def);
            break;
    }
    return s;
}

// ---- SQL Server (issue #119) -----------------------------------------------------------------
//
// SQL Server keeps a column's default as a constraint of its own, usually under a name the
// server made up (DF__customer__credi__3B75D760). A column with one cannot be dropped, nor its
// type changed, until the default is dropped. The model does not carry those names: each
// statement that touches a default looks it up in the same batch, so whatever the server
// called it, and a default made again keeps the name it had. Each statement here is one batch
// on its own, which is how the designer runs them, so its DECLAREs never meet.
//
// Renames are sp_rename, which takes the new name bare. The primary key is dropped by the name
// sys.key_constraints gives, for the same reason as the defaults.

namespace {

std::string Bare(std::string_view name) {  // a name as sp_rename and the catalog functions take it
    std::string n = Trim(name);
    if (Quoted(n)) n = n.substr(1, n.size() - 2);
    return n;
}

// Drops the column's default, if it has one; runs `middle` (one statement, or none); then
// gives the column `def` (none: no default), under the old default's name when there was one.
std::string SqlServerDefaultBatch(const std::string& table, const std::string& column, const std::string& middle, const std::string& def,
                                  const std::string& tableBare) {
    const Dialect d = Dialect::SqlServer;
    const std::string t = Lit(table, d);
    std::string s = "DECLARE @df sysname = (SELECT d.name FROM sys.default_constraints d WHERE d.parent_object_id = OBJECT_ID(" + t +
                    ") AND d.parent_column_id = COLUMNPROPERTY(OBJECT_ID(" + t + "), " + Lit(column, d) + ", 'ColumnId'));\n"
                    // EXEC () takes literals and variables only - no QUOTENAME in it - so the
                    // statement is put together in @sql first.
                    "DECLARE @sql nvarchar(max);\n"
                    "IF @df IS NOT NULL BEGIN SET @sql = N'ALTER TABLE ' + " + t + " + N' DROP CONSTRAINT ' + QUOTENAME(@df); EXEC (@sql); END;";
    if (!middle.empty()) s += "\nEXEC (" + Lit(middle, d) + ");";
    if (!def.empty())
        s += "\nSET @sql = N'ALTER TABLE ' + " + t + " + N' ADD CONSTRAINT ' + QUOTENAME(COALESCE(@df, " + Lit("DF_" + tableBare + "_" + column, d) +
             ")) + N' DEFAULT ' + " + Lit(def, d) + " + N' FOR ' + " + Lit(Q(column, d), d) + ";\nEXEC (@sql);";
    return s;
}

// MS_Description, the comment SSMS shows: dropped, then added when there is one. Not updated
// in place, so it does not matter whether the table already had one.
std::string SqlServerCommentSql(const std::string& schema, const std::string& table, const std::string& column, const std::string& value) {
    const Dialect d = Dialect::SqlServer;
    const std::string levels = "@level0type = N'SCHEMA', @level0name = " + Lit(schema.empty() ? "dbo" : schema, d) +
                               ", @level1type = N'TABLE', @level1name = " + Lit(table, d) +
                               (column.empty() ? std::string() : ", @level2type = N'COLUMN', @level2name = " + Lit(column, d));
    std::string s = "IF EXISTS (SELECT 1 FROM sys.fn_listextendedproperty(N'MS_Description', N'SCHEMA', " + Lit(schema.empty() ? "dbo" : schema, d) +
                    ", N'TABLE', " + Lit(table, d) + ", " + (column.empty() ? std::string("NULL, NULL") : "N'COLUMN', " + Lit(column, d)) +
                    "))\n    EXEC sys.sp_dropextendedproperty @name = N'MS_Description', " + levels + ";";
    if (!value.empty()) s += "\nEXEC sys.sp_addextendedproperty @name = N'MS_Description', @value = " + Lit(value, d) + ", " + levels + ";";
    return s;
}

bool Identity(const Column& c) { return Upper(Trim(c.extra)).rfind("IDENTITY", 0) == 0; }

Script SqlServerAlter(const Table& before, const Table& after, const std::vector<const Index*>& indexGone, const std::vector<const Index*>& indexMade,
                      const std::vector<const ForeignKey*>& fkGone, const std::vector<const ForeignKey*>& fkMade,
                      const std::vector<const Check*>& checkGone, const std::vector<const Check*>& checkMade, bool keyChanged,
                      const std::vector<const Column*>& dropped) {
    const Dialect d = Dialect::SqlServer;
    Script s;
    auto& st = s.statements;
    for (const auto& c : after.columns)
        if (const Column* b = c.original.empty() ? nullptr : Find(before, c.original);
            b && (Identity(c) || Identity(*b)) && Upper(Trim(c.extra)) != Upper(Trim(b->extra))) {
            s.error = "SQL Server cannot add, remove or change IDENTITY on column " + b->name +
                      " in place; it takes a new column or a new table. Make that change with SQL in the editor.";
            return s;
        }
    std::string table = TableName(before.schema, before.name, d, true), tableBare = before.name;
    auto alter = [&](const std::string& what) { st.push_back("ALTER TABLE " + table + " " + what); };
    if (after.name != before.name) {
        st.push_back("EXEC sp_rename " + Lit(table, d) + ", " + Lit(Bare(after.name), d) + ", N'OBJECT'");
        table = TableName(after.schema, Bare(after.name), d, true);
        tableBare = Bare(after.name);
    }
    for (const ForeignKey* f : fkGone) alter("DROP CONSTRAINT " + Q(f->original, d));
    for (const Check* c : checkGone) alter("DROP CONSTRAINT " + Q(c->original, d));
    for (const Index* i : indexGone)
        if (i->constraint)
            alter("DROP CONSTRAINT " + Q(i->original, d));
        else
            st.push_back(DropIndexSql(before, i->original, d, table));
    if (keyChanged && !KeyIdentity(before, false).empty())
        st.push_back("DECLARE @pk sysname = (SELECT name FROM sys.key_constraints WHERE type = 'PK' AND parent_object_id = OBJECT_ID(" +
                     Lit(table, d) + "));\nDECLARE @sql nvarchar(max) = N'ALTER TABLE ' + " + Lit(table, d) +
                     " + N' DROP CONSTRAINT ' + QUOTENAME(@pk);\nIF @pk IS NOT NULL EXEC (@sql);");
    for (const Column* c : dropped) {
        if (!Trim(c->defaultValue).empty()) st.push_back(SqlServerDefaultBatch(table, c->name, "", "", tableBare));
        alter("DROP COLUMN " + Q(c->name, d));
    }
    bool addedBeforeOld = false;
    for (size_t k = 0; k < after.columns.size(); ++k) {
        const Column& c = after.columns[k];
        const Column* b = c.original.empty() ? nullptr : Find(before, c.original);
        if (!b) {
            alter("ADD " + ColumnDefinition(c, d));
            for (size_t j = k + 1; j < after.columns.size(); ++j) addedBeforeOld = addedBeforeOld || !after.columns[j].original.empty();
            if (!c.comment.empty()) st.push_back(SqlServerCommentSql(after.schema, tableBare, Bare(c.name), c.comment));
            continue;
        }
        std::string column = b->name;
        if (c.name != b->name) {
            st.push_back("EXEC sp_rename " + Lit(table + "." + Q(b->name, d), d) + ", " + Lit(Bare(c.name), d) + ", N'COLUMN'");
            column = Bare(c.name);
        }
        // ALTER COLUMN restates the type and the nullability, always both.
        const bool shape = c.type != b->type || c.nullable != b->nullable;
        const std::string def = Trim(c.defaultValue), was = Trim(b->defaultValue);
        const std::string alterColumn =
            shape ? "ALTER TABLE " + table + " ALTER COLUMN " + Q(column, d) + " " + Trim(c.type) + (c.nullable ? " NULL" : " NOT NULL") : "";
        if (def != was || (shape && !was.empty()))
            st.push_back(SqlServerDefaultBatch(table, column, alterColumn, def, tableBare));  // the default is in the way of ALTER COLUMN
        else if (shape)
            st.push_back(alterColumn);
        if (c.comment != b->comment) st.push_back(SqlServerCommentSql(after.schema, tableBare, column, c.comment));
    }
    if (keyChanged && !KeyIdentity(after, true).empty())
        alter("ADD CONSTRAINT " + (after.keyName.empty() ? Name("PK_" + tableBare, d) : Q(after.keyName, d)) + " PRIMARY KEY (" + KeyList(after, d) + ")");
    for (const Index* i : indexMade)
        if (i->constraint)
            alter("ADD CONSTRAINT " + IndexName(after, *i, d) + " UNIQUE (" + NameList(i->columns, d, &after) + ")");
        else
            st.push_back(CreateIndexSql(after, *i, d, true));
    for (const Check* c : checkMade) alter("ADD " + CheckSql(*c, d));
    for (const ForeignKey* f : fkMade) alter("ADD " + ForeignKeySql(*f, after, d));
    if (after.comment != before.comment) st.push_back(SqlServerCommentSql(after.schema, tableBare, "", after.comment));
    if (addedBeforeOld)
        s.notes.push_back("SQL Server adds new columns at the end of the table; the order shown here is not kept. Only a new table puts them in between.");
    if (st.empty()) s.error = "Nothing has changed.";
    return s;
}

}  // namespace

Script Create(const Table& t, Dialect d) {    Script s;
    s.error = Validate(t, d);
    if (!s.error.empty()) return s;
    s.statements.push_back(CreateTableSql(t, d, false));
    for (const auto& i : t.indexes)
        if (!i.constraint) s.statements.push_back(CreateIndexSql(t, i, d, false));
    if (d == Dialect::Oracle) {
        const std::string table = TableName(t.schema, t.name, d, false);
        if (!t.comment.empty()) s.statements.push_back("COMMENT ON TABLE " + table + " IS " + Lit(t.comment, d));
        for (const auto& c : t.columns)
            if (!c.comment.empty()) s.statements.push_back("COMMENT ON COLUMN " + table + "." + ColumnName(c, d) + " IS " + Lit(c.comment, d));
    }
    if (d == Dialect::SqlServer) {  // issue #119: comments are extended properties
        if (!t.comment.empty()) s.statements.push_back(SqlServerCommentSql(t.schema, Bare(t.name), "", t.comment));
        for (const auto& c : t.columns)
            if (!c.comment.empty()) s.statements.push_back(SqlServerCommentSql(t.schema, Bare(t.name), Bare(c.name), c.comment));
    }
    return s;
}

Script Alter(const Table& before, const Table& after, Dialect d) {
    Script s;
    s.error = Validate(after, d);
    if (!s.error.empty()) return s;
    for (const auto& c : after.columns)
        if (const Column* b = c.original.empty() ? nullptr : Find(before, c.original))
            if ((ColumnChanged(c, *b) || c.name != b->name) && d != Dialect::Sqlite &&
                (Upper(b->extra).find("GENERATED") != std::string::npos || (d == Dialect::SqlServer && Trim(b->extra).rfind("AS ", 0) == 0))) {
                s.error = "Column " + b->name + " is generated (computed); change it with SQL in the editor.";
                return s;
            }

    std::vector<const Index*> indexGone, indexMade;
    std::vector<const ForeignKey*> fkGone, fkMade;
    std::vector<const Check*> checkGone, checkMade;
    Diff(before.indexes, after.indexes, indexGone, indexMade);
    Diff(before.foreignKeys, after.foreignKeys, fkGone, fkMade);
    Diff(before.checks, after.checks, checkGone, checkMade);
    const bool keyChanged = KeyIdentity(before, false) != KeyIdentity(after, true);
    std::vector<const Column*> dropped;
    for (const auto& b : before.columns) {
        bool kept = false;
        for (const auto& a : after.columns) kept = kept || a.original == b.name;
        if (!kept) dropped.push_back(&b);
    }

    if (d == Dialect::Sqlite) {
        // What SQLite can do in place; anything else rebuilds.
        bool rebuild = keyChanged || !fkGone.empty() || !fkMade.empty() || !checkGone.empty() || !checkMade.empty();
        for (const Index* i : indexGone) rebuild = rebuild || i->constraint;
        for (const Index* i : indexMade) rebuild = rebuild || i->constraint;
        size_t lastKept = 0;
        bool seenNew = false;
        std::vector<std::string> keptOrder;
        for (size_t k = 0; k < after.columns.size(); ++k) {
            const Column& c = after.columns[k];
            const Column* b = c.original.empty() ? nullptr : Find(before, c.original);
            if (b) {
                if (ColumnChanged(c, *b)) rebuild = true;
                if (seenNew) rebuild = true;  // a new column before an old one: only a rebuild puts it there
                keptOrder.push_back(b->name);
                lastKept = k;
            } else {
                seenNew = true;  // ADD COLUMN takes neither a key, NOT NULL without a default, nor a default that is not a constant
                const std::string def = Trim(c.defaultValue);
                if (c.key || (!c.nullable && def.empty()) || (!def.empty() && (!IsConstant(def) || Upper(def).rfind("CURRENT_", 0) == 0 || def.front() == '(')))
                    rebuild = true;
            }
        }
        (void)lastKept;
        std::vector<std::string> beforeOrder;
        for (const auto& b : before.columns)
            if (std::find(keptOrder.begin(), keptOrder.end(), b.name) != keptOrder.end()) beforeOrder.push_back(b.name);
        if (beforeOrder != keptOrder) rebuild = true;  // columns moved
        for (const Column* c : dropped) {
            // DROP COLUMN refuses a column a key, an index, a foreign key or a check uses.
            if (c->key) rebuild = true;
            for (const auto& i : before.indexes) rebuild = rebuild || Mentions(i.columns, c->name);
            for (const auto& f : before.foreignKeys) rebuild = rebuild || Mentions(f.columns, c->name);
            for (const auto& k : before.checks) rebuild = rebuild || Mentions(k.expression, c->name);
        }
        if (rebuild) return SqliteRebuild(before, after);

        std::string table = TableName(before.schema, before.name, d, true);
        if (after.name != before.name) {
            s.statements.push_back("ALTER TABLE " + table + " RENAME TO " + Name(after.name, d));
            table = TableName(after.schema, after.name, d, false);
        }
        for (const Index* i : indexGone) s.statements.push_back(DropIndexSql(before, i->original, d, table));
        for (const Column* c : dropped) s.statements.push_back("ALTER TABLE " + table + " DROP COLUMN " + Q(c->name, d));
        for (const auto& c : after.columns) {
            if (c.original.empty()) continue;
            if (c.name != c.original) s.statements.push_back("ALTER TABLE " + table + " RENAME COLUMN " + Q(c.original, d) + " TO " + Name(c.name, d));
        }
        for (const auto& c : after.columns)
            if (c.original.empty()) s.statements.push_back("ALTER TABLE " + table + " ADD COLUMN " + ColumnDefinition(c, d));
        for (const Index* i : indexMade) s.statements.push_back(CreateIndexSql(after, *i, d, after.name == before.name));
        if (s.statements.empty()) s.error = "Nothing has changed.";
        return s;
    }

    if (d == Dialect::SqlServer)
        return SqlServerAlter(before, after, indexGone, indexMade, fkGone, fkMade, checkGone, checkMade, keyChanged, dropped);

    // MySQL and Oracle: ALTER TABLE, a change at a time, in an order that never refers to what
    // is not there yet - constraints and indexes off, the key off, columns, the key on, the rest on.
    std::string table = TableName(before.schema, before.name, d, true);
    auto alter = [&](const std::string& what) { s.statements.push_back("ALTER TABLE " + table + " " + what); };
    if (after.name != before.name) {
        if (d == Dialect::MySql)
            s.statements.push_back("RENAME TABLE " + table + " TO " + TableName(after.schema, after.name, d, false));
        else
            alter("RENAME TO " + Name(after.name, d));
        table = TableName(after.schema, after.name, d, false);
    }
    for (const ForeignKey* f : fkGone)
        alter(d == Dialect::MySql ? "DROP FOREIGN KEY " + Q(f->original, d) : "DROP CONSTRAINT " + Q(f->original, d));
    for (const Check* c : checkGone) alter("DROP CONSTRAINT " + Q(c->original, d));
    for (const Index* i : indexGone) s.statements.push_back(DropIndexSql(before, i->original, d, table));
    if (keyChanged && !KeyIdentity(before, false).empty()) alter("DROP PRIMARY KEY");
    for (const Column* c : dropped) alter("DROP COLUMN " + Q(c->name, d));
    for (size_t k = 0; k < after.columns.size(); ++k) {
        const Column& c = after.columns[k];
        const Column* b = c.original.empty() ? nullptr : Find(before, c.original);
        if (!b) {
            if (d == Dialect::MySql) {
                std::string where;
                if (k + 1 < after.columns.size()) where = k == 0 ? " FIRST" : " AFTER " + ColumnName(after.columns[k - 1], d);
                alter("ADD COLUMN " + ColumnDefinition(c, d) + where);
            } else {
                alter("ADD (" + ColumnDefinition(c, d) + ")");
                if (!c.comment.empty()) s.statements.push_back("COMMENT ON COLUMN " + table + "." + ColumnName(c, d) + " IS " + Lit(c.comment, d));
            }
            continue;
        }
        const bool renamed = c.name != b->name, changed = ColumnChanged(c, *b);
        if (d == Dialect::MySql) {
            if (renamed && !changed)
                alter("RENAME COLUMN " + Q(b->name, d) + " TO " + Name(c.name, d));
            else if (renamed)
                alter("CHANGE COLUMN " + Q(b->name, d) + " " + ColumnDefinition(c, d));
            else if (changed)
                alter("MODIFY COLUMN " + ColumnDefinition(c, d));
            continue;
        }
        // Oracle: MODIFY names only what changed - restating NOT NULL on a NOT NULL column is
        // ORA-01442, and NULL on a nullable one ORA-01451.
        if (renamed) alter("RENAME COLUMN " + Q(b->name, d) + " TO " + Name(c.name, d));
        std::string mod;
        if (c.type != b->type) mod += " " + Trim(c.type);
        if (Trim(c.defaultValue) != Trim(b->defaultValue)) mod += " DEFAULT " + (Trim(c.defaultValue).empty() ? std::string("NULL") : Trim(c.defaultValue));
        if (c.nullable != b->nullable) mod += c.nullable ? " NULL" : " NOT NULL";
        if (!mod.empty()) alter("MODIFY (" + ColumnName(c, d) + mod + ")");
        if (c.comment != b->comment) s.statements.push_back("COMMENT ON COLUMN " + table + "." + ColumnName(c, d) + " IS " + Lit(c.comment, d));
    }
    if (keyChanged && !KeyIdentity(after, true).empty())
        alter("ADD " + (d == Dialect::Oracle && !after.keyName.empty() ? "CONSTRAINT " + Q(after.keyName, d) + " " : std::string()) + "PRIMARY KEY (" +
              KeyList(after, d) + ")");
    for (const Index* i : indexMade) s.statements.push_back(CreateIndexSql(after, *i, d, after.name == before.name));
    for (const Check* c : checkMade) alter("ADD " + CheckSql(*c, d));
    for (const ForeignKey* f : fkMade) alter("ADD " + ForeignKeySql(*f, after, d));
    if (after.comment != before.comment) {
        if (d == Dialect::MySql)
            alter("COMMENT = " + Lit(after.comment, d));
        else
            s.statements.push_back("COMMENT ON TABLE " + table + " IS " + Lit(after.comment, d));
    }
    if (s.statements.empty()) s.error = "Nothing has changed.";
    return s;
}

// ---- From the catalog -----------------------------------------------------------------------

std::string DefaultFromCatalog(const ColumnInfo& c, Dialect d) {
    if (c.defaultIsNull) return {};
    std::string v = Trim(c.defaultValue);
    if (Upper(v) == "NULL") return {};
    if (d != Dialect::MySql) return v;  // SQLite's dflt_value and Oracle's DATA_DEFAULT are SQL already
    // MySQL 8 gives the value bare ('abc' as abc), an expression bare with DEFAULT_GENERATED in
    // EXTRA; MariaDB gives SQL ('abc' quoted, current_timestamp()).
    const std::string extra = Upper(c.extra);
    const std::string u = Upper(v);
    if (!v.empty() && v.front() == '\'') return v;
    if (u.rfind("CURRENT_TIMESTAMP", 0) == 0 || u.rfind("NOW(", 0) == 0 || u.rfind("CURRENT_DATE", 0) == 0 || u.rfind("LOCALTIME", 0) == 0)
        return v;
    if (extra.find("DEFAULT_GENERATED") != std::string::npos) return "(" + v + ")";
    const std::string type = Upper(c.type);
    const bool numeric = type.find("INT") != std::string::npos || type.find("DEC") != std::string::npos || type.find("NUM") != std::string::npos ||
                         type.find("FLOAT") != std::string::npos || type.find("DOUBLE") != std::string::npos || type.find("BIT") != std::string::npos;
    if (numeric && IsConstant(v)) return v;
    return Lit(v, d);
}

Table FromCatalog(const ObjectInfo& object, const std::vector<ColumnInfo>& columns, const std::vector<IndexInfo>& indexes, Dialect d) {
    Table t;
    t.schema = object.schema;
    t.name = object.name;
    for (const auto& ci : columns) {
        Column c;
        c.name = c.original = ci.name;
        c.type = ci.type;
        c.nullable = ci.nullable;
        c.key = ci.key == "PRI";
        c.defaultValue = DefaultFromCatalog(ci, d);
        c.comment = ci.comment;
        c.extra = ci.extra;
        t.columns.push_back(std::move(c));
    }
    for (const auto& ii : indexes) {
        if (ii.primary) {
            if (d == Dialect::Oracle || d == Dialect::SqlServer) t.keyName = ii.name;  // re-made under it
            continue;
        }
        Index i;
        i.name = i.original = ii.name;
        i.columns = ii.columns;
        i.unique = ii.unique;
        i.constraint = (d == Dialect::Sqlite && ii.name.rfind("sqlite_autoindex_", 0) == 0) ||
                       (d == Dialect::SqlServer && ii.type.find("UNIQUE CONSTRAINT") != std::string::npos);
        t.indexes.push_back(std::move(i));
    }
    return t;
}

std::string ForeignKeysQuery(const std::string& schema, const std::string& table, Dialect d) {
    switch (d) {
        case Dialect::MySql:
            return "SELECT k.CONSTRAINT_NAME, GROUP_CONCAT(k.COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ', '),"
                   " k.REFERENCED_TABLE_SCHEMA, k.REFERENCED_TABLE_NAME,"
                   " GROUP_CONCAT(k.REFERENCED_COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ', '), r.DELETE_RULE"
                   " FROM information_schema.KEY_COLUMN_USAGE k"
                   " JOIN information_schema.REFERENTIAL_CONSTRAINTS r"
                   "  ON r.CONSTRAINT_SCHEMA = k.CONSTRAINT_SCHEMA AND r.CONSTRAINT_NAME = k.CONSTRAINT_NAME AND r.TABLE_NAME = k.TABLE_NAME"
                   " WHERE k.TABLE_SCHEMA = " + Lit(schema, d) + " AND k.TABLE_NAME = " + Lit(table, d) +
                   " AND k.REFERENCED_TABLE_NAME IS NOT NULL"
                   " GROUP BY k.CONSTRAINT_NAME, k.REFERENCED_TABLE_SCHEMA, k.REFERENCED_TABLE_NAME, r.DELETE_RULE"
                   " ORDER BY k.CONSTRAINT_NAME";
        case Dialect::Oracle:
            return "SELECT c.constraint_name,"
                   " (SELECT LISTAGG(cc.column_name, ', ') WITHIN GROUP (ORDER BY cc.position) FROM all_cons_columns cc"
                   "   WHERE cc.owner = c.owner AND cc.constraint_name = c.constraint_name),"
                   " r.owner, r.table_name,"
                   " (SELECT LISTAGG(rc.column_name, ', ') WITHIN GROUP (ORDER BY rc.position) FROM all_cons_columns rc"
                   "   WHERE rc.owner = r.owner AND rc.constraint_name = r.constraint_name),"
                   " c.delete_rule"
                   " FROM all_constraints c JOIN all_constraints r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name"
                   " WHERE c.owner = " + Lit(schema, d) + " AND c.table_name = " + Lit(table, d) + " AND c.constraint_type = 'R'"
                   " ORDER BY c.constraint_name";
        case Dialect::SqlServer: {
            // Issue #118: the same six columns from sys.foreign_keys. The column lists are built
            // with FOR XML PATH rather than STRING_AGG, which needs 2017; delete_referential_
            // action_desc is NO_ACTION/CASCADE/SET_NULL/SET_DEFAULT, spelt here with spaces.
            const std::string id = "OBJECT_ID(" + Lit(Q(schema, d) + "." + Q(table, d), d) + ")";
            auto list = [](const char* side) {
                return std::string("STUFF((SELECT ', ' + c.name FROM sys.foreign_key_columns fc JOIN sys.columns c"
                                   " ON c.object_id = fc.") + side + "_object_id AND c.column_id = fc." + side +
                       "_column_id WHERE fc.constraint_object_id = fk.object_id ORDER BY fc.constraint_column_id"
                       " FOR XML PATH(''), TYPE).value('.', 'nvarchar(max)'), 1, 2, '')";
            };
            return "SELECT fk.name, " + list("parent") + ", SCHEMA_NAME(rt.schema_id), rt.name, " + list("referenced") +
                   ", REPLACE(fk.delete_referential_action_desc, '_', ' ')"
                   " FROM sys.foreign_keys fk JOIN sys.tables rt ON rt.object_id = fk.referenced_object_id"
                   " WHERE fk.parent_object_id = " + id + " ORDER BY fk.name";
        }
        default:
            return "SELECT id, \"from\", \"table\", \"to\", on_delete FROM pragma_foreign_key_list(" + Lit(table, d) + ", " +
                   Lit(schema.empty() ? "main" : schema, d) + ") ORDER BY id, seq";
    }
}

std::string ChecksQuery(const std::string& schema, const std::string& table, Dialect d) {
    switch (d) {
        case Dialect::MySql:  // MySQL 8.0.16 and MariaDB 10.2 on; an older server fails it, and has no checks
            return "SELECT cc.CONSTRAINT_NAME, cc.CHECK_CLAUSE FROM information_schema.CHECK_CONSTRAINTS cc"
                   " JOIN information_schema.TABLE_CONSTRAINTS tc"
                   "  ON tc.CONSTRAINT_SCHEMA = cc.CONSTRAINT_SCHEMA AND tc.CONSTRAINT_NAME = cc.CONSTRAINT_NAME"
                   " WHERE tc.TABLE_SCHEMA = " + Lit(schema, d) + " AND tc.TABLE_NAME = " + Lit(table, d) +
                   " AND tc.CONSTRAINT_TYPE = 'CHECK' ORDER BY cc.CONSTRAINT_NAME";
        case Dialect::Oracle:
            // NOT NULL is a check constraint too, written "COL" IS NOT NULL: the column's
            // nullable says that already. SEARCH_CONDITION_VC: 12.2 on (the LONG one cannot be
            // filtered).
            return "SELECT constraint_name, search_condition_vc FROM all_constraints"
                   " WHERE owner = " + Lit(schema, d) + " AND table_name = " + Lit(table, d) + " AND constraint_type = 'C'"
                   " AND NOT REGEXP_LIKE(search_condition_vc, '^\\s*\"[^\"]+\"\\s+IS\\s+NOT\\s+NULL\\s*$')"
                   " ORDER BY constraint_name";
        case Dialect::SqlServer:  // issue #118: ([credit_limit]>=(0)) - ReadChecks drops the outer brackets
            return "SELECT name, definition FROM sys.check_constraints WHERE parent_object_id = OBJECT_ID(" +
                   Lit(Q(schema, d) + "." + Q(table, d), d) + ") ORDER BY name";
        default: return {};  // SQLite: from the CREATE TABLE (SqliteExtrasQuery)
    }
}

// Issue #127: TableColumns has each column's comment but nothing has the table's, so the
// designer opened with an empty box. An existing comment could not be seen, and saving
// anything else left it alone, so it could be replaced but never removed. Schema compare had
// the same blind spot: both sides were always empty, so it never reported a difference.
std::string TableCommentQuery(const std::string& schema, const std::string& table, Dialect d) {
    switch (d) {
        case Dialect::MySql:
            return "SELECT TABLE_COMMENT FROM information_schema.TABLES WHERE TABLE_SCHEMA = " + Lit(schema, d) +
                   " AND TABLE_NAME = " + Lit(table, d);
        case Dialect::Oracle:
            return "SELECT comments FROM all_tab_comments WHERE owner = " + Lit(schema, d) + " AND table_name = " + Lit(table, d);
        case Dialect::SqlServer:  // the MS_Description SqlServerCommentSql writes; a sql_variant, so cast
            return "SELECT CAST(value AS nvarchar(max)) FROM sys.fn_listextendedproperty(N'MS_Description', N'SCHEMA', " +
                   Lit(schema.empty() ? "dbo" : schema, d) + ", N'TABLE', " + Lit(table, d) + ", NULL, NULL)";
        default: return {};  // SQLite keeps no comments
    }
}

void ReadTableComment(Table& t, const std::vector<Row>& rows) {
    t.comment = rows.empty() || rows[0].empty() || rows[0][0].null ? std::string() : rows[0][0].text;
}

std::string SqliteExtrasQuery(const std::string& schema, const std::string& table) {
    const Dialect d = Dialect::Sqlite;
    return "SELECT type, sql FROM " + Q(schema.empty() ? "main" : schema, d) + ".sqlite_master WHERE (type = 'table' AND name = " + Lit(table, d) +
           ") OR (type = 'trigger' AND tbl_name = " + Lit(table, d) + " AND sql IS NOT NULL)";
}

void ReadForeignKeys(Table& t, const std::vector<Row>& rows, Dialect d) {
    auto rule = [](std::string r) {
        r = Upper(Trim(r));
        return r == "NO ACTION" || r == "RESTRICT" || r.empty() ? std::string() : r;
    };
    t.foreignKeys.clear();
    if (d == Dialect::Sqlite) {
        // One row a column; SQLite keeps no names for them.
        std::map<std::string, ForeignKey> byId;
        std::vector<std::string> order;
        for (const auto& r : rows) {
            if (r.size() < 5) continue;
            const std::string id = r[0].text;
            if (!byId.count(id)) order.push_back(id);
            ForeignKey& f = byId[id];
            f.original = "#" + id;
            f.columns += (f.columns.empty() ? "" : ", ") + r[1].text;
            f.refTable = r[2].text;
            f.refColumns += (f.refColumns.empty() ? "" : ", ") + (r[3].null ? std::string() : r[3].text);
            f.onDelete = rule(r[4].text);
        }
        for (const auto& id : order) t.foreignKeys.push_back(byId[id]);
        return;
    }
    for (const auto& r : rows) {
        if (r.size() < 6) continue;
        ForeignKey f;
        f.name = f.original = r[0].text;
        f.columns = r[1].text;
        f.refTable = r[2].text == t.schema ? r[3].text : r[2].text + "." + r[3].text;
        f.refColumns = r[4].text;
        f.onDelete = rule(r[5].text);
        t.foreignKeys.push_back(std::move(f));
    }
}

void ReadChecks(Table& t, const std::vector<Row>& rows, Dialect) {
    t.checks.clear();
    for (const auto& r : rows) {
        if (r.size() < 2) continue;
        Check c;
        c.name = c.original = r[0].text;
        c.expression = Trim(r[1].text);
        // MySQL gives it in brackets of its own: (`price` > 0).
        if (c.expression.size() >= 2 && c.expression.front() == '(' && c.expression.back() == ')') {
            int depth = 0;
            bool wraps = true;
            for (size_t i = 0; i < c.expression.size(); ++i) {
                if (c.expression[i] == '(') ++depth;
                else if (c.expression[i] == ')' && --depth == 0 && i + 1 < c.expression.size()) wraps = false;
            }
            if (wraps) c.expression = Trim(std::string_view(c.expression).substr(1, c.expression.size() - 2));
        }
        c.loaded = true;
        t.checks.push_back(std::move(c));
    }
}

void ReadSqliteExtras(Table& t, const std::vector<Row>& rows) {
    t.triggers.clear();
    for (const auto& r : rows) {
        if (r.size() < 2 || r[1].null) continue;
        if (r[0].text == "table") {
            t.checks = SqliteChecks(r[1].text);
            t.options = SqliteOptions(r[1].text);
            t.unsupported = SqliteUnsupported(r[1].text);
        } else if (r[0].text == "trigger") {
            t.triggers.push_back(r[1].text);
        }
    }
}

// ---- Reading a SQLite CREATE TABLE ----------------------------------------------------------

namespace {

// The CREATE's text with quoted strings and names blanked (same length), so a search for a
// keyword never finds one inside a string, a name or a comment.
std::string Blanked(std::string_view sql) {
    std::string out(sql);
    for (size_t i = 0; i < out.size(); ++i) {
        const char c = out[i];
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            const char close = c == '[' ? ']' : c;
            size_t j = i + 1;
            while (j < out.size() && out[j] != close) out[j++] = ' ';
            i = j;
        } else if (c == '-' && i + 1 < out.size() && out[i + 1] == '-') {
            while (i < out.size() && out[i] != '\n') out[i++] = ' ';
        } else if (c == '/' && i + 1 < out.size() && out[i + 1] == '*') {
            const size_t e = out.find("*/", i + 2);
            const size_t stop = e == std::string::npos ? out.size() : e + 2;
            for (; i < stop; ++i) out[i] = ' ';
        }
    }
    return Upper(out);
}

bool WordAt(const std::string& u, size_t at, std::string_view word) {
    if (u.compare(at, word.size(), word) != 0) return false;
    const bool startOk = at == 0 || !(std::isalnum(static_cast<unsigned char>(u[at - 1])) || u[at - 1] == '_');
    const size_t e = at + word.size();
    return startOk && (e >= u.size() || !(std::isalnum(static_cast<unsigned char>(u[e])) || u[e] == '_'));
}

size_t ListEnd(const std::string& u) {  // the bracket that closes the column list
    const size_t open = u.find('(');
    if (open == std::string::npos) return std::string::npos;
    int depth = 0;
    for (size_t i = open; i < u.size(); ++i) {
        if (u[i] == '(') ++depth;
        else if (u[i] == ')' && --depth == 0) return i;
    }
    return std::string::npos;
}

}  // namespace

std::vector<Check> SqliteChecks(std::string_view sql) {
    std::vector<Check> out;
    const std::string u = Blanked(sql);
    const size_t end = ListEnd(u);
    for (size_t at = u.find("CHECK"); at != std::string::npos && at < end; at = u.find("CHECK", at + 5)) {
        if (!WordAt(u, at, "CHECK")) continue;
        size_t open = at + 5;
        while (open < u.size() && std::isspace(static_cast<unsigned char>(u[open]))) ++open;
        if (open >= u.size() || u[open] != '(') continue;
        int depth = 0;
        size_t close = open;
        for (; close < u.size(); ++close) {
            if (u[close] == '(') ++depth;
            else if (u[close] == ')' && --depth == 0) break;
        }
        if (close >= u.size()) break;
        Check c;
        c.expression = Trim(sql.substr(open + 1, close - open - 1));
        // CONSTRAINT name, just before: its name.
        size_t p = at;
        while (p > 0 && std::isspace(static_cast<unsigned char>(u[p - 1]))) --p;
        size_t nameEnd = p;
        if (p > 0 && (u[p - 1] == '"' || u[p - 1] == '`' || u[p - 1] == ']')) {
            // A quoted name: its inside is blanked in u, so back to the opening quote.
            const char open = u[p - 1] == ']' ? '[' : u[p - 1];
            const size_t start = p >= 2 ? u.rfind(open, p - 2) : std::string::npos;
            p = start == std::string::npos ? p : start;
        } else {
            while (p > 0 && !std::isspace(static_cast<unsigned char>(u[p - 1])) && u[p - 1] != ',' && u[p - 1] != '(') --p;
        }
        size_t q = p;
        while (q > 0 && std::isspace(static_cast<unsigned char>(u[q - 1]))) --q;
        if (q >= 10 && WordAt(u, q - 10, "CONSTRAINT")) {
            std::string name = Trim(sql.substr(p, nameEnd - p));
            if (Quoted(name)) name = name.substr(1, name.size() - 2);
            c.name = name;
        }
        c.original = c.name.empty() ? c.expression : c.name;
        c.loaded = true;
        out.push_back(std::move(c));
        at = close;
    }
    return out;
}

std::string SqliteUnsupported(std::string_view sql) {
    const std::string u = Blanked(sql);
    const size_t end = ListEnd(u);
    std::vector<std::string> found;
    auto has = [&](std::string_view w) {
        for (size_t at = u.find(w); at != std::string::npos && at < end; at = u.find(w, at + 1))
            if (WordAt(u, at, w)) return true;
        return false;
    };
    if (has("AUTOINCREMENT")) found.push_back("AUTOINCREMENT");
    if (has("GENERATED") || has("AS")) found.push_back("a generated column");
    if (has("COLLATE")) found.push_back("a COLLATE");
    if (has("CONFLICT")) found.push_back("an ON CONFLICT clause");
    if (has("DEFERRABLE")) found.push_back("a DEFERRABLE foreign key");
    if (has("UPDATE")) found.push_back("a foreign key ON UPDATE");  // the designer keeps ON DELETE only
    std::string out;
    for (size_t k = 0; k < found.size(); ++k) out += (k ? (k + 1 == found.size() ? " and " : ", ") : "") + found[k];
    return out;
}

std::string SqliteOptions(std::string_view sql) {
    const std::string u = Blanked(sql);
    const size_t end = ListEnd(u);
    if (end == std::string::npos) return {};
    std::string rest = Trim(sql.substr(end + 1));
    while (!rest.empty() && rest.back() == ';') rest.pop_back();
    return Trim(rest);
}

}  // namespace sqc::design
