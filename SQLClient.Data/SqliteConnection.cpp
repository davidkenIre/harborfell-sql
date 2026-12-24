#include "SqliteConnection.h"

#include <sqlite3.h>

#include "Text.h"

namespace sqc {

namespace {

bool NumericDeclType(const char* decl) {
    if (!decl) return false;
    // SQLite's own type-affinity rules (datatype3.html section 3.1), in order.
    const std::wstring d = ToUpperAscii(Widen(decl));
    if (d.find(L"INT") != std::wstring::npos) return true;
    if (d.find(L"CHAR") != std::wstring::npos || d.find(L"CLOB") != std::wstring::npos || d.find(L"TEXT") != std::wstring::npos)
        return false;
    if (d.find(L"BLOB") != std::wstring::npos || d.empty()) return false;
    if (d.find(L"REAL") != std::wstring::npos || d.find(L"FLOA") != std::wstring::npos || d.find(L"DOUB") != std::wstring::npos)
        return true;
    return d.find(L"NUM") != std::wstring::npos || d.find(L"DEC") != std::wstring::npos || d.find(L"BOOL") != std::wstring::npos;
}

std::string BlobPreview(const void* data, int length) {
    static const char digits[] = "0123456789ABCDEF";
    constexpr int kMax = 64;
    std::string out = "0x";
    const auto* p = static_cast<const unsigned char*>(data);
    for (int i = 0; i < length && i < kMax; ++i) {
        out += digits[p[i] >> 4];
        out += digits[p[i] & 15];
    }
    if (length > kMax) out += "\xE2\x80\xA6 (" + std::to_string(length) + " bytes)";
    return out;
}

void ReadCell(sqlite3_stmt* st, int i, Cell& cell, bool raw = false) {
    cell.binary = cell.truncated = false;
    cell.size = 0;
    switch (sqlite3_column_type(st, i)) {
        case SQLITE_NULL:
            cell.null = true;
            cell.text.clear();
            break;
        case SQLITE_BLOB: {
            cell.null = false;
            cell.binary = true;
            const void* data = sqlite3_column_blob(st, i);
            const int length = sqlite3_column_bytes(st, i);
            cell.size = static_cast<size_t>(length);
            if (raw)
                cell.text.assign(static_cast<const char*>(data), static_cast<size_t>(length));
            else
                cell.text = BlobPreview(data, length);
            cell.truncated = !raw && length > 64;
            break;
        }
        default: {
            cell.null = false;
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(st, i));
            cell.text.assign(text ? text : "", static_cast<size_t>(sqlite3_column_bytes(st, i)));
        }
    }
}

std::string Str(const Cell& c) { return c.null ? std::string() : c.text; }

}  // namespace

class SqliteCursor final : public Cursor {
public:
    SqliteCursor(SqliteConnection& owner, sqlite3_stmt* st) : owner_(owner), st_(st) {
        const int n = sqlite3_column_count(st);
        for (int i = 0; i < n; ++i) {
            const char* decl = sqlite3_column_decltype(st, i);
            columns_.push_back({sqlite3_column_name(st, i), decl ? decl : "", NumericDeclType(decl)});
        }
    }
    ~SqliteCursor() override { Abandon(); }

    void SetRawBinary(bool raw) override { raw_ = raw; }

    // Columns that have no declared type (expressions: COUNT(*), a + b) take their numeric
    // flag from the first row's values, so the session reads Columns() after the first Fetch.
    const std::vector<Column>& Columns() const override { return columns_; }

