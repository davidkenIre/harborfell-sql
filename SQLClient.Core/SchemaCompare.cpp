#include "SchemaCompare.h"

#include <algorithm>
#include <cctype>

#include "Code.h"
#include "Sql.h"
#include "Text.h"

namespace sqc::compare {

namespace {

std::string Upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool Same(const std::string& a, const std::string& b) { return Upper(a) == Upper(b); }

std::vector<std::string> Lines(const std::string& s) {  // without the line ends
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find('\n', start);
        if (end == std::string::npos) end = s.size();
        out.push_back(s.substr(start, end - start));
        start = end + 1;
    }
    return out;
}

// For matching conditions and lists: no case, no spacing, no identifier quotes.
std::string Squeeze(const std::string& s) {
    std::string out;
    for (char c : s)
        // [brackets]: SQL Server's quotes (issue #120) - its catalog writes ([qty]>=(0)).
        if (!std::isspace(static_cast<unsigned char>(c)) && c != '"' && c != '`' && c != '[' && c != ']')
            out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    // A condition in brackets of its own is the same condition.
    while (out.size() >= 2 && out.front() == '(' && out.back() == ')') {
        int depth = 0;
        bool wraps = true;
        for (size_t i = 0; i < out.size(); ++i) {
            if (out[i] == '(') ++depth;
            else if (out[i] == ')' && --depth == 0 && i + 1 < out.size()) wraps = false;
        }
        if (!wraps) break;
        out = out.substr(1, out.size() - 2);
    }
    return out;
}

std::string RefTable(const std::string& ref, const std::string& ownSchema) {  // without its own schema
    const size_t dot = ref.find('.');
    if (dot != std::string::npos && Same(ref.substr(0, dot), ownSchema)) return Upper(ref.substr(dot + 1));
    return Upper(ref);
}

// Issue #120: on SQL Server each statement is a batch of its own, ended by GO. The designer's
// default and key changes DECLARE @df / @pk; two of them in one batch would be "The variable
// name has already been declared" - and the editor runs a DECLARE batch whole, up to its GO.
std::string Join(const std::vector<std::string>& statements, Dialect d) {
    std::string out;
    for (const auto& s : statements) out += s + (d == Dialect::SqlServer ? ";\nGO\n" : ";\n");
    return out;
}

std::string Ddl(design::Table t, const std::string& schema, Dialect d) {
    t.schema = schema;
    for (auto& c : t.columns) c.original.clear();  // written as a new table: names as designed
    return Join(design::Create(t, d).statements, d);
}

const design::Table* FindTable(const std::vector<design::Table>& tables, const std::string& name) {
    for (const auto& t : tables)
        if (Same(t.name, name)) return &t;
    return nullptr;
}

std::string Describe(const design::Column& c) {
    std::string s = c.type + (c.nullable ? "" : " NOT NULL");
    if (!c.defaultValue.empty()) s += " DEFAULT " + c.defaultValue;
    return s;
}

}  // namespace

// Unqualified, and so are its references to tables of its own schema: DEV.CUSTOMERS in DEV's
// file would differ from LIVE.CUSTOMERS in LIVE's for no reason anybody cares about.
std::string TableFile(design::Table table, Dialect d) {
    for (auto& f : table.foreignKeys) {
        const size_t dot = f.refTable.find('.');
        if (dot != std::string::npos && Same(f.refTable.substr(0, dot), table.schema)) f.refTable = f.refTable.substr(dot + 1);
    }
    return Ddl(std::move(table), "", d);
}

