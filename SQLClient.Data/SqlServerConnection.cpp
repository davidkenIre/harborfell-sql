#include "SqlServerConnection.h"

#include <windows.h>

#include <sql.h>
#include <sqlext.h>

#include <algorithm>
#include <cwctype>
#include <utility>

#include "Engines.h"
#include "Text.h"
#include "ValueView.h"

namespace sqc {

namespace {

bool Ok(SQLRETURN rc) { return rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO; }

// The driver prefixes every message with the layers it passed through -
// "[Microsoft][ODBC Driver 18 for SQL Server][SQL Server]Invalid object name 'x'." - which says
// nothing to a user who already knows they are on SQL Server.
std::string Clean(std::string m) {
    while (!m.empty() && m.front() == '[') {
        const size_t end = m.find(']');
        if (end == std::string::npos) break;
        m.erase(0, end + 1);
    }
    while (!m.empty() && (m.back() == '\n' || m.back() == '\r' || m.back() == ' ')) m.pop_back();
    return m;
}

struct Diag {
    std::string state;
    int native = 0;
    std::string message;
};

std::vector<Diag> Diagnostics(SQLSMALLINT type, SQLHANDLE handle) {
    std::vector<Diag> out;
    if (!handle) return out;
    for (SQLSMALLINT i = 1; i < 100; ++i) {
        SQLWCHAR state[6] = {};
        SQLINTEGER native = 0;
        SQLWCHAR message[4096] = {};
        SQLSMALLINT length = 0;
        if (!Ok(SQLGetDiagRecW(type, handle, i, state, &native, message, static_cast<SQLSMALLINT>(std::size(message)), &length)))
            break;
        Diag d;
        d.state = Narrow(reinterpret_cast<const wchar_t*>(state));
        d.native = native;
        const size_t n = std::min<size_t>(length < 0 ? 0 : static_cast<size_t>(length), std::size(message) - 1);
        d.message = Clean(Narrow(std::wstring_view(reinterpret_cast<const wchar_t*>(message), n)));
        out.push_back(std::move(d));
    }
    return out;
}

// Informational messages are SQLSTATE class 01; PRINT and RAISERROR below severity 11 are
// 01000. The ones every connect and USE produce (5701 database context, 5703 language) are not
// anything the user wrote.
bool IsOutput(const Diag& d) { return d.state == "01000" && d.native != 5701 && d.native != 5703; }

[[noreturn]] void ThrowDiagnostics(const std::vector<Diag>& diags, const char* fallback) {
    std::string message;
    int code = 0;
    std::string state;
    for (const Diag& d : diags) {
        if (d.state.rfind("01", 0) == 0) continue;  // warnings and PRINT, not the error
        if (message.find(d.message) != std::string::npos) continue;
        if (!message.empty()) message += "\n";
        message += d.message;
        if (state.empty()) {
            state = d.state;
            code = d.native;
        }
    }
    throw DbError(message.empty() ? fallback : message, code, state);
}

std::string Upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string Trim(std::string s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::string Str(const Cell& c) { return c.null ? std::string() : c.text; }

// T-SQL literals are N'...', so a name or value outside the database's code page survives.
std::string Literal(const std::string& value) {
    std::string out = "N'";
    for (char c : value) {
        out += c;
        if (c == '\'') out += c;
    }
    return out + "'";
}

std::string Ident(const std::string& name) {
    std::string out = "[";
    for (char c : name) {
        out += c;
        if (c == ']') out += c;
    }
    return out + "]";
}

std::string Qualified(const std::string& schema, const std::string& name) { return Ident(schema) + "." + Ident(name); }
std::string ObjectId(const std::string& schema, const std::string& name) {
    return "OBJECT_ID(" + Literal(Qualified(schema, name)) + ")";
}

// A connection-string value in braces, a "}" doubled: then nothing in a password - ";", "=",
// "{" - can end it early or add an attribute.
std::wstring Braced(const std::wstring& value) {
    std::wstring out = L"{";
    for (wchar_t c : value) {
        out += c;
        if (c == L'}') out += c;
    }
    return out + L"}";
}

// SQL Server keeps a default as written in its CREATE, wrapped in parentheses: ((0)),
// (getdate()), (N'x'). The browser shows it bare, as the other engines do.
std::string StripParens(std::string s) {
    while (s.size() >= 2 && s.front() == '(' && s.back() == ')') {
        int depth = 0;
        bool wraps = true;
        for (size_t i = 0; i < s.size() && wraps; ++i) {
            if (s[i] == '(') ++depth;
            if (s[i] == ')' && --depth == 0 && i + 1 < s.size()) wraps = false;
        }
        if (!wraps) break;
        s = s.substr(1, s.size() - 2);
    }
    return s;
}

// The newest "ODBC Driver NN for SQL Server" installed. The older "SQL Server" and "SQL Server
// Native Client" drivers are left alone: the first predates TLS 1.2 and the second is
// unsupported, so a connect through either would fail in ways harder to explain than "install
// the driver".
std::wstring FindDriver(SQLHENV env) {
    std::wstring best;
    int bestVersion = -1;
    SQLWCHAR description[256];
    SQLWCHAR attributes[2048];
    SQLSMALLINT dl = 0, al = 0;
    SQLUSMALLINT direction = SQL_FETCH_FIRST;
    while (Ok(SQLDriversW(env, direction, description, static_cast<SQLSMALLINT>(std::size(description)), &dl, attributes,
                          static_cast<SQLSMALLINT>(std::size(attributes)), &al))) {
        direction = SQL_FETCH_NEXT;
        const std::wstring name(reinterpret_cast<const wchar_t*>(description));
        const std::wstring prefix = L"ODBC Driver ", suffix = L" for SQL Server";
        if (name.size() > prefix.size() + suffix.size() && name.rfind(prefix, 0) == 0 &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const int version = _wtoi(name.c_str() + prefix.size());
            if (version > bestVersion) {
                bestVersion = version;
                best = name;
            }
        }
    }
    return best;
}

bool IsNumericType(SQLSMALLINT t) {
    switch (t) {
        case SQL_NUMERIC:
        case SQL_DECIMAL:
        case SQL_INTEGER:
        case SQL_SMALLINT:
        case SQL_FLOAT:
        case SQL_REAL:
        case SQL_DOUBLE:
        case SQL_BIGINT:
        case SQL_TINYINT:
        case SQL_BIT: return true;
        default: return false;
    }
}

bool IsBinaryType(SQLSMALLINT t) { return t == SQL_BINARY || t == SQL_VARBINARY || t == SQL_LONGVARBINARY; }

ObjectType TypeOf(const std::string& code, bool& known) {
    known = true;
    const std::string t = Trim(code);
    if (t == "U" || t == "COLUMN") return ObjectType::Table;
    if (t == "V") return ObjectType::View;
    if (t == "P" || t == "PC") return ObjectType::Procedure;
    if (t == "FN" || t == "IF" || t == "TF" || t == "FS" || t == "FT") return ObjectType::Function;
    if (t == "TR") return ObjectType::Trigger;
    if (t == "SO") return ObjectType::Sequence;
    if (t == "IX") return ObjectType::Index;
    known = false;
    return ObjectType::Table;
}

constexpr const char* kObjectTypes = "('U', 'V', 'P', 'PC', 'FN', 'IF', 'TF', 'FS', 'FT', 'TR', 'SO')";
constexpr size_t kMaxOutputLines = 10000;

// The columns of an index, quoted, in key order - "[a], [b] DESC" - or its included ones.
// FOR XML PATH rather than STRING_AGG, which is SQL Server 2017's: this reads on 2008 too.
std::string IndexColumns(const char* indexAlias, bool included) {
    return std::string("STUFF((SELECT ', ' + QUOTENAME(c.name)") +
           (included ? "" : " + CASE WHEN ic.is_descending_key = 1 THEN ' DESC' ELSE '' END") +
           " FROM sys.index_columns ic JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id"
           " WHERE ic.object_id = " + indexAlias + ".object_id AND ic.index_id = " + indexAlias + ".index_id AND " +
           (included ? "ic.is_included_column = 1 ORDER BY ic.index_column_id"
                     : "ic.is_included_column = 0 ORDER BY ic.key_ordinal, ic.index_column_id") +
           " FOR XML PATH(''), TYPE).value('.', 'nvarchar(max)'), 1, 2, '')";
}

}  // namespace

// --- cursor ------------------------------------------------------------------------------------

class SqlServerCursor final : public Cursor {
public:
    SqlServerCursor(SqlServerConnection& owner, SQLHSTMT stmt, SQLSMALLINT count) : owner_(&owner), stmt_(stmt) {
        for (SQLUSMALLINT i = 1; i <= static_cast<SQLUSMALLINT>(count); ++i) {
            SQLWCHAR name[256] = {};
            SQLSMALLINT nameLength = 0, type = 0, digits = 0, nullable = 0;
            SQLULEN size = 0;
            SQLDescribeColW(stmt, i, name, static_cast<SQLSMALLINT>(std::size(name)), &nameLength, &type, &size, &digits, &nullable);
            SQLWCHAR typeName[128] = {};
            SQLSMALLINT typeLength = 0;
            SQLColAttributeW(stmt, i, SQL_DESC_TYPE_NAME, typeName, sizeof(typeName), &typeLength, nullptr);
            Column c;
            const size_t n = std::min<size_t>(nameLength < 0 ? 0 : static_cast<size_t>(nameLength), std::size(name) - 1);
            c.name = Narrow(std::wstring_view(reinterpret_cast<const wchar_t*>(name), n));
            c.type = Upper(Narrow(reinterpret_cast<const wchar_t*>(typeName)));
            c.numeric = IsNumericType(type);
            columns_.push_back(std::move(c));
            binary_.push_back(IsBinaryType(type));
        }
    }
    ~SqlServerCursor() override {
        if (owner_) owner_->CursorFinished(this, false);
    }