    bool Fetch(Row& row) override {
        if (!st_) return false;
        const int rc = sqlite3_step(st_);
        if (rc == SQLITE_ROW) {
            row.resize(columns_.size());
            for (int i = 0; i < static_cast<int>(columns_.size()); ++i) {
                ReadCell(st_, i, row[i], raw_);
                if (first_ && columns_[i].type.empty()) {
                    const int t = sqlite3_column_type(st_, i);
                    columns_[i].numeric = t == SQLITE_INTEGER || t == SQLITE_FLOAT;
                }
            }
            first_ = false;
            return true;
        }
        if (rc == SQLITE_DONE) {
            Abandon();
            return false;
        }
        const std::string message = sqlite3_errmsg(owner_.Handle());
        const int code = sqlite3_extended_errcode(owner_.Handle());
        Abandon();
        throw DbError(message, code);
    }

    void Abandon() override {
        if (st_) sqlite3_finalize(st_);
        st_ = nullptr;
    }

private:
    SqliteConnection& owner_;
    sqlite3_stmt* st_;
    std::vector<Column> columns_;
    bool raw_ = false;
    bool first_ = true;
};

SqliteConnection::SqliteConnection(const ConnectionProfile& profile) {
    const std::string path = Narrow(profile.file);
    if (path.empty()) throw DbError("No database file was chosen.");
    int flags = SQLITE_OPEN_READWRITE;
    if (profile.createIfMissing) flags |= SQLITE_OPEN_CREATE;
    const int rc = sqlite3_open_v2(path.c_str(), &db_, flags, nullptr);
    if (rc != SQLITE_OK) {
        std::string message = db_ ? sqlite3_errmsg(db_) : "out of memory";
        if (rc == SQLITE_CANTOPEN && !profile.createIfMissing)
            message = "Cannot open \"" + path + "\". Check the file exists, or turn on \"Create if missing\".";
        sqlite3_close(db_);
        db_ = nullptr;
        throw DbError(message, rc);
    }
    sqlite3_extended_result_codes(db_, 1);
    // Another process (or the app's own metadata connection) may hold a write lock for a
    // moment; wait for it rather than failing with "database is locked" straight away.
    sqlite3_busy_timeout(db_, 5000);
    // Most SQLite tools turn foreign keys on; a client that silently ignores declared
    // constraints would make the data you edit here behave differently from your app's.
    Exec("PRAGMA foreign_keys = ON");
}

SqliteConnection::~SqliteConnection() {
    if (db_) sqlite3_close_v2(db_);
}

std::string SqliteConnection::ServerVersion() const { return std::string("SQLite ") + sqlite3_libversion(); }

void SqliteConnection::Throw(int rc) const {
    throw DbError(sqlite3_errmsg(db_), sqlite3_extended_errcode(db_) ? sqlite3_extended_errcode(db_) : rc);
}

void SqliteConnection::Exec(const std::string& sql) {
    char* error = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        const std::string message = error ? error : "error";
        sqlite3_free(error);
        throw DbError(message, sqlite3_extended_errcode(db_));
    }
}

ExecResult SqliteConnection::Execute(const std::string& sql) { return Execute(sql, {}); }

