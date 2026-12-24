#include "MySqlConnection.h"

#include <winsock2.h>

#include <mysql.h>

#include <cstdio>
#include <mutex>

#include "Code.h"
#include "Engines.h"
#include "Text.h"
#include "Variables.h"

namespace sqc {

namespace {

std::once_flag g_libraryInit;

bool IsBinary(const MYSQL_FIELD& f) {
    // charsetnr 63 is "binary": BLOB, BINARY, VARBINARY - bytes, not text. Shown as hex so a
    // UUID in BINARY(16) reads as something rather than as replacement characters.
    if (f.charsetnr != 63) return false;
    switch (f.type) {
        case MYSQL_TYPE_TINY_BLOB:
        case MYSQL_TYPE_MEDIUM_BLOB:
        case MYSQL_TYPE_LONG_BLOB:
        case MYSQL_TYPE_BLOB:
        case MYSQL_TYPE_VAR_STRING:
        case MYSQL_TYPE_STRING:
        case MYSQL_TYPE_GEOMETRY:
            return true;
        default:
            return false;
    }
}

bool IsNumeric(enum_field_types t) {
    switch (t) {
        case MYSQL_TYPE_DECIMAL:
        case MYSQL_TYPE_NEWDECIMAL:
        case MYSQL_TYPE_TINY:
        case MYSQL_TYPE_SHORT:
        case MYSQL_TYPE_LONG:
        case MYSQL_TYPE_FLOAT:
        case MYSQL_TYPE_DOUBLE:
        case MYSQL_TYPE_LONGLONG:
        case MYSQL_TYPE_INT24:
        case MYSQL_TYPE_YEAR:
        case MYSQL_TYPE_BIT:
            return true;
        default:
            return false;
    }
}

const char* TypeName(const MYSQL_FIELD& f) {
    const bool bin = f.charsetnr == 63;
    switch (f.type) {
        case MYSQL_TYPE_DECIMAL:
        case MYSQL_TYPE_NEWDECIMAL: return "DECIMAL";
        case MYSQL_TYPE_TINY: return "TINYINT";
        case MYSQL_TYPE_SHORT: return "SMALLINT";
        case MYSQL_TYPE_LONG: return "INT";
        case MYSQL_TYPE_FLOAT: return "FLOAT";
        case MYSQL_TYPE_DOUBLE: return "DOUBLE";
        case MYSQL_TYPE_NULL: return "NULL";
        case MYSQL_TYPE_TIMESTAMP: return "TIMESTAMP";
        case MYSQL_TYPE_LONGLONG: return "BIGINT";
        case MYSQL_TYPE_INT24: return "MEDIUMINT";
        case MYSQL_TYPE_DATE:
        case MYSQL_TYPE_NEWDATE: return "DATE";
        case MYSQL_TYPE_TIME: return "TIME";
        case MYSQL_TYPE_DATETIME: return "DATETIME";
        case MYSQL_TYPE_YEAR: return "YEAR";
        case MYSQL_TYPE_VARCHAR: return "VARCHAR";
        case MYSQL_TYPE_BIT: return "BIT";
        case MYSQL_TYPE_JSON: return "JSON";
        case MYSQL_TYPE_ENUM: return "ENUM";
        case MYSQL_TYPE_SET: return "SET";
        case MYSQL_TYPE_TINY_BLOB:
        case MYSQL_TYPE_MEDIUM_BLOB:
        case MYSQL_TYPE_LONG_BLOB:
        case MYSQL_TYPE_BLOB: return bin ? "BLOB" : "TEXT";
        case MYSQL_TYPE_VAR_STRING: return bin ? "VARBINARY" : "VARCHAR";
        case MYSQL_TYPE_STRING: return bin ? "BINARY" : "CHAR";
        case MYSQL_TYPE_GEOMETRY: return "GEOMETRY";
        default: return "";
    }
}

std::string Hex(const char* data, unsigned long length) {
    static const char digits[] = "0123456789ABCDEF";
    // A preview, not the value: the grid shows one line, and a 16 MB BLOB rendered as hex
    // would cost 32 MB per cell for nothing anyone reads.
    constexpr unsigned long kMax = 64;
    std::string out = "0x";
    for (unsigned long i = 0; i < length && i < kMax; ++i) {
        const auto b = static_cast<unsigned char>(data[i]);
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    if (length > kMax) out += "\xE2\x80\xA6 (" + std::to_string(length) + " bytes)";
    return out;
}

std::string BitValue(const char* data, unsigned long length) {
    unsigned long long v = 0;
    for (unsigned long i = 0; i < length && i < 8; ++i) v = (v << 8) | static_cast<unsigned char>(data[i]);
    return std::to_string(v);
}

std::string Str(const Cell& c) { return c.null ? std::string() : c.text; }

}  // namespace

class MySqlCursor final : public Cursor {
public:
    MySqlCursor(MySqlConnection& owner, MYSQL_RES* res) : owner_(owner), res_(res) {
        const unsigned n = mysql_num_fields(res);
        const MYSQL_FIELD* fields = mysql_fetch_fields(res);
        for (unsigned i = 0; i < n; ++i) {
            columns_.push_back({fields[i].name ? fields[i].name : "", TypeName(fields[i]), IsNumeric(fields[i].type)});
            binary_.push_back(IsBinary(fields[i]));
            bit_.push_back(fields[i].type == MYSQL_TYPE_BIT);
        }
    }
    ~MySqlCursor() override { Close(); }

    const std::vector<Column>& Columns() const override { return columns_; }