    const std::vector<Column>& Columns() const override { return columns_; }

    bool Fetch(Row& row) override {
        if (done_ || !owner_) return false;
        const SQLRETURN rc = SQLFetch(stmt_);
        if (rc == SQL_NO_DATA) {
            done_ = true;
            return false;
        }
        if (!Ok(rc)) owner_->ThrowStatement(stmt_);
        row.resize(columns_.size());
        for (size_t i = 0; i < columns_.size(); ++i) {
            Cell& cell = row[i];
            cell = Cell{};
            if (binary_[i])
                ReadBinary(static_cast<SQLUSMALLINT>(i + 1), cell);
            else
                ReadText(static_cast<SQLUSMALLINT>(i + 1), cell);
        }
        return true;
    }

    // Stops the server sending the rest: the batch ends here, as a killed MySQL query does.
    void Abandon() override {
        if (owner_ && !done_) owner_->CursorFinished(this, true);
        done_ = true;
    }

    void SetRawBinary(bool raw) override { raw_ = raw; }

    // The connection has moved on (the next result, the next statement, closing): this cursor
    // reads nothing more and must not touch its statement again.
    void Detach() {
        owner_ = nullptr;
        done_ = true;
    }

private:
    // Everything comes as UTF-16 text, converted by the driver - numbers, dates, GUIDs, XML -
    // read in pieces, so an NVARCHAR(MAX) is read whole whatever its size.
    void ReadText(SQLUSMALLINT column, Cell& cell) {
        std::wstring value;
        wchar_t buffer[4096];
        for (;;) {
            SQLLEN indicator = 0;
            const SQLRETURN rc = SQLGetData(stmt_, column, SQL_C_WCHAR, buffer, sizeof(buffer), &indicator);
            if (rc == SQL_NO_DATA) break;
            if (!Ok(rc)) owner_->ThrowStatement(stmt_);
            if (indicator == SQL_NULL_DATA) {
                cell.null = true;
                return;
            }
            const bool full = rc == SQL_SUCCESS_WITH_INFO &&
                              (indicator == SQL_NO_TOTAL || indicator >= static_cast<SQLLEN>(sizeof(buffer)));
            value.append(buffer, full ? std::size(buffer) - 1 : static_cast<size_t>(indicator) / sizeof(wchar_t));
            if (rc == SQL_SUCCESS) break;
        }
        cell.text = Narrow(value);
    }