std::vector<Entry> CompareWithFiles(const std::vector<design::Table>& tables, const std::map<std::string, std::string>& files, Dialect d) {
    std::vector<Entry> out;
    std::vector<bool> matched(files.size());
    auto fileLines = [](const std::string& text) {
        std::string s;
        s.reserve(text.size());
        size_t i = text.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0;  // a BOM
        for (; i < text.size(); ++i)
            if (text[i] != '\r') s += text[i];
        return s;
    };
    for (const auto& t : tables) {
        Entry e;
        e.name = t.name;
        e.sourceDdl = TableFile(t, d);
        size_t k = 0;
        auto it = files.begin();
        for (; it != files.end(); ++it, ++k)
            if (Same(it->first, t.name)) break;
        if (it == files.end()) {
            e.status = Status::OnlySource;
            e.differences.push_back("Not in the git folder: export the schema to add its file.");
        } else {
            matched[k] = true;
            e.targetDdl = fileLines(it->second);
            if (code::SameFileText(e.sourceDdl, e.targetDdl)) {
                e.status = Status::Same;
            } else {
                e.status = Status::Differs;
                const auto a = Lines(e.sourceDdl), b = Lines(e.targetDdl);
                size_t changed = 0;
                for (const auto& [x, y] : DiffLines(a, b))
                    if (x < 0 || y < 0) ++changed;
                e.differences.push_back("Differs from its file in the git folder: " + std::to_string(changed) +
                                        (changed == 1 ? " line" : " lines") + " not in both.");
            }
        }
        out.push_back(std::move(e));
    }
    size_t k = 0;
    for (auto it = files.begin(); it != files.end(); ++it, ++k) {
        if (matched[k]) continue;
        Entry e;
        e.name = it->first;
        e.status = Status::OnlyTarget;
        e.targetDdl = fileLines(it->second);
        e.differences.push_back("In the git folder, but the schema has no such table.");
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return Upper(a.name) < Upper(b.name); });
    return out;
}

std::string NormaliseType(const std::string& type, Dialect d) {
    std::string t;
    for (char c : type)
        if (!std::isspace(static_cast<unsigned char>(c))) t += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (d == Dialect::MySql) {
        // int(11), bigint(20) unsigned: MySQL 8.0.19 stopped showing the width, which never
        // limited anything. tinyint(1) keeps it: that one means boolean to many tools.
        for (const char* kind : {"BIGINT(", "MEDIUMINT(", "SMALLINT(", "TINYINT(", "INT("}) {
            const size_t at = t.find(kind);
            if (at == std::string::npos) continue;
            if (at > 0 && std::isalpha(static_cast<unsigned char>(t[at - 1]))) continue;
            const size_t open = at + std::string(kind).size() - 1, close = t.find(')', open);
            if (close == std::string::npos) break;
            if (std::string(kind) == "TINYINT(" && t.substr(open, close - open + 1) == "(1)") break;
            t.erase(open, close - open + 1);
            break;
        }
    }
    return t;
}

design::Table Mapped(const design::Table& source, const design::Table& target, Dialect d) {
    design::Table m = target;  // its schema, name, key name and SQLite extras
    m.comment = source.comment;
    m.columns.clear();
    // Columns the target has, in its order (an order change alone is not a change); then the new ones.
    for (const auto& t : target.columns)
        for (const auto& s : source.columns)
            if (Same(s.name, t.name)) {
                design::Column c = s;
                c.name = t.name;  // a difference of case only is no rename
                c.original = t.name;
                if (NormaliseType(s.type, d) == NormaliseType(t.type, d)) c.type = t.type;
                if (Squeeze(s.defaultValue) == Squeeze(t.defaultValue)) c.defaultValue = t.defaultValue;
                m.columns.push_back(std::move(c));
            }
    for (const auto& s : source.columns)
        if (std::none_of(target.columns.begin(), target.columns.end(), [&](const design::Column& t) { return Same(s.name, t.name); })) {
            design::Column c = s;
            c.original.clear();
            m.columns.push_back(std::move(c));
        }
    // Indexes: the same columns and uniqueness are the same index, whatever its name.
    m.indexes.clear();
    std::vector<bool> usedIndex(target.indexes.size());
    for (const auto& s : source.indexes) {
        design::Index i = s;
        i.original.clear();
        for (size_t k = 0; k < target.indexes.size(); ++k)
            if (!usedIndex[k] && Squeeze(target.indexes[k].columns) == Squeeze(s.columns) && target.indexes[k].unique == s.unique &&
                target.indexes[k].constraint == s.constraint) {
                i = target.indexes[k];
                usedIndex[k] = true;
                break;
            }
        if (i.original.empty())  // not found by what it is: by name, as a changed index
            for (size_t k = 0; k < target.indexes.size(); ++k)
                if (!usedIndex[k] && !s.name.empty() && Same(target.indexes[k].name, s.name)) {
                    i.original = target.indexes[k].original;
                    i.name = target.indexes[k].name;
                    usedIndex[k] = true;
                    break;
                }
        m.indexes.push_back(std::move(i));
    }
    m.foreignKeys.clear();
    std::vector<bool> usedFk(target.foreignKeys.size());
    for (const auto& s : source.foreignKeys) {
        design::ForeignKey f = s;
        f.original.clear();
        for (size_t k = 0; k < target.foreignKeys.size(); ++k) {
            const auto& t = target.foreignKeys[k];
            if (!usedFk[k] && Squeeze(t.columns) == Squeeze(s.columns) && RefTable(t.refTable, target.schema) == RefTable(s.refTable, source.schema) &&
                Squeeze(t.refColumns) == Squeeze(s.refColumns) && Upper(t.onDelete) == Upper(s.onDelete)) {
                f = t;
                usedFk[k] = true;
                break;
            }
        }
        if (f.original.empty())
            for (size_t k = 0; k < target.foreignKeys.size(); ++k)
                if (!usedFk[k] && !s.name.empty() && Same(target.foreignKeys[k].name, s.name)) {
                    f.original = target.foreignKeys[k].original;
                    f.name = target.foreignKeys[k].name;
                    usedFk[k] = true;
                    break;
                }
        // A reference into the source's own schema is into the target's own schema.
        const size_t dot = f.refTable.find('.');
        if (f.original.empty() && dot != std::string::npos && Same(f.refTable.substr(0, dot), source.schema)) f.refTable = f.refTable.substr(dot + 1);
        m.foreignKeys.push_back(std::move(f));
    }
    m.checks.clear();
    std::vector<bool> usedCheck(target.checks.size());
    for (const auto& s : source.checks) {
        design::Check c = s;
        c.original.clear();
        for (size_t k = 0; k < target.checks.size(); ++k)
            if (!usedCheck[k] && Squeeze(target.checks[k].expression) == Squeeze(s.expression)) {
                c = target.checks[k];
                usedCheck[k] = true;
                break;
            }
        if (c.original.empty())
            for (size_t k = 0; k < target.checks.size(); ++k)
                if (!usedCheck[k] && !s.name.empty() && Same(target.checks[k].name, s.name)) {
                    c.original = target.checks[k].original;
                    c.name = target.checks[k].name;
                    usedCheck[k] = true;
                    break;
                }
        m.checks.push_back(std::move(c));
    }
    return m;
}