    bool Fetch(Row& row) override {
        if (!res_) return false;
        MYSQL_ROW r = mysql_fetch_row(res_);
        if (!r) {
            // End of rows, or an error mid-stream (a KILL, a lost connection): mysql_errno
            // tells them apart. Close before throwing so the connection is usable again.
            const bool failed = mysql_errno(res_->handle) != 0;
            std::string message;
            unsigned code = 0;
            if (failed) {
                message = mysql_error(res_->handle);
                code = mysql_errno(res_->handle);
            }
            Close();
            if (failed) throw DbError(message, static_cast<int>(code));
            return false;
        }
        const unsigned long* lengths = mysql_fetch_lengths(res_);
        row.resize(columns_.size());
        for (size_t i = 0; i < columns_.size(); ++i) {
            Cell& cell = row[i];
            cell.null = r[i] == nullptr;
            cell.binary = cell.truncated = false;
            cell.size = 0;
            if (cell.null) {
                cell.text.clear();
            } else if (bit_[i]) {
                cell.text = BitValue(r[i], lengths[i]);
            } else if (binary_[i]) {
                cell.binary = true;
                cell.size = lengths[i];
                if (raw_)
                    cell.text.assign(r[i], lengths[i]);
                else
                    cell.text = Hex(r[i], lengths[i]);
                cell.truncated = !raw_ && lengths[i] > 64;
            } else {
                cell.text.assign(r[i], lengths[i]);
            }
        }
        return true;
    }

    void SetRawBinary(bool raw) override { raw_ = raw; }

    void Abandon() override {
        // mysql_free_result on a streamed (use_result) set reads every remaining row first,
        // so abandoning a million-row SELECT at the fetch limit would still pull the whole
        // table. Killing the query first makes the server stop sending.
        if (res_ && !mysql_eof(res_)) owner_.KillRunningQuery();
        Close();
    }