    // Issue #97's preview: the first 64 bytes as hex, and the whole length, without reading a
    // large value through unless the driver can't say how long it is.
    void ReadBinary(SQLUSMALLINT column, Cell& cell) {
        constexpr SQLLEN kPreview = 64;
        unsigned char buffer[16384];
        std::string bytes;
        size_t total = 0;
        bool first = true;
        for (;;) {
            const SQLLEN want = raw_ || !first ? static_cast<SQLLEN>(sizeof(buffer)) : kPreview;
            SQLLEN indicator = 0;
            const SQLRETURN rc = SQLGetData(stmt_, column, SQL_C_BINARY, buffer, want, &indicator);
            if (rc == SQL_NO_DATA) break;
            if (!Ok(rc)) owner_->ThrowStatement(stmt_);
            if (indicator == SQL_NULL_DATA) {
                cell.null = true;
                return;
            }
            const bool cut = rc == SQL_SUCCESS_WITH_INFO && (indicator == SQL_NO_TOTAL || indicator > want);
            const size_t got = cut ? static_cast<size_t>(want) : static_cast<size_t>(indicator);
            if (first && !raw_ && indicator != SQL_NO_TOTAL) {
                total = static_cast<size_t>(indicator);  // the whole length, known: enough read
                bytes.assign(reinterpret_cast<const char*>(buffer), std::min<size_t>(got, kPreview));
                break;
            }
            if (raw_ || bytes.size() < static_cast<size_t>(kPreview))
                bytes.append(reinterpret_cast<const char*>(buffer),
                             raw_ ? got : std::min(got, static_cast<size_t>(kPreview) - bytes.size()));
            total += got;
            first = false;
            if (!cut) break;
        }
        cell.binary = true;
        cell.size = total;
        cell.truncated = !raw_ && total > static_cast<size_t>(kPreview);
        cell.text = raw_ ? bytes : "0x" + value::ToHex(bytes);
    }

    SqlServerConnection* owner_;
    SQLHSTMT stmt_;
    std::vector<Column> columns_;
    std::vector<bool> binary_;
    bool done_ = false;
    bool raw_ = false;
};

// --- connection --------------------------------------------------------------------------------

SqlServerConnection::SqlServerConnection(const ConnectionProfile& profile) : profile_(profile) {
    auto release = [this] {
        if (dbc_) SQLFreeHandle(SQL_HANDLE_DBC, dbc_);
        if (env_) SQLFreeHandle(SQL_HANDLE_ENV, env_);
        dbc_ = env_ = nullptr;
    };
    if (!Ok(SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env_))) throw DbError("ODBC could not start.");
    SQLSetEnvAttr(env_, SQL_ATTR_ODBC_VERSION, reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3_80), 0);
    const std::wstring driver = FindDriver(env_);
    if (driver.empty()) {
        release();
        throw DbError("SQL Server connections need Microsoft's ODBC Driver for SQL Server (version 17 or 18), which isn't "
                      "installed on this computer. Install it from Microsoft and connect again.");
    }
    if (!Ok(SQLAllocHandle(SQL_HANDLE_DBC, env_, &dbc_))) {
        release();
        throw DbError("ODBC could not start a connection.");
    }
    SQLSetConnectAttrW(dbc_, SQL_ATTR_LOGIN_TIMEOUT, reinterpret_cast<SQLPOINTER>(15), 0);

    // A named instance (host\SQLEXPRESS) on the default port is found through SQL Browser;
    // anything else goes to the port given. tcp: keeps the driver from trying named pipes,
    // which only stalls when the server is remote.
    const int port = profile.port > 0 ? profile.port : DefaultPort(EngineKind::SqlServer);
    std::wstring server = profile.host.find(L'\\') != std::wstring::npos && port == DefaultPort(EngineKind::SqlServer)
                              ? profile.host
                              : L"tcp:" + profile.host + L"," + std::to_wstring(port);
    std::wstring cs = L"Driver={" + driver + L"};Server=" + Braced(server) + L";";
    if (!profile.schema.empty()) cs += L"Database=" + Braced(profile.schema) + L";";
    // No user: Windows authentication, as the signed-in Windows account.
    if (profile.user.empty())
        cs += L"Trusted_Connection=yes;";
    else
        cs += L"UID=" + Braced(profile.user) + L";PWD=" + Braced(profile.password) + L";";
    // Preferred encrypts without checking the certificate, as MySQL's Preferred does - most
    // servers have a self-signed one; Required checks it too. Driver 18 encrypts by default, so
    // Disabled has to say so.
    switch (profile.ssl) {
        case SslMode::Disabled: cs += L"Encrypt=no;"; break;
        case SslMode::Preferred: cs += L"Encrypt=yes;TrustServerCertificate=yes;"; break;
        case SslMode::Required: cs += L"Encrypt=yes;TrustServerCertificate=no;"; break;
    }
    cs += L"APP=" + Braced(Widen(ThisAppTag())) + L";";

