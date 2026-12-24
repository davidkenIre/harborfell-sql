#include "AssistantTools.h"

#include <algorithm>

#include "Text.h"

namespace sqc {

namespace {

using assistant::ToolCall;

std::string Arg(const ToolCall& call, const char* name) { return call.input.Get(name).AsString(); }

std::string Lower(std::string s) {
    for (auto& ch : s) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    return s;
}

std::string Cap(std::string s) {
    if (s.size() <= kToolMaxChars) return s;
    // Cut on a UTF-8 boundary, and say so: Claude should know it saw only part of it.
    size_t cut = kToolMaxChars;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
    s.resize(cut);
    s += "\n[truncated: the result was longer than " + std::to_string(kToolMaxChars) + " characters]";
    return s;
}

std::string CellText(const Cell& cell) {
    if (cell.null) return "NULL";
    std::string t = cell.text;
    for (auto& ch : t)
        if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
    if (t.size() > 200) {
        size_t cut = 200;
        while (cut > 0 && (static_cast<unsigned char>(t[cut]) & 0xC0) == 0x80) --cut;
        t.resize(cut);
        t += "...";
    }
    return t;
}

std::string Qualified(const std::string& schema, const std::string& name) { return schema.empty() ? name : schema + "." + name; }

// Runs f with the engine's read-only mode on, and always turns it off again: the metadata
// connection is shared with the object tree, which must not inherit a read-only transaction.
template <class F>
void ReadOnly(Connection& c, F&& f) {
    const EngineKind kind = c.Kind();
    const bool autocommit = c.Autocommit();
    auto restore = [&] {
        try {
            if (kind == EngineKind::Sqlite) {
                c.Execute("PRAGMA query_only = OFF");
            } else {
                c.Rollback();
                if (kind == EngineKind::Oracle || kind == EngineKind::SqlServer) c.SetAutocommit(autocommit);
            }
        } catch (...) {
        }
    };
    if (kind == EngineKind::Sqlite) {
        c.Execute("PRAGMA query_only = ON");
    } else if (kind == EngineKind::MySql) {
        c.Execute("START TRANSACTION READ ONLY");
    } else if (kind == EngineKind::SqlServer) {
        // SQL Server has no read-only transaction (issue #115). The statements are checked to be
        // reads before they get here; as well, they run in a transaction that is always rolled
        // back - and T-SQL DDL is transactional, so that undoes anything that got past the check.
        c.SetAutocommit(false);
        c.Rollback();
    } else {
        // SET TRANSACTION must open the transaction, and autocommit would commit it straight
        // away (ODPI's commit-on-success), so switch that off for the duration.
        c.SetAutocommit(false);
        c.Rollback();
        c.Execute("SET TRANSACTION READ ONLY");
    }
    try {
        f();
    } catch (...) {
        restore();
        throw;
    }
    restore();
}

// Reads a result into tab-separated text: a header of names and types, then rows.
std::string ReadRows(ExecResult& r, int maxRows, int& rowCount, bool& more) {
    rowCount = 0;
    more = false;
    if (!r.cursor) {
        return r.affectedRows >= 0 ? "No result set (" + std::to_string(r.affectedRows) + " rows affected)." : "No result set.";
    }
    std::string out;
    const auto& cols = r.cursor->Columns();
    Row row;
    // Fetch first: SQLite settles untyped column types from the first row.
    bool has = r.cursor->Fetch(row);
    for (size_t i = 0; i < cols.size(); ++i) {
        if (i) out += '\t';
        out += cols[i].name;
        if (!cols[i].type.empty()) out += " (" + cols[i].type + ")";
    }
    out += '\n';
    while (has) {
        if (rowCount == maxRows) {
            more = true;
            break;
        }
        for (size_t i = 0; i < row.size(); ++i) {
            if (i) out += '\t';
            out += CellText(row[i]);
        }
        out += '\n';
        ++rowCount;
        row = {};
        has = r.cursor->Fetch(row);
    }
    if (more) r.cursor->Abandon();
    r.cursor.reset();
    return out;
}

ToolOutcome Fail(std::string message, std::string summary) { return {std::move(message), std::move(summary), true}; }

ToolOutcome ListSchemas(Connection& c) {
    const auto names = c.Schemas();
    std::string out;
    for (const auto& n : names) out += n + "\n";
    return {Cap(out.empty() ? "No schemas." : out), "Listed " + std::to_string(names.size()) + " schemas", false};
}

ToolOutcome ListObjects(Connection& c, const ToolCall& call) {
    const std::string schema = Arg(call, "schema"), filter = Lower(Arg(call, "name_filter"));
    const auto objects = c.Objects(schema);
    std::string out;
    int n = 0;
    for (const auto& o : objects) {
        if (!filter.empty() && Lower(o.name).find(filter) == std::string::npos) continue;
        if (++n > 500) {
            out += "[more objects not listed: narrow name_filter]\n";
            break;
        }
        out += Narrow(ObjectTypeName(o.type)) + "\t" + o.name;
        if (!o.detail.empty()) out += "\t" + o.detail;
        out += "\n";
    }
    if (n == 0) out = objects.empty() ? "No objects in schema " + schema + " (or no such schema)." : "No objects match.";
    return {Cap(out), "Listed " + std::to_string(std::min(n, 500)) + " objects in `" + schema + "`", false};
}

ToolOutcome DescribeTable(Connection& c, const ToolCall& call) {
    const std::string schema = Arg(call, "schema"), table = Arg(call, "table");
    const auto columns = c.TableColumns(schema, table);
    if (columns.empty()) return Fail("No table or view named " + Qualified(schema, table) + ".", "Looked for `" + Qualified(schema, table) + "`: not found");
    std::string out = "Columns of " + Qualified(schema, table) + ":\nname\ttype\tnullable\tkey\tdefault\textra\n";
    for (const auto& col : columns) {
        out += col.name + "\t" + col.type + "\t" + (col.nullable ? "YES" : "NO") + "\t" + col.key + "\t" +
               (col.defaultIsNull ? std::string("NULL") : col.defaultValue) + "\t" + col.extra;
        if (!col.comment.empty()) out += "\t-- " + col.comment;
        out += "\n";
    }
    std::vector<IndexInfo> indexes;
    try {
        indexes = c.TableIndexes(schema, table);  // a view has none, and some engines say so by failing
    } catch (const DbError&) {
    }
    if (!indexes.empty()) {
        out += "\nIndexes:\nname\tcolumns\tunique\tprimary\ttype\n";
        for (const auto& ix : indexes)
            out += ix.name + "\t" + ix.columns + "\t" + (ix.unique ? "YES" : "NO") + "\t" + (ix.primary ? "YES" : "NO") + "\t" + ix.type + "\n";
    }
    return {Cap(out), "Looked at `" + Qualified(schema, table) + "` (" + std::to_string(columns.size()) + " columns)", false};
}

ToolOutcome GetDdl(Connection& c, const ToolCall& call) {
    const std::string schema = Arg(call, "schema"), name = Arg(call, "name");
    // The engines need the object's type for its DDL; look it up rather than ask Claude for it.
    const auto objects = c.Objects(schema);
    const ObjectInfo* found = nullptr;
    for (const auto& o : objects)
        if (o.name == name) found = &o;
    if (!found)
        for (const auto& o : objects)
            if (Lower(o.name) == Lower(name)) found = &o;
    if (!found) return Fail("No object named " + Qualified(schema, name) + ".", "Looked for `" + Qualified(schema, name) + "`: not found");
    const std::string ddl = c.Ddl(*found);
    return {Cap(ddl.empty() ? "The database returned no DDL for it." : ddl), "Read the DDL of `" + Qualified(schema, found->name) + "`", false};
}

ToolOutcome Explain(Connection& c, const ToolCall& call, Dialect dialect) {
    std::wstring statement;
    std::string error;
    if (!assistant::CheckReadOnlyQuery(Widen(Arg(call, "sql")), dialect, statement, error))
        return Fail(error, "Refused to explain a statement: not a read-only query");
    const auto steps = ExplainStatements(statement, dialect);
    std::string out;
    auto run = [&] {
        for (size_t i = 0; i < steps.size(); ++i) {
            ExecResult r = c.Execute(Narrow(steps[i]));
            if (i + 1 < steps.size()) {
                if (r.cursor) r.cursor->Abandon();
                continue;
            }
            int rows = 0;
            bool more = false;
            out = ReadRows(r, 200, rows, more);
        }
    };
    if (dialect == Dialect::Oracle) {
        // EXPLAIN PLAN FOR writes the plan into PLAN_TABLE, which a read-only transaction
        // forbids. It never runs the query (checked above to be one), and the rollback
        // clears the plan rows again.
        const bool autocommit = c.Autocommit();
        c.SetAutocommit(false);
        try {
            run();
        } catch (...) {
            c.Rollback();
            c.SetAutocommit(autocommit);
            throw;
        }
        c.Rollback();
        c.SetAutocommit(autocommit);
    } else {
        ReadOnly(c, run);
    }
    return {Cap(out), "Explained a query", false};
}

ToolOutcome Query(Connection& c, const ToolCall& call, Dialect dialect) {
    std::wstring statement;
    std::string error;
    if (!assistant::CheckReadOnlyQuery(Widen(Arg(call, "sql")), dialect, statement, error))
        return Fail(error, "Refused a query: not a single read-only statement");
    std::string out;
    int rows = 0;
    bool more = false;
    ReadOnly(c, [&] {
        ExecResult r = c.Execute(Narrow(statement));
        out = ReadRows(r, kToolMaxRows, rows, more);
    });
    if (more) out += "[stopped at " + std::to_string(kToolMaxRows) + " rows; there are more]\n";
    return {Cap(out), "Ran a query (" + std::to_string(rows) + (more ? "+" : "") + (rows == 1 ? " row)" : " rows)"), false};
}

}  // namespace

ToolOutcome RunAssistantTool(Connection& c, const ToolCall& call, assistant::Access access, Dialect dialect) {
    std::string error;
    if (!assistant::ValidateToolInput(call, access, error)) return Fail(error, "Refused " + call.name + ": " + error);
    try {
        if (call.name == "list_schemas") return ListSchemas(c);
        if (call.name == "list_objects") return ListObjects(c, call);
        if (call.name == "describe_table") return DescribeTable(c, call);
        if (call.name == "get_ddl") return GetDdl(c, call);
        if (call.name == "explain") return Explain(c, call, dialect);
        if (call.name == "run_read_only_query") return Query(c, call, dialect);
    } catch (const DbError& e) {
        return Fail(std::string("The database returned an error: ") + e.what(), call.name + " failed: " + e.what());
    }
    return Fail("Unknown tool: " + call.name + ".", "Unknown tool " + call.name);
}

}  // namespace sqc