std::vector<Entry> Compare(const std::vector<design::Table>& source, const std::vector<design::Table>& target, const std::string& targetSchema,
                           Dialect d) {
    std::vector<Entry> out;
    for (const auto& s : source) {
        Entry e;
        const design::Table* t = FindTable(target, s.name);
        e.sourceDdl = Ddl(s, targetSchema, d);
        if (!t) {
            e.name = s.name;
            e.status = Status::OnlySource;
            design::Table made = s;
            made.schema = targetSchema;
            for (auto& c : made.columns) c.original.clear();
            for (auto& f : made.foreignKeys) {
                const size_t dot = f.refTable.find('.');
                if (dot != std::string::npos && Same(f.refTable.substr(0, dot), s.schema)) f.refTable = f.refTable.substr(dot + 1);
            }
            e.statements = design::Create(made, d).statements;
            e.differences.push_back("Only in the source.");
            out.push_back(std::move(e));
            continue;
        }
        e.name = t->name;
        e.targetDdl = Ddl(*t, targetSchema, d);
        const design::Table m = Mapped(s, *t, d);
        const design::Script script = design::Alter(*t, m, d);
        if (script.error == "Nothing has changed.") {
            e.status = Status::Same;
            out.push_back(std::move(e));
            continue;
        }
        e.status = Status::Differs;
        e.statements = script.statements;
        e.rebuild = script.rebuild;
        e.error = script.error;
        // In words.
        for (const auto& c : m.columns) {
            const design::Column* b = nullptr;
            for (const auto& x : t->columns)
                if (x.name == c.original) b = &x;
            if (!b)
                e.differences.push_back("Column " + c.name + " only in the source: " + Describe(c) + ".");
            else if (c.type != b->type || c.nullable != b->nullable || c.defaultValue != b->defaultValue)
                e.differences.push_back("Column " + c.name + ": " + Describe(c) + " in the source, " + Describe(*b) + " in the target.");
            else if (c.comment != b->comment)
                e.differences.push_back("Column " + c.name + ": its comment differs.");
        }
        for (const auto& b : t->columns)
            if (std::none_of(m.columns.begin(), m.columns.end(), [&](const design::Column& c) { return c.original == b.name; }))
                e.differences.push_back("Column " + b.name + " only in the target.");
        std::vector<std::string> keyS, keyT;
        for (const auto& c : m.columns)
            if (c.key) keyS.push_back(c.name);
        for (const auto& c : t->columns)
            if (c.key) keyT.push_back(c.name);
        if (keyS != keyT) e.differences.push_back("The primary key differs.");
        auto count = [](auto& parts) { return std::count_if(parts.begin(), parts.end(), [](auto& p) { return p.original.empty(); }); };
        const auto newIndexes = count(m.indexes), newFks = count(m.foreignKeys), newChecks = count(m.checks);
        if (newIndexes || m.indexes.size() != t->indexes.size()) e.differences.push_back("Indexes differ.");
        if (newFks || m.foreignKeys.size() != t->foreignKeys.size()) e.differences.push_back("Foreign keys differ.");
        if (newChecks || m.checks.size() != t->checks.size()) e.differences.push_back("Checks differ.");
        if (m.comment != t->comment) e.differences.push_back("The table's comment differs.");
        if (e.differences.empty()) e.differences.push_back("Its definition differs.");
        out.push_back(std::move(e));
    }
    for (const auto& t : target)
        if (!FindTable(source, t.name)) {
            Entry e;
            e.name = t.name;
            e.status = Status::OnlyTarget;
            e.targetDdl = Ddl(t, targetSchema, d);
            e.differences.push_back("Only in the target. The script leaves it alone.");
            auto q = [&](const std::string& n) { return Narrow(QuoteIdentifier(Widen(n), d)); };
            e.dropSql = "DROP TABLE " + (targetSchema.empty() || (d == Dialect::Sqlite && targetSchema == "main") ? std::string() : q(targetSchema) + ".") +
                        q(t.name);
            out.push_back(std::move(e));
        }
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return Upper(a.name) < Upper(b.name); });
    return out;
}