    SQLWCHAR completed[1024];
    SQLSMALLINT completedLength = 0;
    const SQLRETURN rc = SQLDriverConnectW(dbc_, nullptr, reinterpret_cast<SQLWCHAR*>(cs.data()), SQL_NTS, completed,
                                           static_cast<SQLSMALLINT>(std::size(completed)), &completedLength, SQL_DRIVER_NOPROMPT);
    SecureZeroMemory(cs.data(), cs.size() * sizeof(wchar_t));
    SecureZeroMemory(completed, sizeof(completed));
    if (!Ok(rc)) {
        const auto diags = Diagnostics(SQL_HANDLE_DBC, dbc_);
        release();
        ThrowDiagnostics(diags, "SQL Server refused the connection without saying why.");
    }
    try {
        const auto rows = Query("SELECT CAST(SERVERPROPERTY('ProductVersion') AS nvarchar(128)),"
                                " CAST(SERVERPROPERTY('Edition') AS nvarchar(128))");
        version_ = "SQL Server";
        if (!rows.empty()) version_ += " " + Str(rows[0][0]) + (Str(rows[0][1]).empty() ? "" : " " + Str(rows[0][1]));
    } catch (...) {
        CloseStatement();
        SQLDisconnect(dbc_);
        release();
        throw;
    }
    output_.clear();
}

SqlServerConnection::~SqlServerConnection() {
    CloseStatement();
    if (dbc_) {
        SQLDisconnect(dbc_);
        SQLFreeHandle(SQL_HANDLE_DBC, dbc_);
    }
    if (env_) SQLFreeHandle(SQL_HANDLE_ENV, env_);
}

void SqlServerConnection::ThrowStatement(void* stmt) {
    const auto diags = Diagnostics(SQL_HANDLE_STMT, stmt);
    // PRINT before the error is often what says why: keep it.
    for (const Diag& d : diags)
        if (IsOutput(d) && output_.size() < kMaxOutputLines) output_.push_back(d.message);
    ThrowDiagnostics(diags, "SQL Server reported an error without a message.");
}

void SqlServerConnection::CollectMessages(short handleType, void* handle) {
    for (const Diag& d : Diagnostics(handleType, handle))
        if (IsOutput(d) && output_.size() < kMaxOutputLines) output_.push_back(d.message);
}

std::vector<std::string> SqlServerConnection::TakeServerOutput(bool& more) {
    more = output_.size() >= kMaxOutputLines;
    return std::exchange(output_, {});
}

void SqlServerConnection::CursorFinished(SqlServerCursor* cursor, bool abandoned) {
    if (cursor != cursor_) return;
    cursor_ = nullptr;
    if (abandoned && stmt_) {
        {
            std::lock_guard lock(stmtLock_);
            SQLCancel(stmt_);
        }
        SQLFreeStmt(stmt_, SQL_CLOSE);
        resultsEnded_ = true;
    }
}

void SqlServerConnection::CloseStatement() {
    if (cursor_) {
        cursor_->Detach();
        cursor_ = nullptr;
    }
    SQLHSTMT h = nullptr;
    {
        std::lock_guard lock(stmtLock_);
        h = stmt_;
        stmt_ = nullptr;
    }
    if (h) {
        // Results still coming are cancelled rather than read through to the end.
        if (!resultsEnded_) SQLCancel(h);
        SQLFreeHandle(SQL_HANDLE_STMT, h);
    }
    resultsEnded_ = true;
}

ExecResult SqlServerConnection::Execute(const std::string& sql) { return Run(sql, nullptr); }

ExecResult SqlServerConnection::Execute(const std::string& sql, const std::vector<BindValue>& binds) {
    return Run(sql, binds.empty() ? nullptr : &binds);
}

ExecResult SqlServerConnection::Run(const std::string& sql, const std::vector<BindValue>* binds) {
    CloseStatement();
    SQLHSTMT h = nullptr;
    if (!Ok(SQLAllocHandle(SQL_HANDLE_STMT, dbc_, &h))) ThrowDiagnostics(Diagnostics(SQL_HANDLE_DBC, dbc_), "Lost the connection.");
    {
        std::lock_guard lock(stmtLock_);
        stmt_ = h;
    }
    resultsEnded_ = false;

    // Binds (issue #87): ODBC's are "?" by position, which is how Variables finds them for
    // T-SQL; each goes as UTF-16 text with the SQL type it stands for, so ? + 1 adds.
    std::vector<std::wstring> values;
    std::vector<SQLLEN> lengths;
    if (binds) {
        values.reserve(binds->size());
        lengths.resize(binds->size());
        for (size_t i = 0; i < binds->size(); ++i) {
            const BindValue& b = (*binds)[i];
            values.push_back(Widen(b.text));
            std::wstring& v = values.back();
            SQLSMALLINT type = SQL_WVARCHAR, digits = 0;
            SQLULEN size = std::max<SQLULEN>(1, v.size());
            lengths[i] = static_cast<SQLLEN>(v.size() * sizeof(wchar_t));
            switch (b.type) {
                case BindValue::Type::Null: lengths[i] = SQL_NULL_DATA; break;
                case BindValue::Type::Number: {
                    type = SQL_DECIMAL;
                    size = 38;
                    const size_t dot = v.find(L'.');
                    digits = static_cast<SQLSMALLINT>(dot == std::wstring::npos ? 0 : std::min<size_t>(v.size() - dot - 1, 37));
                    break;
                }
                case BindValue::Type::Date:
                    type = SQL_TYPE_TIMESTAMP;
                    size = 27;
                    digits = 7;
                    break;
                case BindValue::Type::Text:
                    if (v.size() > 4000) type = SQL_WLONGVARCHAR;
                    break;
            }
            if (!Ok(SQLBindParameter(h, static_cast<SQLUSMALLINT>(i + 1), SQL_PARAM_INPUT, SQL_C_WCHAR, type, size, digits,
                                     v.data(), static_cast<SQLLEN>(v.size() * sizeof(wchar_t)), &lengths[i])))
                ThrowStatement(h);
        }
    }

    std::wstring text = Widen(sql);
    const SQLRETURN rc = SQLExecDirectW(h, reinterpret_cast<SQLWCHAR*>(text.data()), SQL_NTS);
    if (binds) SQLFreeStmt(h, SQL_RESET_PARAMS);
    if (rc == SQL_SUCCESS_WITH_INFO) CollectMessages(SQL_HANDLE_STMT, h);
    if (rc != SQL_SUCCESS && rc != SQL_SUCCESS_WITH_INFO && rc != SQL_NO_DATA) ThrowStatement(h);
    return TakeResult();
}

