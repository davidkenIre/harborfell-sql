#include "ObjectDetails.h"

#include "Text.h"

namespace sqc {

namespace {

// Runs one catalog query into d. Fetches before reading the columns: SQLite settles an
// untyped column's type from the first row (as the assistant's query tool does).
void RunGrid(Connection& c, const std::string& sql, size_t limit, ObjectDetail& d) {
    ExecResult r = c.Execute(sql);
    if (!r.cursor) return;
    Row row;
    bool has = r.cursor->Fetch(row);
    d.columns = r.cursor->Columns();
    while (has && d.rows.size() < limit) {
        d.rows.push_back(std::move(row));
        has = r.cursor->Fetch(row);
    }
    if (has) {
        d.limited = true;
        r.cursor->Abandon();
    }
}

// Properties and statistics are one row of many columns: shown as name/value pairs, which
// reads down the page instead of off its right edge.
void Transpose(ObjectDetail& d) {
    if (d.rows.size() != 1) return;
    std::vector<Row> rows;
    for (size_t i = 0; i < d.columns.size() && i < d.rows[0].size(); ++i) rows.push_back({{d.columns[i].name, false}, d.rows[0][i]});
    d.columns = {{"Property", "VARCHAR", false}, {"Value", "VARCHAR", false}};
    d.rows = std::move(rows);
}

// The first of queries that runs (they are most capable first), with where its rows name
// objects. When all fail, the last one's error stands: it is the plainest query, so its
// error is the likeliest to be the real cause (a missing privilege) rather than an older server.
ObjectDetail RunFirst(Connection& c, const std::vector<DetailQuery>& queries, size_t rowLimit) {
    ObjectDetail d;
    if (queries.empty()) d.error = "Not available for this database.";
    for (const DetailQuery& q : queries) {
        ObjectDetail attempt;
        try {
            RunGrid(c, q.sql, rowLimit, attempt);
        } catch (const DbError& e) {
            d.error = e.what();
            continue;
        }
        attempt.schemaColumn = q.schemaColumn;
        attempt.nameColumn = q.nameColumn;
        attempt.typeColumn = q.typeColumn;
        attempt.linkType = q.linkType;
        attempt.sessionColumn = q.sessionColumn;
        attempt.serialColumn = q.serialColumn;
        return attempt;
    }
    return d;
}

}  // namespace

ObjectDetail LoadObjectDetail(Connection& c, const ObjectInfo& object, DetailTab tab, size_t rowLimit) {
    ObjectDetail d;
    try {
        switch (tab) {
            case DetailTab::Source:
            case DetailTab::Body:
                // Oracle's ALL_SOURCE is the code exactly as compiled (what git compares, issue
                // #17); the other engines keep only the CREATE statement.
                d.text = c.Kind() == EngineKind::Oracle ? c.Source(object, tab == DetailTab::Body) : c.Ddl(object);
                return d;
            case DetailTab::Ddl:
                d.text = c.Ddl(object);
                return d;
            case DetailTab::Data: {
                const Dialect dialect = DialectOf(c.Kind());
                std::wstring name = QuoteIdentifier(Widen(object.name), dialect);
                if (!(dialect == Dialect::Sqlite && object.schema == "main"))
                    name = QuoteIdentifier(Widen(object.schema), dialect) + L"." + name;
                RunGrid(c, Narrow(TopRowsQuery(name, static_cast<int>(rowLimit), dialect)), rowLimit, d);
                // TopRowsQuery asked for exactly rowLimit rows: whether there are more is not
                // known, so "limited" is only claimed when the server returned that many.
                d.limited = d.rows.size() >= rowLimit;
                return d;
            }
            default: break;
        }
        d = RunFirst(c, c.DetailQueries(object, tab), rowLimit);
        if (d.error.empty() && (tab == DetailTab::Properties || tab == DetailTab::Statistics)) Transpose(d);
    } catch (const DbError& e) {
        d.error = e.what();
    }
    return d;
}

ObjectDetail LoadMonitor(Connection& c, MonitorView view, size_t rowLimit) {
    try {
        return RunFirst(c, c.MonitorQueries(view), rowLimit);
    } catch (const DbError& e) {
        ObjectDetail d;
        d.error = e.what();
        return d;
    }
}

}  // namespace sqc