std::string Script(const std::vector<Entry>& entries, const std::string& sourceLabel, const std::string& targetLabel, Dialect d) {
    size_t differ = 0, onlySource = 0, onlyTarget = 0;
    for (const auto& e : entries) {
        differ += e.status == Status::Differs;
        onlySource += e.status == Status::OnlySource;
        onlyTarget += e.status == Status::OnlyTarget;
    }
    const std::string rule = "-- ";
    std::string s = rule + "Schema compare: makes " + targetLabel + " match " + sourceLabel + ".\n";
    s += rule + "Nothing here has been run. Read it, then run it on " + targetLabel + ".\n";
    s += rule + std::to_string(onlySource) + " table(s) to create, " + std::to_string(differ) + " to change, " + std::to_string(onlyTarget) +
         " only in the target (left alone).\n";
    for (const auto& e : entries) {
        if (e.status == Status::OnlySource) {
            s += "\n" + rule + e.name + ": only in the source - created.\n" + Join(e.statements, d);
        } else if (e.status == Status::Differs) {
            s += "\n" + rule + e.name + ":\n";
            for (const auto& diff : e.differences) s += rule + "  " + diff + "\n";
            if (!e.error.empty()) {
                s += rule + "  Not scripted: " + e.error + "\n";
                continue;
            }
            if (e.rebuild) s += rule + "  SQLite rebuilds the table for this (foreign keys off, commits).\n";
            s += Join(e.statements, d);
        }
    }
    bool first = true;
    for (const auto& e : entries)
        if (e.status == Status::OnlyTarget) {
            if (first) s += "\n" + rule + "Only in the target. Not dropped; to drop one, take away the -- and run it:\n";
            first = false;
            s += rule + e.dropSql + ";\n";
        }
    return s;
}

std::vector<std::pair<int, int>> DiffLines(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    // The longest common subsequence, by table: a DDL is tens of lines, never thousands.
    const size_t n = a.size(), m = b.size();
    std::vector<std::vector<int>> l(n + 1, std::vector<int>(m + 1, 0));
    for (size_t i = n; i-- > 0;)
        for (size_t j = m; j-- > 0;) l[i][j] = a[i] == b[j] ? l[i + 1][j + 1] + 1 : std::max(l[i + 1][j], l[i][j + 1]);
    std::vector<std::pair<int, int>> out;
    size_t i = 0, j = 0;
    while (i < n || j < m) {
        if (i < n && j < m && a[i] == b[j]) {
            out.emplace_back(static_cast<int>(i++), static_cast<int>(j++));
        } else if (j < m && (i == n || l[i][j + 1] >= l[i + 1][j])) {
            out.emplace_back(-1, static_cast<int>(j++));
        } else {
            out.emplace_back(static_cast<int>(i++), -1);
        }
    }
    return out;
}

}  // namespace sqc::compare