    void Close() {
        if (!res_) return;
        mysql_free_result(res_);
        res_ = nullptr;
        owner_.CursorClosed(this);
    }

private:
    MySqlConnection& owner_;
    MYSQL_RES* res_;
    std::vector<Column> columns_;
    std::vector<bool> binary_, bit_;
    bool raw_ = false;  // issue #97
};

MySqlConnection::MySqlConnection(const ConnectionProfile& profile) : profile_(profile) {
    std::call_once(g_libraryInit, [] { mysql_library_init(0, nullptr, nullptr); });
    db_ = Connect();
    version_ = std::string("MySQL ") + mysql_get_server_info(db_);
    // MariaDB servers report "5.5.5-10.11.6-MariaDB": the 5.5.5 prefix is a compatibility
    // shim for old clients, not the version anyone wants to see.
    if (const auto at = version_.find("5.5.5-"); at != std::string::npos) version_ = "MariaDB " + version_.substr(at + 6);
    if (version_.find("MariaDB") != std::string::npos && version_.rfind("MySQL ", 0) == 0) version_ = version_.substr(6);
    threadId_ = mysql_thread_id(db_);
}

MySqlConnection::~MySqlConnection() {
    if (cursor_) cursor_->Close();
    if (db_) mysql_close(db_);
}

MYSQL* MySqlConnection::Connect() const {
    MYSQL* h = mysql_init(nullptr);
    if (!h) throw DbError("Could not allocate a MySQL connection handle.");
    unsigned int timeout = 10;
    mysql_optionsv(h, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    mysql_optionsv(h, MYSQL_SET_CHARSET_NAME, "utf8mb4");
    // SslMode: Disabled never uses TLS. Preferred and Required ask for it without verifying
    // the certificate (most MySQL servers have a self-signed one); the connector falls back
    // to plain text when the server has no TLS, which Required then refuses below.
    my_bool verify = 0;
    mysql_optionsv(h, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &verify);
    my_bool enforce = profile_.ssl != SslMode::Disabled;
    mysql_optionsv(h, MYSQL_OPT_SSL_ENFORCE, &enforce);
    // Issue #56: this app's connections, told apart on the Monitor pages by this attribute.
    const std::string tag = ThisAppTag();
    mysql_optionsv(h, MYSQL_OPT_CONNECT_ATTR_ADD, "program_name", kAppModule);
    mysql_optionsv(h, MYSQL_OPT_CONNECT_ATTR_ADD, "harborfell_instance", tag.c_str());

    const std::string host = Narrow(profile_.host.empty() ? L"localhost" : profile_.host);
    const std::string user = Narrow(profile_.user), password = Narrow(profile_.password), schema = Narrow(profile_.schema);
    // CLIENT_MULTI_RESULTS so a CALL can return its result sets. Not MULTI_STATEMENTS: the
    // app splits scripts itself, so each statement gets its own timing, result and error.
    if (!mysql_real_connect(h, host.c_str(), user.c_str(), password.c_str(), schema.empty() ? nullptr : schema.c_str(),
                            static_cast<unsigned>(profile_.port), nullptr, CLIENT_MULTI_RESULTS)) {
        DbError error(mysql_error(h), static_cast<int>(mysql_errno(h)), mysql_sqlstate(h));
        mysql_close(h);
        throw error;
    }
    if (profile_.ssl == SslMode::Required && !mysql_get_ssl_cipher(h)) {
        mysql_close(h);
        throw DbError("The server does not offer an encrypted connection, and this connection's SSL mode is Required.");
    }
    return h;
}

void MySqlConnection::Throw() const {
    throw DbError(mysql_error(db_), static_cast<int>(mysql_errno(db_)), mysql_sqlstate(db_));
}

void MySqlConnection::CursorClosed(MySqlCursor* cursor) {
    if (cursor_ == cursor) cursor_ = nullptr;
}

void MySqlConnection::CloseCursor() {
    if (cursor_) cursor_->Abandon();
    // A killed or abandoned CALL can leave further results queued; drain them so the next
    // statement does not fail with "Commands out of sync". Only here, before a new
    // statement - NextResult must still see them while the session is reading a CALL.
    while (mysql_more_results(db_) && mysql_next_result(db_) == 0) {
        if (MYSQL_RES* extra = mysql_use_result(db_)) mysql_free_result(extra);
    }
}

void MySqlConnection::KillRunningQuery() {
    std::lock_guard lock(cancelLock_);
    try {
        MYSQL* side = Connect();
        const std::string kill = "KILL QUERY " + std::to_string(threadId_);
        mysql_real_query(side, kill.data(), static_cast<unsigned long>(kill.size()));
        mysql_close(side);
    } catch (...) {
        // Nothing to report: if the side connection cannot be made, the query runs on, and
        // the user still has Stop to press again.
    }
}

void MySqlConnection::Cancel() { KillRunningQuery(); }

ExecResult MySqlConnection::TakeResult() {
    ExecResult r;
    if (mysql_field_count(db_) > 0) {
        MYSQL_RES* res = mysql_use_result(db_);
        if (!res) Throw();
        auto cursor = std::make_unique<MySqlCursor>(*this, res);
        cursor_ = cursor.get();
        r.cursor = std::move(cursor);
    } else {
        r.affectedRows = static_cast<int64_t>(mysql_affected_rows(db_));
    }
    r.warnings = static_cast<int>(mysql_warning_count(db_));
    if (const char* info = mysql_info(db_)) r.info = info;
    return r;
}

ExecResult MySqlConnection::Execute(const std::string& sql) {
    CloseCursor();
    if (mysql_real_query(db_, sql.data(), static_cast<unsigned long>(sql.size()))) Throw();
    return TakeResult();
}

// Issue #87. The connection speaks the text protocol (TakeResult, the cursor), and the client's
// prepared-statement API would need a second way to read every column type. The server's own
// PREPARE ... EXECUTE USING binds just as well: each value goes into a user variable and from
// there into the statement as a value, never as text of the statement. The variables are this
// app's (@sqc_bind1...); the statement is the user's, untouched.
ExecResult MySqlConnection::Execute(const std::string& sql, const std::vector<BindValue>& binds) {
    if (binds.empty()) return Execute(sql);
    CloseCursor();
    std::string set = "SET ", usingList;
    for (size_t i = 0; i < binds.size(); ++i) {
        const BindValue& b = binds[i];
        const std::string var = "@sqc_bind" + std::to_string(i + 1);
        std::string value;
        if (b.type == BindValue::Type::Null) {
            value = "NULL";
        } else if (b.type == BindValue::Type::Number) {
            // Unquoted, so it binds as a number; checked again here as it is put into SQL text.
            if (!vars::CheckValue(BindValue::Type::Number, Widen(b.text)).empty())
                throw DbError("Bind value " + std::to_string(i + 1) + " is not a number: " + b.text);
            value = std::string(Narrow(TrimView(Widen(b.text))));
        } else {
            value = Literal(b.text);
        }
        set += (i ? ", " : "") + var + " = " + value;
        usingList += (i ? ", " : "") + var;
    }
    const std::string prepare = "PREPARE sqc_stmt FROM " + Literal(sql);
    const std::string execute = "EXECUTE sqc_stmt USING " + usingList;
    if (mysql_real_query(db_, set.data(), static_cast<unsigned long>(set.size()))) Throw();
    if (mysql_real_query(db_, prepare.data(), static_cast<unsigned long>(prepare.size()))) Throw();
    if (mysql_real_query(db_, execute.data(), static_cast<unsigned long>(execute.size()))) Throw();
    return TakeResult();
}

bool MySqlConnection::NextResult(ExecResult& out) {
    if (cursor_) {
        // Only the open cursor's own rows: closing drains queued results too, so take the
        // next one first by finishing this one normally.
        Row discard;
        while (cursor_ && cursor_->Fetch(discard)) {
        }
    }
    if (!mysql_more_results(db_)) return false;
    const int status = mysql_next_result(db_);
    if (status > 0) Throw();
    if (status < 0) return false;
    out = TakeResult();
    return true;
}

void MySqlConnection::SetAutocommit(bool on) {
    CloseCursor();
    if (mysql_autocommit(db_, on ? 1 : 0)) Throw();
    autocommit_ = on;
}

bool MySqlConnection::InTransaction() {
    unsigned int status = 0;
    mariadb_get_infov(db_, MARIADB_CONNECTION_SERVER_STATUS, &status);
    return (status & SERVER_STATUS_IN_TRANS) != 0;
}

void MySqlConnection::Commit() {
    CloseCursor();
    if (mysql_commit(db_)) Throw();
}

void MySqlConnection::Rollback() {
    CloseCursor();
    if (mysql_rollback(db_)) Throw();
}

std::vector<Row> MySqlConnection::Query(const std::string& sql) {
    CloseCursor();
    if (mysql_real_query(db_, sql.data(), static_cast<unsigned long>(sql.size()))) Throw();
    std::vector<Row> rows;
    MYSQL_RES* res = mysql_store_result(db_);
    if (!res) {
        if (mysql_field_count(db_) > 0) Throw();
        return rows;
    }
    const unsigned n = mysql_num_fields(res);
    while (MYSQL_ROW r = mysql_fetch_row(res)) {
        const unsigned long* lengths = mysql_fetch_lengths(res);
        Row row(n);
        for (unsigned i = 0; i < n; ++i) {
            row[i].null = r[i] == nullptr;
            if (r[i]) row[i].text.assign(r[i], lengths[i]);
        }
        rows.push_back(std::move(row));
    }
    mysql_free_result(res);
    while (mysql_more_results(db_) && mysql_next_result(db_) == 0) {
        if (MYSQL_RES* extra = mysql_store_result(db_)) mysql_free_result(extra);
    }
    return rows;
}

std::string MySqlConnection::Literal(const std::string& value) const {
    std::string out(value.size() * 2 + 1, '\0');
    const unsigned long len = mysql_real_escape_string(db_, out.data(), value.data(), static_cast<unsigned long>(value.size()));
    out.resize(len);
    return "'" + out + "'";
}

std::string MySqlConnection::Ident(const std::string& name) const { return Narrow(QuoteIdentifier(Widen(name), Dialect::MySql)); }

std::string MySqlConnection::CurrentSchema() {
    const auto rows = Query("SELECT DATABASE()");
    return rows.empty() ? std::string() : Str(rows[0][0]);
}

void MySqlConnection::UseSchema(const std::string& schema) {
    CloseCursor();
    if (mysql_select_db(db_, schema.c_str())) Throw();
}

std::vector<std::string> MySqlConnection::Schemas() {
    std::vector<std::string> out;
    for (const Row& r : Query("SELECT SCHEMA_NAME FROM information_schema.SCHEMATA ORDER BY SCHEMA_NAME")) out.push_back(Str(r[0]));
    return out;
}

std::vector<ObjectInfo> MySqlConnection::Objects(const std::string& schema) {
    std::vector<ObjectInfo> out;
    const std::string s = Literal(schema);
    for (const Row& r : Query("SELECT TABLE_NAME, TABLE_TYPE FROM information_schema.TABLES WHERE TABLE_SCHEMA = " + s +
                              " ORDER BY TABLE_NAME"))
        out.push_back({schema, Str(r[0]), Str(r[1]).find("VIEW") != std::string::npos ? ObjectType::View : ObjectType::Table, {}});
    for (const Row& r : Query("SELECT ROUTINE_NAME, ROUTINE_TYPE, DTD_IDENTIFIER FROM information_schema.ROUTINES "
                              "WHERE ROUTINE_SCHEMA = " + s + " ORDER BY ROUTINE_NAME"))
        out.push_back({schema, Str(r[0]), Str(r[1]) == "FUNCTION" ? ObjectType::Function : ObjectType::Procedure, Str(r[2])});
    for (const Row& r : Query("SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE FROM information_schema.TRIGGERS "
                              "WHERE TRIGGER_SCHEMA = " + s + " ORDER BY TRIGGER_NAME"))
        out.push_back({schema, Str(r[0]), ObjectType::Trigger, Str(r[1])});
    // Events are code too (issue #17); the detail is the schedule's kind, as SHOW EVENTS has it.
    for (const Row& r : Query("SELECT EVENT_NAME, EVENT_TYPE FROM information_schema.EVENTS WHERE EVENT_SCHEMA = " + s +
                              " ORDER BY EVENT_NAME"))
        out.push_back({schema, Str(r[0]), ObjectType::Event, Str(r[1])});
    return out;
}

std::vector<ColumnInfo> MySqlConnection::TableColumns(const std::string& schema, const std::string& table) {
    std::vector<ColumnInfo> out;
    for (const Row& r : Query("SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, COLUMN_DEFAULT, COLUMN_KEY, EXTRA, "
                              "COLUMN_COMMENT FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = " + Literal(schema) +
                              " AND TABLE_NAME = " + Literal(table) + " ORDER BY ORDINAL_POSITION")) {
        ColumnInfo c;
        c.name = Str(r[0]);
        c.type = Str(r[1]);
        c.nullable = Str(r[2]) == "YES";
        c.defaultIsNull = r[3].null;
        c.defaultValue = Str(r[3]);
        c.key = Str(r[4]);
        c.extra = Str(r[5]);
        c.comment = Str(r[6]);
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<IndexInfo> MySqlConnection::TableIndexes(const std::string& schema, const std::string& table) {
    std::vector<IndexInfo> out;
    for (const Row& r :
         Query("SELECT INDEX_NAME, MIN(NON_UNIQUE), GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR ', '), "
               "MIN(INDEX_TYPE) FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = " + Literal(schema) +
               " AND TABLE_NAME = " + Literal(table) +
               " GROUP BY INDEX_NAME ORDER BY INDEX_NAME = 'PRIMARY' DESC, INDEX_NAME")) {
        IndexInfo i;
        i.name = Str(r[0]);
        i.unique = Str(r[1]) == "0";
        i.columns = Str(r[2]);
        i.type = Str(r[3]);
        i.primary = i.name == "PRIMARY";
        out.push_back(std::move(i));
    }
    return out;
}

std::string MySqlConnection::Ddl(const ObjectInfo& o) {
    const char* what = "TABLE";
    size_t column = 1;
    switch (o.type) {
        case ObjectType::Table: break;
        case ObjectType::View: what = "VIEW"; break;
        case ObjectType::Procedure: what = "PROCEDURE"; column = 2; break;
        case ObjectType::Function: what = "FUNCTION"; column = 2; break;
        case ObjectType::Trigger: what = "TRIGGER"; column = 2; break;
        case ObjectType::Event: what = "EVENT"; column = 3; break;
        default: return {};  // indexes are part of their table's DDL; the rest are Oracle's
    }
    const auto rows = Query(std::string("SHOW CREATE ") + what + " " + Ident(o.schema) + "." + Ident(o.name));
    if (rows.empty() || rows[0].size() <= column) return {};
    return Str(rows[0][column]);
}

std::string MySqlConnection::Source(const ObjectInfo& o, bool) {
    // Issue #17. SHOW CREATE is the server's own copy: a routine's or trigger's body exactly as
    // it was created, a view's query as MySQL rewrote it (fully qualified, backquoted - so a
    // view file only matches once it holds that form, which "Use database version" writes).
    if (!code::IsCode(o.type)) return {};
    std::string ddl;
    try {
        ddl = Ddl(o);
    } catch (const DbError& e) {
        // ER_SP_DOES_NOT_EXIST, ER_NO_SUCH_TABLE, ER_TRG_DOES_NOT_EXIST, ER_EVENT_DOES_NOT_EXIST:
        // not there is an answer, not a failure.
        if (e.code == 1305 || e.code == 1146 || e.code == 1360 || e.code == 1539) return {};
        throw;
    }
    if (ddl.empty()) return {};
    // DEFINER names an account on this server; leaving it in would make the file deploy only
    // where that account exists, and only for someone allowed to create objects as it.
    const std::string body = Narrow(code::StripDefiner(Widen(ddl)));
    if (o.type == ObjectType::View) return body + ";";
    // Routine bodies hold semicolons: the mysql client's DELIMITER convention, which the
    // editor's splitter (and Workbench, and Toad) understand.
    return "DELIMITER $$\n" + body + "$$\nDELIMITER ;";
}

std::vector<ObjectInfo> MySqlConnection::Search(const std::string& text, size_t limit) {
    std::string pattern = "%";
    for (char c : text) {
        if (c == '%' || c == '_' || c == '\\') pattern += '\\';
        pattern += c;
    }
    pattern += '%';
    const std::string p = Literal(pattern);
    // User schemas first: a search for "user" should find your users table before mysql.user.
    const std::string sql =
        "SELECT s, n, t, d FROM ("
        " SELECT TABLE_SCHEMA s, TABLE_NAME n, TABLE_TYPE t, '' d FROM information_schema.TABLES WHERE TABLE_NAME LIKE " + p +
        " UNION ALL SELECT ROUTINE_SCHEMA, ROUTINE_NAME, ROUTINE_TYPE, '' FROM information_schema.ROUTINES WHERE ROUTINE_NAME LIKE " + p +
        " UNION ALL SELECT TABLE_SCHEMA, TABLE_NAME, 'COLUMN', COLUMN_NAME FROM information_schema.COLUMNS WHERE COLUMN_NAME LIKE " + p +
        ") x ORDER BY s IN ('mysql', 'sys', 'performance_schema', 'information_schema'), t = 'COLUMN', s, n, d LIMIT " +
        std::to_string(limit);
    std::vector<ObjectInfo> out;
    for (const Row& r : Query(sql)) {
        const std::string t = Str(r[2]);
        ObjectType type = ObjectType::Table;
        if (t.find("VIEW") != std::string::npos) type = ObjectType::View;
        if (t == "PROCEDURE") type = ObjectType::Procedure;
        if (t == "FUNCTION") type = ObjectType::Function;
        out.push_back({Str(r[0]), Str(r[1]), type, Str(r[3])});
    }
    return out;
}

// --- schema browser tabs (issue #34) ---------------------------------------------------------
//
// information_schema shows only what the login has some privilege on, so a grant list or a
// "used by" search can be partial for an ordinary account; that is the server's rule, not a
// gap here. MySQL 8 caches TABLES' row counts and sizes (information_schema_stats_expiry,
// a day by default): ANALYZE TABLE refreshes them.

namespace {

// The columns of a foreign key (or, with `referenced`, the columns it points at), in order.
std::string KeyColumns(bool referenced) {
    return std::string("(SELECT GROUP_CONCAT(k.") + (referenced ? "REFERENCED_COLUMN_NAME" : "COLUMN_NAME") +
           " ORDER BY k.ORDINAL_POSITION SEPARATOR ', ') FROM information_schema.KEY_COLUMN_USAGE k"
           " WHERE k.CONSTRAINT_SCHEMA = rc.CONSTRAINT_SCHEMA AND k.TABLE_NAME = rc.TABLE_NAME"
           " AND k.CONSTRAINT_NAME = rc.CONSTRAINT_NAME)";
}

}  // namespace

std::vector<DetailQuery> MySqlConnection::DetailQueries(const ObjectInfo& o, DetailTab tab) {
    const std::string S = Literal(o.schema), N = Literal(o.name);
    const std::string routine = Literal(o.type == ObjectType::Function ? "FUNCTION" : "PROCEDURE");
    auto one = [](std::string sql) { return std::vector<DetailQuery>{{std::move(sql)}}; };
    switch (tab) {
        case DetailTab::Constraints: {
            // CHECK_CONSTRAINTS is MySQL 8.0.16+ and MariaDB 10.2+; older servers get the
            // keys without the check conditions.
            auto sql = [&](bool checks) {
                return std::string("SELECT tc.CONSTRAINT_NAME `Constraint`, tc.CONSTRAINT_TYPE `Type`,"
                                   " (SELECT GROUP_CONCAT(k.COLUMN_NAME ORDER BY k.ORDINAL_POSITION SEPARATOR ', ')"
                                   "   FROM information_schema.KEY_COLUMN_USAGE k WHERE k.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA"
                                   "   AND k.TABLE_NAME = tc.TABLE_NAME AND k.CONSTRAINT_NAME = tc.CONSTRAINT_NAME) `Columns`, ") +
                       (checks ? "cc.CHECK_CLAUSE" : "NULL") +
                       " `Condition`,"
                       " (SELECT CONCAT(rc.UNIQUE_CONSTRAINT_SCHEMA, '.', rc.REFERENCED_TABLE_NAME)"
                       "   FROM information_schema.REFERENTIAL_CONSTRAINTS rc WHERE rc.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA"
                       "   AND rc.TABLE_NAME = tc.TABLE_NAME AND rc.CONSTRAINT_NAME = tc.CONSTRAINT_NAME) `References`"
                       " FROM information_schema.TABLE_CONSTRAINTS tc" +
                       (checks ? " LEFT JOIN information_schema.CHECK_CONSTRAINTS cc ON tc.CONSTRAINT_TYPE = 'CHECK'"
                                 " AND cc.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA AND cc.CONSTRAINT_NAME = tc.CONSTRAINT_NAME"
                               : "") +
                       " WHERE tc.TABLE_SCHEMA = " + S + " AND tc.TABLE_NAME = " + N +
                       " ORDER BY FIELD(tc.CONSTRAINT_TYPE, 'PRIMARY KEY', 'UNIQUE', 'FOREIGN KEY', 'CHECK'), tc.CONSTRAINT_NAME";
            };
            return {{sql(true)}, {sql(false)}};
        }

        case DetailTab::Referential: {
            // Columns is always this table's side, Their columns the other table's.
            DetailQuery q;
            q.sql = "SELECT 'References' `Direction`, rc.CONSTRAINT_NAME `Constraint`, " + KeyColumns(false) +
                    " `Columns`, rc.UNIQUE_CONSTRAINT_SCHEMA `Schema`, rc.REFERENCED_TABLE_NAME `Table`, " + KeyColumns(true) +
                    " `Their columns`, rc.UPDATE_RULE `On update`, rc.DELETE_RULE `On delete`"
                    " FROM information_schema.REFERENTIAL_CONSTRAINTS rc WHERE rc.CONSTRAINT_SCHEMA = " + S +
                    " AND rc.TABLE_NAME = " + N +
                    " UNION ALL SELECT 'Referenced by', rc.CONSTRAINT_NAME, " + KeyColumns(true) +
                    ", rc.CONSTRAINT_SCHEMA, rc.TABLE_NAME, " + KeyColumns(false) + ", rc.UPDATE_RULE, rc.DELETE_RULE"
                    " FROM information_schema.REFERENTIAL_CONSTRAINTS rc WHERE rc.UNIQUE_CONSTRAINT_SCHEMA = " + S +
                    " AND rc.REFERENCED_TABLE_NAME = " + N + " ORDER BY 1 DESC, 4, 5, 2";
            q.schemaColumn = 3;
            q.nameColumn = 4;
            return {q};
        }

        case DetailTab::Triggers: {
            DetailQuery q;
            q.sql = "SELECT TRIGGER_SCHEMA `Schema`, TRIGGER_NAME `Trigger`, ACTION_TIMING `Timing`, EVENT_MANIPULATION `Event`,"
                    " ACTION_ORDER `Order`, DEFINER `Definer`, CREATED `Created` FROM information_schema.TRIGGERS"
                    " WHERE EVENT_OBJECT_SCHEMA = " + S + " AND EVENT_OBJECT_TABLE = " + N +
                    " ORDER BY ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORDER";
            q.schemaColumn = 0;
            q.nameColumn = 1;
            q.linkType = ObjectType::Trigger;
            return {q};
        }

        case DetailTab::Partitions:
            return one("SELECT PARTITION_ORDINAL_POSITION `#`, PARTITION_NAME `Partition`, SUBPARTITION_NAME `Subpartition`,"
                       " PARTITION_METHOD `Method`, PARTITION_EXPRESSION `Expression`, PARTITION_DESCRIPTION `Values`,"
                       " TABLE_ROWS `Rows`, ROUND(DATA_LENGTH / 1048576, 2) `Data (MB)`, ROUND(INDEX_LENGTH / 1048576, 2) `Index (MB)`,"
                       " CREATE_TIME `Created`, PARTITION_COMMENT `Comment` FROM information_schema.PARTITIONS"
                       " WHERE TABLE_SCHEMA = " + S + " AND TABLE_NAME = " + N + " AND PARTITION_NAME IS NOT NULL"
                       " ORDER BY PARTITION_ORDINAL_POSITION, SUBPARTITION_ORDINAL_POSITION");

        case DetailTab::Statistics:
            return one("SELECT ENGINE `Engine`, ROW_FORMAT `Row format`, TABLE_ROWS `Rows (estimate)`,"
                       " AVG_ROW_LENGTH `Average row length`, ROUND(DATA_LENGTH / 1048576, 2) `Data size (MB)`,"
                       " ROUND(INDEX_LENGTH / 1048576, 2) `Index size (MB)`, ROUND(DATA_FREE / 1048576, 2) `Free space (MB)`,"
                       " ROUND((DATA_LENGTH + INDEX_LENGTH) / 1048576, 2) `Total size (MB)`, AUTO_INCREMENT `Next auto-increment`,"
                       " CREATE_TIME `Created`, UPDATE_TIME `Last updated`, CHECK_TIME `Last checked`,"
                       " TABLE_COLLATION `Collation`, CREATE_OPTIONS `Options`, TABLE_COMMENT `Comment`"
                       " FROM information_schema.TABLES WHERE TABLE_SCHEMA = " + S + " AND TABLE_NAME = " + N);

        case DetailTab::Grants: {
            if (o.type == ObjectType::Procedure || o.type == ObjectType::Function) {
                // Routine grants are only in mysql.procs_priv, which needs SELECT on the mysql
                // schema; without it, the schema-wide EXECUTE grants are what can be shown.
                const std::string schemaWide =
                    "SELECT GRANTEE `Grantee`, PRIVILEGE_TYPE `Privilege`, 'whole schema' `On`, IS_GRANTABLE `Grantable`"
                    " FROM information_schema.SCHEMA_PRIVILEGES WHERE TABLE_SCHEMA = " + S +
                    " AND PRIVILEGE_TYPE IN ('EXECUTE', 'ALTER ROUTINE')";
                return {{"SELECT CONCAT('''', User, '''@''', Host, '''') `Grantee`, Proc_priv `Privilege`, 'routine' `On`,"
                         " Grantor `Grantor` FROM mysql.procs_priv WHERE Db = " + S + " AND Routine_name = " + N +
                         " AND Routine_type = " + routine + " UNION ALL SELECT GRANTEE, PRIVILEGE_TYPE, 'whole schema', NULL"
                         " FROM information_schema.SCHEMA_PRIVILEGES WHERE TABLE_SCHEMA = " + S +
                         " AND PRIVILEGE_TYPE IN ('EXECUTE', 'ALTER ROUTINE') ORDER BY 1, 3, 2"},
                        {schemaWide + " ORDER BY 1, 2"}};
            }
            return one("SELECT GRANTEE `Grantee`, PRIVILEGE_TYPE `Privilege`, 'table' `On`, IS_GRANTABLE `Grantable`"
                       " FROM information_schema.TABLE_PRIVILEGES WHERE TABLE_SCHEMA = " + S + " AND TABLE_NAME = " + N +
                       " UNION ALL SELECT GRANTEE, PRIVILEGE_TYPE, CONCAT('column ', COLUMN_NAME), IS_GRANTABLE"
                       " FROM information_schema.COLUMN_PRIVILEGES WHERE TABLE_SCHEMA = " + S + " AND TABLE_NAME = " + N +
                       " UNION ALL SELECT GRANTEE, PRIVILEGE_TYPE, 'whole schema', IS_GRANTABLE"
                       " FROM information_schema.SCHEMA_PRIVILEGES WHERE TABLE_SCHEMA = " + S + " ORDER BY 1, 3, 2");
        }

        case DetailTab::UsedBy: {
            // MySQL keeps no dependency catalog, so this is a search of the stored definitions
            // for the name: it can list an object that only mentions it in a comment or a
            // longer name. Views are stored rewritten with every name backquoted, so for them
            // the backquoted form is searched, which is exact.
            std::string plain = "%";
            for (char c : o.name) {
                if (c == '%' || c == '_' || c == '\\') plain += '\\';
                plain += c;
            }
            const std::string quoted = Literal("%`" + plain.substr(1) + "`%");
            const std::string p = Literal(plain + "%");
            DetailQuery q;
            q.sql = "SELECT TABLE_SCHEMA `Schema`, TABLE_NAME `Object`, 'VIEW' `Type` FROM information_schema.VIEWS"
                    " WHERE VIEW_DEFINITION LIKE " + quoted + " AND NOT (TABLE_SCHEMA = " + S + " AND TABLE_NAME = " + N + ")"
                    " UNION ALL SELECT ROUTINE_SCHEMA, ROUTINE_NAME, ROUTINE_TYPE FROM information_schema.ROUTINES"
                    " WHERE ROUTINE_DEFINITION LIKE " + p + " AND NOT (ROUTINE_SCHEMA = " + S + " AND ROUTINE_NAME = " + N + ")"
                    " UNION ALL SELECT TRIGGER_SCHEMA, TRIGGER_NAME, 'TRIGGER' FROM information_schema.TRIGGERS"
                    " WHERE ACTION_STATEMENT LIKE " + p +
                    " UNION ALL SELECT EVENT_SCHEMA, EVENT_NAME, 'EVENT' FROM information_schema.EVENTS"
                    " WHERE EVENT_DEFINITION LIKE " + p + " ORDER BY 3, 1, 2";
            q.schemaColumn = 0;
            q.nameColumn = 1;
            q.typeColumn = 2;
            return {q};
        }

        case DetailTab::Arguments:
            return one("SELECT ORDINAL_POSITION `#`, IFNULL(PARAMETER_NAME, '(return)') `Argument`,"
                       " IFNULL(PARAMETER_MODE, 'RETURN') `Mode`, DTD_IDENTIFIER `Type` FROM information_schema.PARAMETERS"
                       " WHERE SPECIFIC_SCHEMA = " + S + " AND SPECIFIC_NAME = " + N + " AND ROUTINE_TYPE = " + routine +
                       " ORDER BY ORDINAL_POSITION");

        case DetailTab::Properties:
            switch (o.type) {
                case ObjectType::View:
                    return one("SELECT CHECK_OPTION `Check option`, IS_UPDATABLE `Updatable`, DEFINER `Definer`,"
                               " SECURITY_TYPE `Security`, CHARACTER_SET_CLIENT `Client character set`,"
                               " COLLATION_CONNECTION `Connection collation` FROM information_schema.VIEWS"
                               " WHERE TABLE_SCHEMA = " + S + " AND TABLE_NAME = " + N);
                case ObjectType::Trigger:
                    return one("SELECT CONCAT(EVENT_OBJECT_SCHEMA, '.', EVENT_OBJECT_TABLE) `On`, ACTION_TIMING `Timing`,"
                               " EVENT_MANIPULATION `Event`, ACTION_ORDER `Order`, ACTION_ORIENTATION `For each`,"
                               " DEFINER `Definer`, CREATED `Created`, SQL_MODE `SQL mode`,"
                               " CHARACTER_SET_CLIENT `Client character set`, COLLATION_CONNECTION `Connection collation`"
                               " FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = " + S + " AND TRIGGER_NAME = " + N);
                case ObjectType::Event:
                    return one("SELECT EVENT_TYPE `Schedule`, EXECUTE_AT `Runs at`, CONCAT(INTERVAL_VALUE, ' ', INTERVAL_FIELD) `Every`,"
                               " STARTS `Starts`, ENDS `Ends`, STATUS `Status`, ON_COMPLETION `On completion`,"
                               " LAST_EXECUTED `Last run`, DEFINER `Definer`, TIME_ZONE `Time zone`, CREATED `Created`,"
                               " LAST_ALTERED `Last altered`, SQL_MODE `SQL mode`, EVENT_COMMENT `Comment`"
                               " FROM information_schema.EVENTS WHERE EVENT_SCHEMA = " + S + " AND EVENT_NAME = " + N);
                default:
                    return one("SELECT ROUTINE_TYPE `Type`, DTD_IDENTIFIER `Returns`, IS_DETERMINISTIC `Deterministic`,"
                               " SQL_DATA_ACCESS `Data access`, SECURITY_TYPE `Security`, DEFINER `Definer`, CREATED `Created`,"
                               " LAST_ALTERED `Last altered`, SQL_MODE `SQL mode`, ROUTINE_COMMENT `Comment`,"
                               " CHARACTER_SET_CLIENT `Client character set`, COLLATION_CONNECTION `Connection collation`,"
                               " DATABASE_COLLATION `Database collation` FROM information_schema.ROUTINES"
                               " WHERE ROUTINE_SCHEMA = " + S + " AND ROUTINE_NAME = " + N + " AND ROUTINE_TYPE = " + routine);
            }

        default: return {};
    }
}

// Issue #48. Without the PROCESS privilege MySQL shows a login only its own threads and
// transactions, which is still the right answer for that login, so no error to explain.
std::vector<DetailQuery> MySqlConnection::MonitorQueries(MonitorView view) {
    // Issue #56: "This app" marks this process's own connections (their harborfell_instance
    // attribute); the monitor's own connection, busy running this very query, is left out.
    const std::string mine = "(SELECT 'Yes' FROM performance_schema.session_connect_attrs a WHERE a.PROCESSLIST_ID = %"
                             " AND a.ATTR_NAME = 'harborfell_instance' AND a.ATTR_VALUE = " + ThisAppTagLiteral() + " LIMIT 1)";
    auto mineOf = [&](const std::string& id) {
        std::string s = mine;
        s.replace(s.find('%'), 1, id);
        return s;
    };
    if (view == MonitorView::TopSql) {
        // Issue #96: performance_schema's statement digests - each statement shape, its
        // literals made "?", with totals since the server started (or the table was truncated).
        // Timers are in picoseconds. QUERY_SAMPLE_TEXT (8.0.3) is one real statement of the
        // shape, which is what Open in editor wants; SUM_CPU_TIME came with 8.0.28. MariaDB
        // and 5.7 have neither, so each falls back to less. MySQL keeps no buffer gets; rows
        // examined is the nearest figure of work done.
        const std::string head = "SELECT d.SCHEMA_NAME `Schema`, d.COUNT_STAR `Executions`,"
                                 " ROUND(d.SUM_TIMER_WAIT / 1e12, 3) `Elapsed (s)`, ";
        const std::string mid = "ROUND(d.AVG_TIMER_WAIT / 1e9, 3) `Per run (ms)`, d.SUM_ROWS_EXAMINED `Rows examined`,"
                                " d.SUM_ROWS_SENT `Rows sent`, d.SUM_NO_INDEX_USED `Without an index`, d.LAST_SEEN `Last run`, ";
        const std::string tail = " FROM performance_schema.events_statements_summary_by_digest d WHERE d.DIGEST_TEXT IS NOT NULL"
                                 " ORDER BY d.SUM_TIMER_WAIT DESC LIMIT 200";
        return {{head + "ROUND(d.SUM_CPU_TIME / 1e12, 3) `CPU (s)`, " + mid +
                 "COALESCE(d.QUERY_SAMPLE_TEXT, d.DIGEST_TEXT) `Statement`, d.DIGEST_TEXT `Pattern`" + tail},
                {head + mid + "COALESCE(d.QUERY_SAMPLE_TEXT, d.DIGEST_TEXT) `Statement`, d.DIGEST_TEXT `Pattern`" + tail},
                {head + mid + "d.DIGEST_TEXT `Statement`" + tail}};
    }
    if (view == MonitorView::Sessions) {
        // Working sessions first; idle ("Sleep") ones after, longest idle last. Without
        // performance_schema (or the right to read it) the second, and SHOW as a last resort.
        const std::string columns = "p.ID `Id`, p.USER `User`, ";
        const std::string rest = "p.COMMAND `Command`, p.TIME `Seconds`, p.STATE `State`, p.INFO `Statement`,"
                                 " p.HOST `Host`, p.DB `Database`"
                                 " FROM information_schema.PROCESSLIST p WHERE p.ID <> CONNECTION_ID()"
                                 " ORDER BY p.COMMAND = 'Sleep', p.TIME DESC, p.ID";
        std::vector<DetailQuery> q = {{"SELECT " + columns + mineOf("p.ID") + " `This app`, " + rest},
                                      {"SELECT " + columns + rest},
                                      {"SHOW FULL PROCESSLIST"}};
        for (DetailQuery& d : q) d.sessionColumn = 0;  // issue #59: the id KILL takes
        return q;
    }
    // MySQL 8 moved InnoDB's locks to performance_schema and dropped INNODB_LOCKS; MariaDB and
    // MySQL 5.7 still have only the information_schema tables. Those list a lock only while
    // someone waits for it, so the fallback is per transaction instead - every open
    // transaction, what it holds, and the lock and session it waits for - which also answers
    // "who has left a transaction open". The last resort is the transactions alone.
    DetailQuery data;  // MySQL 8
    data.sql = "SELECT t.PROCESSLIST_ID `Session`, t.PROCESSLIST_USER `User`, " + mineOf("t.PROCESSLIST_ID") +
               " `This app`, l.OBJECT_SCHEMA `Schema`,"
               " l.OBJECT_NAME `Table`, l.INDEX_NAME `Index`, l.LOCK_TYPE `Lock`, l.LOCK_MODE `Mode`,"
               " l.LOCK_STATUS `Status`, l.LOCK_DATA `Rows`, bt.PROCESSLIST_ID `Blocked by`"
               " FROM performance_schema.data_locks l"
               " LEFT JOIN performance_schema.threads t ON t.THREAD_ID = l.THREAD_ID"
               " LEFT JOIN performance_schema.data_lock_waits w ON w.REQUESTING_ENGINE_LOCK_ID = l.ENGINE_LOCK_ID"
               " LEFT JOIN performance_schema.threads bt ON bt.THREAD_ID = w.BLOCKING_THREAD_ID"
               " ORDER BY l.LOCK_STATUS = 'WAITING' DESC, t.PROCESSLIST_ID, l.OBJECT_SCHEMA, l.OBJECT_NAME";
    data.schemaColumn = 3;
    data.nameColumn = 4;
    data.sessionColumn = 0;  // issue #59: every lock query leads with the connection id
    const std::string transactions =
        "SELECT t.trx_mysql_thread_id `Session`, p.USER `User`, t.trx_state `State`, t.trx_started `Started`,"
        " t.trx_tables_locked `Tables locked`, t.trx_rows_locked `Rows locked`, ";
    std::vector<DetailQuery> q = {data,
            {transactions +
             "l.lock_table `Waiting for`, l.lock_mode `Mode wanted`, b.trx_mysql_thread_id `Blocked by`, t.trx_query `Statement`"
             " FROM information_schema.INNODB_TRX t"
             " LEFT JOIN information_schema.PROCESSLIST p ON p.ID = t.trx_mysql_thread_id"
             " LEFT JOIN information_schema.INNODB_LOCK_WAITS w ON w.requesting_trx_id = t.trx_id"
             " LEFT JOIN information_schema.INNODB_LOCKS l ON l.lock_id = w.requested_lock_id"
             " LEFT JOIN information_schema.INNODB_TRX b ON b.trx_id = w.blocking_trx_id"
             " ORDER BY w.blocking_trx_id IS NULL, t.trx_started"},
            {transactions +
             "t.trx_query `Statement`"
             " FROM information_schema.INNODB_TRX t"
             " LEFT JOIN information_schema.PROCESSLIST p ON p.ID = t.trx_mysql_thread_id ORDER BY t.trx_started"}};
    for (DetailQuery& d : q) d.sessionColumn = 0;
    return q;
}

}  // namespace sqc