ExecResult SqliteConnection::Execute(const std::string& sql, const std::vector<BindValue>& binds) {
    sqlite3_stmt* st = nullptr;
    const int rc = sqlite3_prepare_v2(db_, sql.c_str(), static_cast<int>(sql.size()), &st, nullptr);
    if (rc != SQLITE_OK) Throw(rc);
    ExecResult result;
    if (!st) return result;  // only comments or whitespace

    // Issue #87: a named parameter by its name as written (":id", "$id", "?3"), a bare "?" by
    // its place among the bare ones. A number as an integer where it is one, so it compares
    // equal to an INTEGER column; a date as its text, which is how SQLite keeps dates.
    if (!binds.empty()) {
        size_t positional = 0;
        std::vector<const BindValue*> anonymous;
        for (const BindValue& b : binds)
            if (b.name.empty()) anonymous.push_back(&b);
        auto bind = [&](int index, const BindValue& b) {
            using T = BindValue::Type;
            if (b.type == T::Null) return sqlite3_bind_null(st, index);
            if (b.type == T::Number) {
                if (b.text.find_first_of(".eE") == std::string::npos) {
                    try {
                        return sqlite3_bind_int64(st, index, std::stoll(b.text));
                    } catch (const std::exception&) {  // too big for 64 bits: a real, as SQLite would read it
                    }
                }
                return sqlite3_bind_double(st, index, std::stod(b.text));
            }
            return sqlite3_bind_text(st, index, b.text.c_str(), static_cast<int>(b.text.size()), SQLITE_TRANSIENT);
        };
        const int count = sqlite3_bind_parameter_count(st);
        for (int i = 1; i <= count; ++i) {
            const char* name = sqlite3_bind_parameter_name(st, i);
            const BindValue* value = nullptr;
            if (!name) {
                if (positional < anonymous.size()) value = anonymous[positional++];
            } else {
                for (const BindValue& b : binds)
                    if (b.name == name) value = &b;
            }
            if (value && bind(i, *value) != SQLITE_OK) {
                const std::string message = sqlite3_errmsg(db_);
                sqlite3_finalize(st);
                throw DbError(message);
            }
        }
    }

    // Autocommit off, emulated: SQLite has no such mode, so a statement that writes opens a
    // transaction first, and the user's Commit / Rollback ends it - the same behaviour the
    // MySQL connection gets from SET autocommit = 0. VACUUM, ATTACH and DETACH cannot run
    // inside a transaction at all, and transaction statements manage their own.
    if (!autocommit_ && sqlite3_get_autocommit(db_) && !sqlite3_stmt_readonly(st)) {
        const std::wstring first = FirstKeyword(Widen(sql));
        if (Classify(Widen(sql)) != StatementKind::Transaction && first != L"VACUUM" && first != L"ATTACH" &&
            first != L"DETACH" && first != L"PRAGMA") {
            try {
                Exec("BEGIN");
            } catch (...) {
                sqlite3_finalize(st);
                throw;
            }
        }
    }

    if (sqlite3_column_count(st) > 0) {
        result.cursor = std::make_unique<SqliteCursor>(*this, st);
        return result;
    }
    // sqlite3_changes reports the last INSERT/UPDATE/DELETE even after a CREATE, so count
    // with the running total instead.
    const sqlite3_int64 before = sqlite3_total_changes64(db_);
    int step = sqlite3_step(st);
    while (step == SQLITE_ROW) step = sqlite3_step(st);
    if (step != SQLITE_DONE) {
        const std::string message = sqlite3_errmsg(db_);
        const int code = sqlite3_extended_errcode(db_);
        sqlite3_finalize(st);
        throw DbError(message, code);
    }
    sqlite3_finalize(st);
    result.affectedRows = sqlite3_total_changes64(db_) - before;
    return result;
}

void SqliteConnection::Cancel() { sqlite3_interrupt(db_); }

bool SqliteConnection::InTransaction() { return sqlite3_get_autocommit(db_) == 0; }

void SqliteConnection::Commit() {
    if (InTransaction()) Exec("COMMIT");
}

void SqliteConnection::Rollback() {
    if (InTransaction()) Exec("ROLLBACK");
}

std::vector<Row> SqliteConnection::Query(const std::string& sql, const std::vector<std::string>& params) {
    sqlite3_stmt* st = nullptr;
    const int rc = sqlite3_prepare_v2(db_, sql.c_str(), static_cast<int>(sql.size()), &st, nullptr);
    if (rc != SQLITE_OK) Throw(rc);
    for (size_t i = 0; i < params.size(); ++i)
        sqlite3_bind_text(st, static_cast<int>(i + 1), params[i].c_str(), static_cast<int>(params[i].size()), SQLITE_TRANSIENT);
    std::vector<Row> rows;
    const int n = sqlite3_column_count(st);
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        Row row(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) ReadCell(st, i, row[i]);
        rows.push_back(std::move(row));
    }
    sqlite3_finalize(st);
    if (step != SQLITE_DONE) Throw(step);
    return rows;
}