ExecResult SqlServerConnection::TakeResult() {
    ExecResult r;
    SQLSMALLINT columns = 0;
    if (!Ok(SQLNumResultCols(stmt_, &columns))) ThrowStatement(stmt_);
    if (columns > 0) {
        auto c = std::make_unique<SqlServerCursor>(*this, stmt_, columns);
        cursor_ = c.get();
        r.cursor = std::move(c);
    } else {
        SQLLEN count = -1;
        if (Ok(SQLRowCount(stmt_, &count))) r.affectedRows = count;
    }
    return r;
}

// A batch answers with one result per statement that has one - each row count, each result
// set - in order.
bool SqlServerConnection::NextResult(ExecResult& out) {
    if (!stmt_ || resultsEnded_) return false;
    if (cursor_) {
        cursor_->Detach();
        cursor_ = nullptr;
    }
    const SQLRETURN rc = SQLMoreResults(stmt_);
    if (rc == SQL_NO_DATA) {
        resultsEnded_ = true;
        return false;
    }
    if (rc == SQL_SUCCESS_WITH_INFO) CollectMessages(SQL_HANDLE_STMT, stmt_);
    if (!Ok(rc)) {
        resultsEnded_ = true;
        ThrowStatement(stmt_);
    }
    out = TakeResult();
    return true;
}

void SqlServerConnection::Cancel() {
    std::lock_guard lock(stmtLock_);
    if (stmt_) SQLCancel(stmt_);
}

// Autocommit off is T-SQL's IMPLICIT_TRANSACTIONS, not ODBC's SQL_AUTOCOMMIT_OFF. The driver
// does the latter with a BEGIN TRANSACTION straight away and again after every commit and
// rollback, so @@TRANCOUNT is always 1 and the app could never tell a session with changes from
// one without (seen on the test server's 2022 with Driver 17). Implicit transactions open one only when a
// statement needs it - a write, DDL, a read of a table - and @@TRANCOUNT says so.
void SqlServerConnection::SetAutocommit(bool on) {
    CloseStatement();
    // On commits what is open, as ODBC's own switch does (and MySQL's).
    Run(on ? "WHILE @@TRANCOUNT > 0 COMMIT TRANSACTION; SET IMPLICIT_TRANSACTIONS OFF" : "SET IMPLICIT_TRANSACTIONS ON",
        nullptr);
    CloseStatement();
    autocommit_ = on;
}

bool SqlServerConnection::InTransaction() {
    if (cursor_) return true;  // can't ask while a result is still being read: assume so
    const std::string n = Scalar("SELECT @@TRANCOUNT");
    return !n.empty() && n != "0";
}

// T-SQL's own, so it also ends a BEGIN TRANSACTION the user typed - which autocommit does not
// end, and which can be nested (each COMMIT only counts one level off; ROLLBACK ends them all).
void SqlServerConnection::Commit() {
    CloseStatement();
    Run("WHILE @@TRANCOUNT > 0 COMMIT TRANSACTION", nullptr);
    CloseStatement();
}

void SqlServerConnection::Rollback() {
    CloseStatement();
    Run("IF @@TRANCOUNT > 0 ROLLBACK TRANSACTION", nullptr);
    CloseStatement();
}

std::vector<Row> SqlServerConnection::Query(const std::string& sql) {
    std::vector<Row> out;
    ExecResult r = Run(sql, nullptr);
    Row row;
    for (;;) {
        if (r.cursor) {
            while (r.cursor->Fetch(row)) out.push_back(row);
            r.cursor.reset();
            break;
        }
        if (!NextResult(r)) break;
    }
    CloseStatement();
    return out;
}

std::string SqlServerConnection::Scalar(const std::string& sql) {
    const auto rows = Query(sql);
    return rows.empty() || rows[0].empty() ? std::string() : Str(rows[0][0]);
}

// The app's schema is a SQL Server schema (dbo, sales...) in the database the connection opened
// - the profile's Database. Unqualified names resolve to the login's default schema, which
// nothing per session can change, so that is the current one and UseSchema has nothing to set:
// the object tree and completion take the schema they browse from the UI, not from here.
std::string SqlServerConnection::CurrentSchema() { return Scalar("SELECT SCHEMA_NAME()"); }

void SqlServerConnection::UseSchema(const std::string& schema) { (void)schema; }

// Issue #117: with no Database on the profile a login opens its default database - master for
// sa - whose empty dbo looked like "no data". These say where it is and move it.
std::string SqlServerConnection::CurrentDatabase() { return Scalar("SELECT DB_NAME()"); }

std::vector<std::string> SqlServerConnection::Databases() {
    // Online ones this login can enter: HAS_DBACCESS is 0 for a database it has no user in
    // (unless it is sysadmin), and an offline or restoring one would only fail on USE.
    std::vector<std::string> out;
    for (const Row& r : Query("SELECT name FROM sys.databases WHERE state = 0 AND HAS_DBACCESS(name) = 1 ORDER BY name"))
        out.push_back(Str(r[0]));
    return out;
}

void SqlServerConnection::UseDatabase(const std::string& database) {
    CloseStatement();
    Run("USE " + Ident(database), nullptr);
    CloseStatement();
}

std::vector<std::string> SqlServerConnection::Schemas() {
    // Below 16384: the database's own schemas, not the db_owner-style ones every role gets.
    std::vector<std::string> out;
    for (const Row& r : Query("SELECT name FROM sys.schemas WHERE schema_id < 16384"
                              " AND name NOT IN ('sys', 'INFORMATION_SCHEMA', 'guest') ORDER BY name"))
        out.push_back(Str(r[0]));
    return out;
}