std::vector<std::string> SqliteConnection::Schemas() {
    std::vector<std::string> out;
    for (const Row& r : Query("SELECT name FROM pragma_database_list ORDER BY seq")) out.push_back(Str(r[0]));
    return out;
}

std::vector<ObjectInfo> SqliteConnection::Objects(const std::string& schema) {
    std::vector<ObjectInfo> out;
    const std::string master = Narrow(QuoteIdentifier(Widen(schema), Dialect::Sqlite)) + ".sqlite_master";
    for (const Row& r : Query("SELECT type, name, tbl_name FROM " + master +
                              " WHERE name NOT LIKE 'sqlite\\_%' ESCAPE '\\' ORDER BY name")) {
        const std::string type = Str(r[0]);
        ObjectType t = ObjectType::Table;
        if (type == "view") t = ObjectType::View;
        else if (type == "trigger") t = ObjectType::Trigger;
        else if (type == "index") t = ObjectType::Index;
        out.push_back({schema, Str(r[1]), t, t == ObjectType::Table || t == ObjectType::View ? std::string() : Str(r[2])});
    }
    return out;
}

std::vector<ColumnInfo> SqliteConnection::TableColumns(const std::string& schema, const std::string& table) {
    std::vector<ColumnInfo> out;
    for (const Row& r : Query("SELECT name, type, \"notnull\", dflt_value, pk, hidden FROM pragma_table_xinfo(?1, ?2)",
                              {table, schema})) {
        ColumnInfo c;
        c.name = Str(r[0]);
        c.type = Str(r[1]);
        c.nullable = Str(r[2]) == "0";
        c.defaultIsNull = r[3].null;
        c.defaultValue = Str(r[3]);
        c.key = Str(r[4]) != "0" ? "PRI" : "";
        const std::string hidden = Str(r[5]);
        if (hidden == "2" || hidden == "3") c.extra = hidden == "2" ? "GENERATED VIRTUAL" : "GENERATED STORED";
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<IndexInfo> SqliteConnection::TableIndexes(const std::string& schema, const std::string& table) {
    std::vector<IndexInfo> out;
    for (const Row& r : Query("SELECT name, \"unique\", origin FROM pragma_index_list(?1, ?2)", {table, schema})) {
        IndexInfo i;
        i.name = Str(r[0]);
        i.unique = Str(r[1]) == "1";
        i.primary = Str(r[2]) == "pk";
        i.type = "BTREE";
        const auto cols = Query("SELECT group_concat(name, ', ') FROM pragma_index_info(?1, ?2)", {i.name, schema});
        if (!cols.empty()) i.columns = Str(cols[0][0]);
        out.push_back(std::move(i));
    }
    return out;
}

std::string SqliteConnection::Ddl(const ObjectInfo& object) {
    const std::string master = Narrow(QuoteIdentifier(Widen(object.schema.empty() ? "main" : object.schema), Dialect::Sqlite)) +
                               ".sqlite_master";
    const auto rows = Query("SELECT sql FROM " + master + " WHERE name = ?1", {object.name});
    return rows.empty() ? std::string() : Str(rows[0][0]) + ";";
}

std::string SqliteConnection::Source(const ObjectInfo& object, bool) {
    // Issue #17. sqlite_master keeps each CREATE as it was written (only the leading keywords
    // are normalised), so it compares with a file directly.
    const char* type = object.type == ObjectType::View ? "view" : object.type == ObjectType::Trigger ? "trigger" : nullptr;
    if (!type) return {};
    const std::string master = Narrow(QuoteIdentifier(Widen(object.schema.empty() ? "main" : object.schema), Dialect::Sqlite)) +
                               ".sqlite_master";
    const auto rows = Query("SELECT sql FROM " + master + " WHERE type = ?1 AND name = ?2", {type, object.name});
    return rows.empty() || rows[0][0].null ? std::string() : Str(rows[0][0]) + ";";
}

std::vector<ObjectInfo> SqliteConnection::Search(const std::string& text, size_t limit) {
    std::string pattern = "%";
    for (char c : text) {
        if (c == '%' || c == '_' || c == '\\') pattern += '\\';
        pattern += c;
    }
    pattern += '%';
    std::vector<ObjectInfo> out;
    const std::string sql =
        "SELECT name, type, '' FROM sqlite_master WHERE name LIKE ?1 ESCAPE '\\' AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
        "AND type IN ('table', 'view', 'trigger') "
        "UNION ALL SELECT m.name, 'column', p.name FROM sqlite_master m JOIN pragma_table_info(m.name) p "
        "WHERE m.type IN ('table', 'view') AND p.name LIKE ?1 ESCAPE '\\' LIMIT " + std::to_string(limit);
    for (const Row& r : Query(sql, {pattern})) {
        const std::string type = Str(r[1]);
        ObjectType t = ObjectType::Table;
        if (type == "view") t = ObjectType::View;
        if (type == "trigger") t = ObjectType::Trigger;
        out.push_back({"main", Str(r[0]), t, Str(r[2])});
    }
    return out;
}

// --- schema browser tabs (issue #34) ---------------------------------------------------------
//
// From sqlite_master and the table-valued pragmas, with the names as quoted literals (the
// pragma functions take expressions, and this interface has no parameters). SQLite records
// no CHECK constraints, grants or stored code beyond triggers, so those tabs are not offered.

std::vector<DetailQuery> SqliteConnection::DetailQueries(const ObjectInfo& o, DetailTab tab) {
    auto lit = [](const std::string& s) {
        std::string q = "'";
        for (char c : s) q += c == '\'' ? std::string("''") : std::string(1, c);
        return q + "'";
    };
    const std::string schema = o.schema.empty() ? "main" : o.schema;
    const std::string S = lit(schema), N = lit(o.name);
    const std::string M = Narrow(QuoteIdentifier(Widen(schema), Dialect::Sqlite)) + ".sqlite_master";
    auto one = [](std::string sql) { return std::vector<DetailQuery>{{std::move(sql)}}; };
    switch (tab) {
        case DetailTab::Columns:  // an index's
            return one("SELECT seqno + 1 AS \"#\", ifnull(name, '(expression)') AS \"Column\","
                       " CASE \"desc\" WHEN 1 THEN 'DESC' ELSE 'ASC' END AS \"Order\", coll AS \"Collation\""
                       " FROM pragma_index_xinfo(" + N + ", " + S + ") WHERE key = 1 ORDER BY seqno");

        case DetailTab::Constraints:
            return one("SELECT 'PRIMARY KEY' AS \"Type\", NULL AS \"Name\","
                       " (SELECT group_concat(name, ', ') FROM (SELECT name FROM pragma_table_info(" + N + ", " + S +
                       ") WHERE pk > 0 ORDER BY pk)) AS \"Columns\", NULL AS \"References\""
                       " WHERE EXISTS (SELECT 1 FROM pragma_table_info(" + N + ", " + S + ") WHERE pk > 0)"
                       " UNION ALL SELECT 'UNIQUE', il.name, (SELECT group_concat(ii.name, ', ') FROM pragma_index_info(il.name, " +
                       S + ") ii), NULL FROM pragma_index_list(" + N + ", " + S + ") il WHERE il.origin = 'u'"
                       " UNION ALL SELECT 'FOREIGN KEY', NULL, group_concat(f.\"from\", ', '),"
                       " f.\"table\" || ' (' || ifnull(group_concat(f.\"to\", ', '), 'primary key') || ')'"
                       " FROM pragma_foreign_key_list(" + N + ", " + S + ") f GROUP BY f.id"
                       " UNION ALL SELECT 'NOT NULL', NULL, name, NULL FROM pragma_table_info(" + N + ", " + S +
                       ") WHERE \"notnull\" = 1 AND pk = 0");

        case DetailTab::Referential: {
            // Columns is always this table's side ("to" is empty when it means the primary key).
            DetailQuery q;
            q.sql = "SELECT 'References' AS \"Direction\", f.\"table\" AS \"Table\", group_concat(f.\"from\", ', ') AS \"Columns\","
                    " ifnull(group_concat(f.\"to\", ', '), 'primary key') AS \"Their columns\", f.on_update AS \"On update\","
                    " f.on_delete AS \"On delete\" FROM pragma_foreign_key_list(" + N + ", " + S + ") f GROUP BY f.id"
                    " UNION ALL SELECT 'Referenced by', m.name, ifnull(group_concat(f.\"to\", ', '), 'primary key'),"
                    " group_concat(f.\"from\", ', '), f.on_update, f.on_delete FROM " + M + " m"
                    " JOIN pragma_foreign_key_list(m.name, " + S + ") f WHERE m.type = 'table' AND f.\"table\" = " + N +
                    " COLLATE NOCASE GROUP BY m.name, f.id ORDER BY 1 DESC, 2";
            q.nameColumn = 1;
            return {q};
        }

        case DetailTab::Triggers: {
            DetailQuery q;
            q.sql = "SELECT name AS \"Trigger\", sql AS \"Definition\" FROM " + M + " WHERE type = 'trigger' AND tbl_name = " + N +
                    " COLLATE NOCASE ORDER BY name";
            q.nameColumn = 0;
            q.linkType = ObjectType::Trigger;
            return {q};
        }

        case DetailTab::Statistics: {
            // dbstat (compiled in, see CMakeLists.txt) gives the bytes on disk; the fallback is
            // for a build without it.
            const std::string table = Narrow(QuoteIdentifier(Widen(schema), Dialect::Sqlite)) + "." +
                                      Narrow(QuoteIdentifier(Widen(o.name), Dialect::Sqlite));
            const std::string common =
                "SELECT (SELECT count(*) FROM " + table + ") AS \"Rows\","
                " (SELECT count(*) FROM pragma_table_info(" + N + ", " + S + ")) AS \"Columns\","
                " (SELECT count(*) FROM pragma_index_list(" + N + ", " + S + ")) AS \"Indexes\","
                " (SELECT CASE WHEN upper(sql) LIKE '%WITHOUT ROWID%' THEN 'Yes' ELSE 'No' END FROM " + M +
                " WHERE name = " + N + ") AS \"Without rowid\"";
            return {{common + ", (SELECT sum(pgsize) FROM dbstat(" + S + ") WHERE name = " + N + ") AS \"Size (bytes)\","
                              " (SELECT sum(pgsize) FROM dbstat(" + S + ") WHERE name IN (SELECT name FROM pragma_index_list(" +
                              N + ", " + S + "))) AS \"Index size (bytes)\""},
                    {common}};
        }

        case DetailTab::UsedBy: {
            // No dependency catalog either: views and triggers whose SQL mentions the name, and
            // tables with a foreign key to it.
            DetailQuery q;
            q.sql = "SELECT name AS \"Object\", upper(type) AS \"Type\" FROM " + M +
                    " WHERE type IN ('view', 'trigger') AND name <> " + N + " AND sql LIKE '%' || " + N + " || '%'"
                    " UNION SELECT m.name, 'TABLE' FROM " + M + " m WHERE m.type = 'table' AND m.name <> " + N +
                    " AND EXISTS (SELECT 1 FROM pragma_foreign_key_list(m.name, " + S + ") f WHERE f.\"table\" = " + N +
                    " COLLATE NOCASE) ORDER BY 2, 1";
            q.nameColumn = 0;
            q.typeColumn = 1;
            return {q};
        }

        default: return {};
    }
}
}  // namespace sqc