std::vector<ObjectInfo> SqlServerConnection::Objects(const std::string& schema) {
    const std::string id = "SCHEMA_ID(" + Literal(schema) + ")";
    std::vector<ObjectInfo> out;
    for (const Row& r :
         Query("SELECT o.name, o.type, COALESCE(OBJECT_NAME(o.parent_object_id), '') FROM sys.objects o"
               " WHERE o.schema_id = " + id + " AND o.is_ms_shipped = 0 AND o.type IN " + kObjectTypes +
               " UNION ALL SELECT i.name, 'IX', t.name FROM sys.indexes i JOIN sys.tables t ON t.object_id = i.object_id"
               " WHERE t.schema_id = " + id + " AND t.is_ms_shipped = 0 AND i.type > 0 AND i.is_primary_key = 0"
               " AND i.is_unique_constraint = 0 AND i.is_hypothetical = 0"
               " ORDER BY 2, 1")) {
        bool known = false;
        const ObjectType type = TypeOf(Str(r[1]), known);
        if (!known) continue;
        const bool hasParent = type == ObjectType::Trigger || type == ObjectType::Index;
        out.push_back({schema, Str(r[0]), type, hasParent ? Str(r[2]) : std::string()});
    }
    return out;
}

std::vector<ColumnInfo> SqlServerConnection::TableColumns(const std::string& schema, const std::string& table) {
    // The type as it is declared: NVARCHAR's max_length is in bytes, so half; -1 is (max).
    const std::string type =
        "TYPE_NAME(c.user_type_id) + CASE"
        " WHEN TYPE_NAME(c.user_type_id) IN ('varchar', 'char', 'varbinary', 'binary')"
        "  THEN '(' + CASE WHEN c.max_length = -1 THEN 'max' ELSE CAST(c.max_length AS varchar(10)) END + ')'"
        " WHEN TYPE_NAME(c.user_type_id) IN ('nvarchar', 'nchar')"
        "  THEN '(' + CASE WHEN c.max_length = -1 THEN 'max' ELSE CAST(c.max_length / 2 AS varchar(10)) END + ')'"
        " WHEN TYPE_NAME(c.user_type_id) IN ('decimal', 'numeric')"
        "  THEN '(' + CAST(c.precision AS varchar(10)) + ',' + CAST(c.scale AS varchar(10)) + ')'"
        " WHEN TYPE_NAME(c.user_type_id) IN ('datetime2', 'time', 'datetimeoffset')"
        "  THEN '(' + CAST(c.scale AS varchar(10)) + ')'"
        " ELSE '' END";
    const std::string sql =
        "SELECT c.name, " + type + ", c.is_nullable, OBJECT_DEFINITION(c.default_object_id),"
        " CASE WHEN EXISTS (SELECT 1 FROM sys.index_columns x JOIN sys.indexes i"
        "   ON i.object_id = x.object_id AND i.index_id = x.index_id"
        "   WHERE i.is_primary_key = 1 AND x.object_id = c.object_id AND x.column_id = c.column_id) THEN 'PRI' ELSE '' END,"
        " CASE WHEN ic.column_id IS NOT NULL"
        "   THEN 'IDENTITY(' + CAST(ic.seed_value AS varchar(40)) + ',' + CAST(ic.increment_value AS varchar(40)) + ')'"
        "  WHEN cc.column_id IS NOT NULL THEN 'AS ' + cc.definition + CASE WHEN cc.is_persisted = 1 THEN ' PERSISTED' ELSE '' END"
        "  ELSE '' END,"
        " CAST(ep.value AS nvarchar(4000))"
        " FROM sys.columns c"
        " LEFT JOIN sys.identity_columns ic ON ic.object_id = c.object_id AND ic.column_id = c.column_id"
        " LEFT JOIN sys.computed_columns cc ON cc.object_id = c.object_id AND cc.column_id = c.column_id"
        " LEFT JOIN sys.extended_properties ep"
        "   ON ep.class = 1 AND ep.major_id = c.object_id AND ep.minor_id = c.column_id AND ep.name = 'MS_Description'"
        " WHERE c.object_id = " + ObjectId(schema, table) + " ORDER BY c.column_id";
    std::vector<ColumnInfo> out;
    for (const Row& r : Query(sql)) {
        ColumnInfo c;
        c.name = Str(r[0]);
        c.type = Str(r[1]);
        c.nullable = Str(r[2]) == "1";
        c.defaultIsNull = r[3].null;
        c.defaultValue = StripParens(Str(r[3]));
        c.key = Str(r[4]);
        c.extra = Str(r[5]);
        c.comment = Str(r[6]);
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<IndexInfo> SqlServerConnection::TableIndexes(const std::string& schema, const std::string& table) {
    std::vector<IndexInfo> out;
    // Issue #119: a UNIQUE constraint's index says so in its type, so the table designer drops
    // and adds it as the constraint it is (DROP INDEX refuses one).
    for (const Row& r : Query("SELECT i.name, i.is_unique, i.is_primary_key,"
                              " i.type_desc + CASE WHEN i.is_unique_constraint = 1 THEN ', UNIQUE CONSTRAINT' ELSE '' END, " +
                              IndexColumns("i", false) +
                              " FROM sys.indexes i WHERE i.object_id = " + ObjectId(schema, table) +
                              " AND i.type > 0 AND i.is_hypothetical = 0 ORDER BY i.is_primary_key DESC, i.name")) {
        IndexInfo i;
        i.name = Str(r[0]);
        i.unique = Str(r[1]) == "1";
        i.primary = Str(r[2]) == "1";
        i.type = Str(r[3]);
        i.columns = Str(r[4]);
        out.push_back(std::move(i));
    }
    return out;
}

// SQL Server has no SHOW CREATE TABLE and no DBMS_METADATA, so a table's DDL is put together
// from the catalog: columns, keys, checks and foreign keys inside the CREATE, then its other
// indexes. Not every option a table can have (partitioning, compression, filegroups) - this
// is the schema a developer reads and diffs, not a byte-exact copy of the server's.
std::string SqlServerConnection::TableDdl(const ObjectInfo& o) {
    const auto columns = TableColumns(o.schema, o.name);
    if (columns.empty()) return {};
    const std::string table = Qualified(o.schema, o.name), id = ObjectId(o.schema, o.name);
    std::vector<std::string> lines;
    for (const ColumnInfo& c : columns) {
        std::string l = "    " + Ident(c.name);
        if (c.extra.rfind("AS ", 0) == 0) {
            l += " " + c.extra;  // computed
        } else {
            l += " " + c.type;
            if (!c.extra.empty()) l += " " + c.extra;
            l += c.nullable ? " NULL" : " NOT NULL";
            if (!c.defaultIsNull) l += " DEFAULT " + c.defaultValue;
        }
        lines.push_back(std::move(l));
    }
    for (const Row& r : Query("SELECT k.name, k.type, i.type_desc, " + IndexColumns("i", false) +
                              " FROM sys.key_constraints k JOIN sys.indexes i"
                              "  ON i.object_id = k.parent_object_id AND i.index_id = k.unique_index_id"
                              " WHERE k.parent_object_id = " + id + " ORDER BY k.type, k.name"))
        lines.push_back("    CONSTRAINT " + Ident(Str(r[0])) + (Trim(Str(r[1])) == "PK" ? " PRIMARY KEY " : " UNIQUE ") +
                        Str(r[2]) + " (" + Str(r[3]) + ")");
    for (const Row& r : Query("SELECT name, definition FROM sys.check_constraints WHERE parent_object_id = " + id + " ORDER BY name"))
        lines.push_back("    CONSTRAINT " + Ident(Str(r[0])) + " CHECK " + Str(r[1]));
    auto fkColumns = [](const char* side) {
        return std::string("STUFF((SELECT ', ' + QUOTENAME(c.name) FROM sys.foreign_key_columns fc JOIN sys.columns c"
                           " ON c.object_id = fc.") + side + "_object_id AND c.column_id = fc." + side +
               "_column_id WHERE fc.constraint_object_id = fk.object_id ORDER BY fc.constraint_column_id"
               " FOR XML PATH(''), TYPE).value('.', 'nvarchar(max)'), 1, 2, '')";
    };
    for (const Row& r : Query("SELECT fk.name, QUOTENAME(SCHEMA_NAME(t.schema_id)) + '.' + QUOTENAME(t.name), " +
                              fkColumns("parent") + ", " + fkColumns("referenced") +
                              ", fk.delete_referential_action_desc, fk.update_referential_action_desc"
                              " FROM sys.foreign_keys fk JOIN sys.tables t ON t.object_id = fk.referenced_object_id"
                              " WHERE fk.parent_object_id = " + id + " ORDER BY fk.name")) {
        std::string l = "    CONSTRAINT " + Ident(Str(r[0])) + " FOREIGN KEY (" + Str(r[2]) + ") REFERENCES " + Str(r[1]) + " (" +
                        Str(r[3]) + ")";
        auto action = [](std::string a) {
            std::replace(a.begin(), a.end(), '_', ' ');
            return a;
        };
        if (Str(r[4]) != "NO_ACTION") l += " ON DELETE " + action(Str(r[4]));
        if (Str(r[5]) != "NO_ACTION") l += " ON UPDATE " + action(Str(r[5]));
        lines.push_back(std::move(l));
    }
    std::string out = "CREATE TABLE " + table + " (\n";
    for (size_t i = 0; i < lines.size(); ++i) out += lines[i] + (i + 1 < lines.size() ? ",\n" : "\n");
    out += ");\n";
    for (const Row& r : Query("SELECT i.name, i.is_unique, i.type_desc, " + IndexColumns("i", false) + ", " +
                              IndexColumns("i", true) + ", i.filter_definition FROM sys.indexes i"
                              " WHERE i.object_id = " + id + " AND i.type > 0 AND i.is_primary_key = 0"
                              " AND i.is_unique_constraint = 0 AND i.is_hypothetical = 0 ORDER BY i.name")) {
        const std::string kind = Str(r[2]);
        if (kind == "XML" || kind == "SPATIAL") {
            out += "-- " + Ident(Str(r[0])) + " is " + (kind == "XML" ? "an XML" : "a spatial") + " index, not scripted here.\n";
            continue;
        }
        out += "CREATE " + std::string(Str(r[1]) == "1" ? "UNIQUE " : "") + kind + " INDEX " + Ident(Str(r[0])) + " ON " + table;
        if (kind != "CLUSTERED COLUMNSTORE") out += " (" + Str(r[3]) + ")";
        if (!Str(r[4]).empty()) out += " INCLUDE (" + Str(r[4]) + ")";
        if (!Str(r[5]).empty()) out += " WHERE " + Str(r[5]);
        out += ";\n";
    }
    return out;
}

std::string SqlServerConnection::Ddl(const ObjectInfo& o) {
    switch (o.type) {
        case ObjectType::Table: return TableDdl(o);
        case ObjectType::View:
        case ObjectType::Procedure:
        case ObjectType::Function:
        case ObjectType::Trigger: return Source(o, false);
        case ObjectType::Index: {
            // The table's script, cut down to this index's statement (or its constraint line).
            const std::string script = TableDdl({o.schema, o.detail, ObjectType::Table, {}});
            const std::string marker = "INDEX " + Ident(o.name) + " ON ";
            for (size_t start = 0; start < script.size();) {
                const size_t end = script.find('\n', start);
                const std::string line = script.substr(start, end == std::string::npos ? std::string::npos : end - start);
                if (line.find(marker) != std::string::npos) return line + "\n";
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return {};
        }
        case ObjectType::Sequence: {
            const auto rows = Query(
                "SELECT TYPE_NAME(s.user_type_id), CAST(s.start_value AS nvarchar(40)), CAST(s.increment AS nvarchar(40)),"
                " CAST(s.minimum_value AS nvarchar(40)), CAST(s.maximum_value AS nvarchar(40)), s.is_cycling, s.is_cached,"
                " s.cache_size FROM sys.sequences s WHERE s.object_id = " + ObjectId(o.schema, o.name));
            if (rows.empty()) return {};
            const Row& r = rows[0];
            std::string out = "CREATE SEQUENCE " + Qualified(o.schema, o.name) + " AS " + Str(r[0]) + "\n    START WITH " +
                              Str(r[1]) + "\n    INCREMENT BY " + Str(r[2]) + "\n    MINVALUE " + Str(r[3]) + "\n    MAXVALUE " +
                              Str(r[4]) + "\n    " + (Str(r[5]) == "1" ? "CYCLE" : "NO CYCLE") + "\n    ";
            out += Str(r[6]) != "1" ? "NO CACHE" : r[7].null ? "CACHE" : "CACHE " + Str(r[7]);
            return out + ";\n";
        }
        default: return {};
    }
}

// The CREATE as it was written, which SQL Server keeps for code (sys.sql_modules). Empty when
// the object is WITH ENCRYPTION or the login may not see its definition.
std::string SqlServerConnection::Source(const ObjectInfo& o, bool body) {
    (void)body;
    if (o.type != ObjectType::View && o.type != ObjectType::Procedure && o.type != ObjectType::Function &&
        o.type != ObjectType::Trigger)
        return {};
    return Scalar("SELECT OBJECT_DEFINITION(" + ObjectId(o.schema, o.name) + ")");
}

std::vector<ObjectInfo> SqlServerConnection::Search(const std::string& text, size_t limit) {
    std::string pattern = "%";
    for (char c : text) {
        if (c == '%' || c == '_' || c == '[' || c == '\\') pattern += '\\';
        pattern += c;
    }
    pattern += '%';
    const std::string p = Literal(pattern) + " ESCAPE '\\'";
    const std::string sql =
        "SELECT TOP (" + std::to_string(limit) + ") s, n, t, d FROM ("
        " SELECT SCHEMA_NAME(o.schema_id) s, o.name n, CAST(o.type AS varchar(10)) t, CAST('' AS nvarchar(128)) d, 0 c"
        "  FROM sys.objects o WHERE o.is_ms_shipped = 0 AND o.type IN " + std::string(kObjectTypes) + " AND o.name LIKE " + p +
        " UNION ALL SELECT SCHEMA_NAME(o.schema_id), o.name, 'COLUMN', c.name, 1 FROM sys.columns c"
        "  JOIN sys.objects o ON o.object_id = c.object_id WHERE o.is_ms_shipped = 0 AND o.type IN ('U', 'V')"
        "  AND c.name LIKE " + p +
        ") x ORDER BY c, s, n, d";
    std::vector<ObjectInfo> out;
    for (const Row& r : Query(sql)) {
        bool known = false;
        const ObjectType type = TypeOf(Str(r[2]), known);
        if (known) out.push_back({Str(r[0]), Str(r[1]), type, Str(r[3])});
    }
    return out;
}

// The Monitor pages (issue #48): what VIEW SERVER STATE shows - without it, a login sees only
// its own session, which is still an answer rather than an error.
std::vector<DetailQuery> SqlServerConnection::MonitorQueries(MonitorView view) {
    DetailQuery q;
    q.sessionColumn = 0;
    switch (view) {
        case MonitorView::Sessions:
            q.sql = "SELECT s.session_id AS [Session], s.login_name AS [Login], s.host_name AS [Host], s.program_name AS [Program],"
                    " DB_NAME(s.database_id) AS [Database], COALESCE(r.status, s.status) AS [Status], r.command AS [Command],"
                    " r.wait_type AS [Wait], r.blocking_session_id AS [Blocked by], r.total_elapsed_time / 1000 AS [Seconds],"
                    " t.text AS [SQL]"
                    " FROM sys.dm_exec_sessions s LEFT JOIN sys.dm_exec_requests r ON r.session_id = s.session_id"
                    " OUTER APPLY sys.dm_exec_sql_text(r.sql_handle) t"
                    " WHERE s.is_user_process = 1"
                    " ORDER BY CASE WHEN r.session_id IS NULL THEN 1 ELSE 0 END, s.session_id";
            break;
        case MonitorView::Locks:
            q.sql = "SELECT l.request_session_id AS [Session], DB_NAME(l.resource_database_id) AS [Database],"
                    " l.resource_type AS [Resource],"
                    " CASE WHEN l.resource_type = 'OBJECT'"
                    "  THEN OBJECT_SCHEMA_NAME(l.resource_associated_entity_id, l.resource_database_id) + '.' +"
                    "   OBJECT_NAME(l.resource_associated_entity_id, l.resource_database_id)"
                    "  ELSE l.resource_description END AS [Object],"
                    " l.request_mode AS [Mode], l.request_status AS [Status], w.blocking_session_id AS [Blocked by]"
                    " FROM sys.dm_tran_locks l LEFT JOIN sys.dm_os_waiting_tasks w ON w.resource_address = l.lock_owner_address"
                    " WHERE l.resource_type <> 'DATABASE' ORDER BY l.request_session_id";
            break;
        case MonitorView::TopSql:
            q.sessionColumn = -1;
            q.sql = "SELECT TOP (50) qs.execution_count AS [Executions], qs.total_elapsed_time / 1000 AS [Total ms],"
                    " qs.total_elapsed_time / NULLIF(qs.execution_count, 0) / 1000 AS [Average ms],"
                    " qs.total_logical_reads AS [Logical reads], qs.total_rows AS [Rows], DB_NAME(t.dbid) AS [Database],"
                    " SUBSTRING(t.text, qs.statement_start_offset / 2 + 1, (CASE qs.statement_end_offset WHEN -1"
                    "  THEN DATALENGTH(t.text) ELSE qs.statement_end_offset END - qs.statement_start_offset) / 2 + 1) AS [SQL]"
                    " FROM sys.dm_exec_query_stats qs CROSS APPLY sys.dm_exec_sql_text(qs.sql_handle) t"
                    " ORDER BY qs.total_elapsed_time DESC";
            break;
    }
    return {q};
}

}  // namespace sqc
