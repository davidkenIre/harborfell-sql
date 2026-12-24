#include "OracleConnection.h"

#include <dpi.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>

#include "Engines.h"
#include "ServerOutput.h"
#include "Variables.h"
#include "Sql.h"
#include "Text.h"

namespace sqc {

namespace {

constexpr char kDriverName[] = "Harborfell SQL";

// One ODPI-C context for the process. Creating it is what loads oci.dll; after that it is
// safe to share between threads (ODPI-C keeps error information per thread). If the Oracle
// Client cannot be found the failure is remembered: oci.dll is searched for once, so a client
// installed while the app runs needs a restart - the message says so.
dpiContext* g_context = nullptr;
std::string g_contextError;
std::once_flag g_contextOnce;

dpiContext* Context() {
    std::call_once(g_contextOnce, [] {
        dpiContextCreateParams params{};
        params.defaultDriverName = kDriverName;
        params.defaultEncoding = "UTF-8";
        dpiErrorInfo error{};
        if (dpiContext_createWithParams(DPI_MAJOR_VERSION, DPI_MINOR_VERSION, &params, &g_context, &error) != DPI_SUCCESS) {
            g_context = nullptr;
            g_contextError.assign(error.message, error.messageLength);
        }
    });
    if (!g_context)
        throw DbError(g_contextError +
                      "\n\nOracle connections need a 64-bit Oracle Client, version 11.2 or later: install Oracle Instant Client (Basic or "
                      "Basic Light), put its folder on PATH, then restart Harborfell SQL.");
    return g_context;
}

DbError LastError(const std::string* sql) {
    dpiErrorInfo e{};
    dpiContext_getError(Context(), &e);
    std::string message(e.message ? e.message : "", e.messageLength);
    // Oracle says where in the statement a parse error is; turn the byte offset into the
    // line and column a person can find in the editor.
    if (sql && e.offset > 0 && e.offset <= sql->size()) {
        int line = 1, column = 1;
        for (uint32_t i = 0; i < e.offset; ++i) {
            const unsigned char c = static_cast<unsigned char>((*sql)[i]);
            if (c == '\n') {
                ++line;
                column = 1;
            } else if ((c & 0xC0) != 0x80) {  // count characters, not UTF-8 continuation bytes
                ++column;
            }
        }
        message += "  (line " + std::to_string(line) + ", column " + std::to_string(column) + ")";
    }
    return DbError(message, e.code, e.sqlState ? e.sqlState : "");
}

std::string Lit(const std::string& value) {
    std::string out = "'";
    for (char c : value) {
        out += c;
        if (c == '\'') out += '\'';
    }
    return out + "'";
}

std::string Ident(const std::string& name) {
    std::string out = "\"";
    for (char c : name) {
        out += c;
        if (c == '"') out += '"';
    }
    return out + "\"";
}

const char* TypeName(dpiOracleTypeNum type) {
    switch (type) {
        case DPI_ORACLE_TYPE_VARCHAR: return "VARCHAR2";
        case DPI_ORACLE_TYPE_NVARCHAR: return "NVARCHAR2";
        case DPI_ORACLE_TYPE_CHAR: return "CHAR";
        case DPI_ORACLE_TYPE_NCHAR: return "NCHAR";
        case DPI_ORACLE_TYPE_ROWID: return "ROWID";
        case DPI_ORACLE_TYPE_UROWID: return "UROWID";
        case DPI_ORACLE_TYPE_RAW: return "RAW";
        case DPI_ORACLE_TYPE_NATIVE_FLOAT: return "BINARY_FLOAT";
        case DPI_ORACLE_TYPE_NATIVE_DOUBLE: return "BINARY_DOUBLE";
        case DPI_ORACLE_TYPE_NATIVE_INT:
        case DPI_ORACLE_TYPE_NATIVE_UINT: return "BINARY_INTEGER";
        case DPI_ORACLE_TYPE_NUMBER: return "NUMBER";
        case DPI_ORACLE_TYPE_DATE: return "DATE";
        case DPI_ORACLE_TYPE_TIMESTAMP: return "TIMESTAMP";
        case DPI_ORACLE_TYPE_TIMESTAMP_TZ: return "TIMESTAMP WITH TIME ZONE";
        case DPI_ORACLE_TYPE_TIMESTAMP_LTZ: return "TIMESTAMP WITH LOCAL TIME ZONE";
        case DPI_ORACLE_TYPE_INTERVAL_DS: return "INTERVAL DAY TO SECOND";
        case DPI_ORACLE_TYPE_INTERVAL_YM: return "INTERVAL YEAR TO MONTH";
        case DPI_ORACLE_TYPE_CLOB: return "CLOB";
        case DPI_ORACLE_TYPE_NCLOB: return "NCLOB";
        case DPI_ORACLE_TYPE_BLOB: return "BLOB";
        case DPI_ORACLE_TYPE_BFILE: return "BFILE";
        case DPI_ORACLE_TYPE_STMT: return "REF CURSOR";
        case DPI_ORACLE_TYPE_BOOLEAN: return "BOOLEAN";
        case DPI_ORACLE_TYPE_OBJECT: return "OBJECT";
        case DPI_ORACLE_TYPE_LONG_VARCHAR: return "LONG";
        case DPI_ORACLE_TYPE_LONG_NVARCHAR: return "LONG";
        case DPI_ORACLE_TYPE_LONG_RAW: return "LONG RAW";
        case DPI_ORACLE_TYPE_JSON: return "JSON";
        case DPI_ORACLE_TYPE_XMLTYPE: return "XMLTYPE";
        case DPI_ORACLE_TYPE_VECTOR: return "VECTOR";
        default: return "UNKNOWN";
    }
}

bool IsNumber(dpiOracleTypeNum type) {
    return type == DPI_ORACLE_TYPE_NUMBER || type == DPI_ORACLE_TYPE_NATIVE_FLOAT ||
           type == DPI_ORACLE_TYPE_NATIVE_DOUBLE || type == DPI_ORACLE_TYPE_NATIVE_INT || type == DPI_ORACLE_TYPE_NATIVE_UINT;
}

bool IsBinary(dpiOracleTypeNum type) {
    return type == DPI_ORACLE_TYPE_RAW || type == DPI_ORACLE_TYPE_LONG_RAW || type == DPI_ORACLE_TYPE_BLOB;
}

// Binary values are shown as hex, and only the start of a large one: the grid is for reading.
constexpr uint32_t kMaxHexBytes = 2048;

std::string Hex(const char* data, uint32_t length) {
    static const char digits[] = "0123456789ABCDEF";
    const uint32_t n = std::min(length, kMaxHexBytes);
    std::string out;
    out.reserve(n * 2 + 4);
    for (uint32_t i = 0; i < n; ++i) {
        const auto b = static_cast<unsigned char>(data[i]);
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    if (length > n) out += "\u2026";
    return out;
}

}  // namespace

// A query's rows. Every column is defined so that Oracle hands back text where it can: the
// session formats dates and numbers itself (NLS settings, pinned in the constructor), which
// is exact - a NUMBER(38) never passes through a double - and the LOB types are fetched
// inline as LONG data instead of one round trip per value.
class OracleCursor final : public Cursor {
public:
    OracleCursor(dpiStmt* stmt, uint32_t count) : stmt_(stmt) {
        dpiStmt_setFetchArraySize(stmt_, 256);
        for (uint32_t i = 1; i <= count; ++i) {
            dpiQueryInfo q{};
            if (dpiStmt_getQueryInfo(stmt_, i, &q) != DPI_SUCCESS) Fail();
            const dpiOracleTypeNum type = q.typeInfo.oracleTypeNum;
            Column c;
            c.name.assign(q.name, q.nameLength);
            c.type = TypeName(type);
            if (type == DPI_ORACLE_TYPE_NUMBER && q.typeInfo.precision > 0)
                c.type += "(" + std::to_string(q.typeInfo.precision) +
                          (q.typeInfo.scale > 0 ? "," + std::to_string(q.typeInfo.scale) : std::string()) + ")";
            c.numeric = IsNumber(type);
            columns_.push_back(std::move(c));
            types_.push_back(type);
            Define(i, type);
        }
    }
    ~OracleCursor() override { Abandon(); }

    const std::vector<Column>& Columns() const override { return columns_; }

    bool Fetch(Row& row) override {
        if (!stmt_) return false;
        int found = 0;
        uint32_t index = 0;
        if (dpiStmt_fetch(stmt_, &found, &index) != DPI_SUCCESS) Fail();
        if (!found) {
            Abandon();
            return false;
        }
        row.assign(columns_.size(), Cell{});
        for (uint32_t i = 0; i < columns_.size(); ++i) {
            dpiNativeTypeNum native = 0;
            dpiData* data = nullptr;
            if (dpiStmt_getQueryValue(stmt_, i + 1, &native, &data) != DPI_SUCCESS) Fail();
            Cell& cell = row[i];
            if (data->isNull) {
                cell.null = true;
                continue;
            }
            if (IsBinary(types_[i]) && native == DPI_NATIVE_TYPE_BYTES) {
                // Issue #97: bytes, flagged as such, whole in raw mode, else the hex preview.
                const dpiBytes& b = data->value.asBytes;
                cell.binary = true;
                cell.size = b.length;
                cell.truncated = !raw_ && b.length > kMaxHexBytes;
                cell.text = raw_ ? std::string(b.ptr, b.length) : Hex(b.ptr, b.length);
                continue;
            }
            cell.text = Text(native, data, types_[i]);
        }
        return true;
    }

    void SetRawBinary(bool raw) override { raw_ = raw; }

    void Abandon() override {
        // Oracle needs no draining: releasing the statement closes the server cursor.
        if (stmt_) dpiStmt_release(stmt_);
        stmt_ = nullptr;
    }

private:
    [[noreturn]] void Fail() {
        DbError e = LastError(nullptr);
        Abandon();
        throw e;
    }

    void Define(uint32_t pos, dpiOracleTypeNum type) {
        dpiOracleTypeNum as = DPI_ORACLE_TYPE_NONE;
        uint32_t size = 0;
        switch (type) {
            case DPI_ORACLE_TYPE_NUMBER:  // as text, exactly as Oracle formats it
                as = DPI_ORACLE_TYPE_NUMBER;
                break;
            case DPI_ORACLE_TYPE_DATE:
            case DPI_ORACLE_TYPE_TIMESTAMP:
            case DPI_ORACLE_TYPE_TIMESTAMP_TZ:
            case DPI_ORACLE_TYPE_TIMESTAMP_LTZ:
            case DPI_ORACLE_TYPE_INTERVAL_DS:
            case DPI_ORACLE_TYPE_INTERVAL_YM:
            case DPI_ORACLE_TYPE_NATIVE_FLOAT:
            case DPI_ORACLE_TYPE_NATIVE_DOUBLE:
                as = DPI_ORACLE_TYPE_VARCHAR;
                size = 128;
                break;
            case DPI_ORACLE_TYPE_ROWID:
            case DPI_ORACLE_TYPE_UROWID:
                as = DPI_ORACLE_TYPE_VARCHAR;
                size = 4000;
                break;
            case DPI_ORACLE_TYPE_CLOB: as = DPI_ORACLE_TYPE_LONG_VARCHAR; break;
            case DPI_ORACLE_TYPE_NCLOB: as = DPI_ORACLE_TYPE_LONG_NVARCHAR; break;
            case DPI_ORACLE_TYPE_BLOB: as = DPI_ORACLE_TYPE_LONG_RAW; break;
            default: return;  // strings, RAW, LONG: their default is already bytes
        }
        if (dpiStmt_defineValue(stmt_, pos, as, DPI_NATIVE_TYPE_BYTES, size, 1, nullptr) != DPI_SUCCESS) Fail();
    }

    static std::string Text(dpiNativeTypeNum native, const dpiData* data, dpiOracleTypeNum type) {
        char buf[64];
        switch (native) {
            case DPI_NATIVE_TYPE_BYTES: {
                const dpiBytes& b = data->value.asBytes;
                return IsBinary(type) ? Hex(b.ptr, b.length) : std::string(b.ptr, b.length);
            }
            case DPI_NATIVE_TYPE_INT64: return std::to_string(data->value.asInt64);
            case DPI_NATIVE_TYPE_UINT64: return std::to_string(data->value.asUint64);
            case DPI_NATIVE_TYPE_DOUBLE:
                std::snprintf(buf, sizeof buf, "%.17g", data->value.asDouble);
                return buf;
            case DPI_NATIVE_TYPE_FLOAT:
                std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(data->value.asFloat));
                return buf;
            case DPI_NATIVE_TYPE_BOOLEAN: return data->value.asBoolean ? "TRUE" : "FALSE";
            default: return std::string("(") + TypeName(type) + ")";  // objects, cursors, BFILEs, vectors
        }
    }

    dpiStmt* stmt_;
    std::vector<Column> columns_;
    std::vector<dpiOracleTypeNum> types_;
    bool raw_ = false;  // issue #97
};

namespace {

// What the user ran, made into what Oracle accepts. See the header comment.
std::string ServerText(const std::string& utf8) {
    std::wstring w(TrimView(Widen(utf8)));
    // A trailing "/" line, as copied from a SQL*Plus script.
    if (!w.empty() && w.back() == L'/') {
        size_t k = w.size() - 1;
        while (k > 0 && (w[k - 1] == L' ' || w[k - 1] == L'\t' || w[k - 1] == L'\r')) --k;
        if (k == 0 || w[k - 1] == L'\n') w = std::wstring(TrimView(std::wstring_view(w).substr(0, k)));
    }
    // EXEC proc(...) -> BEGIN proc(...); END;
    const std::vector<Token> tokens = Lex(w, Dialect::Oracle);
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline || t.kind == TokenKind::Comment) continue;
        const std::wstring_view word = std::wstring_view(w).substr(t.begin, t.end - t.begin);
        if (EqualsNoCase(word, L"EXEC") || EqualsNoCase(word, L"EXECUTE")) {
            std::wstring call(TrimView(std::wstring_view(w).substr(t.end)));
            while (!call.empty() && call.back() == L';') call.pop_back();
            return Narrow(L"BEGIN " + call + L"; END;");
        }
        break;
    }
    if (!IsPlSqlBlock(w)) {
        while (!w.empty() && w.back() == L';') w = std::wstring(TrimView(std::wstring_view(w).substr(0, w.size() - 1)));
    }
    return Narrow(w);
}

}  // namespace

// --- connection -----------------------------------------------------------------------------

OracleConnection::OracleConnection(const ConnectionProfile& profile) {
    dpiContext* context = Context();
    dpiCommonCreateParams common;
    dpiConnCreateParams create;
    if (dpiContext_initCommonCreateParams(context, &common) != DPI_SUCCESS) Throw();
    if (dpiContext_initConnCreateParams(context, &create) != DPI_SUCCESS) Throw();
    common.encoding = "UTF-8";
    common.nencoding = "UTF-8";
    common.driverName = kDriverName;
    common.driverNameLength = sizeof kDriverName - 1;

    // "sys as sysdba", the SQL*Plus way of asking for an administrative login.
    std::wstring user(TrimView(profile.user));
    constexpr std::wstring_view kSysdba = L" as sysdba";
    if (user.size() > kSysdba.size() && EqualsNoCase(std::wstring_view(user).substr(user.size() - kSysdba.size()), kSysdba)) {
        user = std::wstring(TrimView(std::wstring_view(user).substr(0, user.size() - kSysdba.size())));
        create.authMode = DPI_MODE_AUTH_SYSDBA;
    }
    // Easy Connect (host:port/service), or with no host, the service field as given: a
    // tnsnames.ora alias or a full (DESCRIPTION=...) descriptor.
    std::wstring target = profile.service;
    if (!TrimView(profile.host).empty()) {
        target = std::wstring(TrimView(profile.host)) + L":" + std::to_wstring(profile.port);
        if (!TrimView(profile.service).empty()) target += L"/" + std::wstring(TrimView(profile.service));
    }
    // Issue #140: "/" is SQL*Plus's external login - "/@alias" with a wallet (Secure External
    // Password Store), or an OS-authenticated (OPS$) user - so the client finds the credentials
    // and none are typed or stored here. "/ as sysdba" is the same with the admin privilege.
    const bool external = user == L"/";
    if (external) create.externalAuth = 1;
    const std::string u = external ? std::string() : Narrow(user), p = external ? std::string() : Narrow(profile.password),
                      t = Narrow(target);
    if (dpiConn_create(context, u.data(), static_cast<uint32_t>(u.size()), p.data(), static_cast<uint32_t>(p.size()),
                       t.data(), static_cast<uint32_t>(t.size()), &common, &create, &conn_) != DPI_SUCCESS)
        Throw();
    try {
        // Issue #56: CLIENT_INFO names this process, so the Monitor pages can tell this app's
        // sessions apart; MODULE says what it is to any DBA tool. Both ride on the next round
        // trip (the version below), not one of their own.
        const std::string tag = ThisAppTag();
        dpiConn_setClientInfo(conn_, tag.data(), static_cast<uint32_t>(tag.size()));
        dpiConn_setModule(conn_, kAppModule, static_cast<uint32_t>(std::string_view(kAppModule).size()));
        const char* release = nullptr;
        uint32_t releaseLength = 0;
        dpiVersionInfo v{};
        if (dpiConn_getServerVersion(conn_, &release, &releaseLength, &v) != DPI_SUCCESS) Throw();
        version_ = "Oracle " + std::to_string(v.versionNum) + "." + std::to_string(v.releaseNum) + "." +
                   std::to_string(v.updateNum) + "." + std::to_string(v.portReleaseNum) + "." + std::to_string(v.portUpdateNum);
        // ISO dates and a "." decimal point whatever the server's or client's locale, so the
        // grid, copy and CSV export read the same everywhere.
        Exec("ALTER SESSION SET NLS_DATE_FORMAT = 'YYYY-MM-DD HH24:MI:SS'"
             " NLS_TIMESTAMP_FORMAT = 'YYYY-MM-DD HH24:MI:SS.FF'"
             " NLS_TIMESTAMP_TZ_FORMAT = 'YYYY-MM-DD HH24:MI:SS.FF TZH:TZM'"
             " NLS_NUMERIC_CHARACTERS = '.,'");
        if (!TrimView(profile.schema).empty()) UseSchema(Narrow(TrimView(profile.schema)));
    } catch (...) {
        dpiConn_release(conn_);
        conn_ = nullptr;
        throw;
    }
}

OracleConnection::~OracleConnection() {
    if (implicitParent_) dpiStmt_release(implicitParent_);
    if (!conn_) return;
    // Disconnecting must never keep uncommitted work (Toad and SQL*Plus ask; the app already
    // has by now). Roll back explicitly rather than rely on how the session ends.
    dpiConn_rollback(conn_);
    dpiConn_close(conn_, DPI_MODE_CONN_CLOSE_DEFAULT, nullptr, 0);
    dpiConn_release(conn_);
}

void OracleConnection::Throw(const std::string* offsetSql) const { throw LastError(offsetSql); }

ExecResult OracleConnection::Execute(const std::string& sql) { return Execute(sql, {}); }

ExecResult OracleConnection::Execute(const std::string& sqlIn, const std::vector<BindValue>& binds) {
    if (implicitParent_) {
        dpiStmt_release(implicitParent_);
        implicitParent_ = nullptr;
    }
    const std::string sql = ServerText(sqlIn);
    dpiStmt* st = nullptr;
    if (dpiConn_prepareStmt(conn_, 0, sql.data(), static_cast<uint32_t>(sql.size()), nullptr, 0, &st) != DPI_SUCCESS)
        Throw(&sql);
    // Issue #87: by name, so one value serves every place the name appears. Each a variable of
    // its own type: a NUMBER for a number (":n + 1" adds; a VARCHAR2 would leave Oracle to
    // guess), a DATE for a date. The statement keeps a reference to what is bound, so ours
    // can go straight away.
    for (const BindValue& b : binds) {
        using T = BindValue::Type;
        const dpiOracleTypeNum type = b.type == T::Number ? DPI_ORACLE_TYPE_NUMBER
                                      : b.type == T::Date ? DPI_ORACLE_TYPE_DATE
                                                          : DPI_ORACLE_TYPE_VARCHAR;
        const dpiNativeTypeNum native = b.type == T::Date ? DPI_NATIVE_TYPE_TIMESTAMP : DPI_NATIVE_TYPE_BYTES;
        const uint32_t size = b.type == T::Text ? static_cast<uint32_t>(std::max<size_t>(1, b.text.size())) : 0;
        dpiVar* var = nullptr;
        dpiData* data = nullptr;
        bool ok = dpiConn_newVar(conn_, type, native, 1, size, 1, 0, nullptr, &var, &data) == DPI_SUCCESS;
        if (ok) {
            if (b.type == T::Null) {
                data->isNull = 1;
            } else if (b.type == T::Date) {
                int y, mo, d, h, mi, s;
                vars::ParseDate(Widen(b.text), y, mo, d, h, mi, s);  // checked by the dialog
                data->isNull = 0;
                data->value.asTimestamp = {};
                data->value.asTimestamp.year = static_cast<int16_t>(y);
                data->value.asTimestamp.month = static_cast<uint8_t>(mo);
                data->value.asTimestamp.day = static_cast<uint8_t>(d);
                data->value.asTimestamp.hour = static_cast<uint8_t>(h);
                data->value.asTimestamp.minute = static_cast<uint8_t>(mi);
                data->value.asTimestamp.second = static_cast<uint8_t>(s);
            } else {
                ok = dpiVar_setFromBytes(var, 0, b.text.data(), static_cast<uint32_t>(b.text.size())) == DPI_SUCCESS;
            }
        }
        ok = ok && dpiStmt_bindByName(st, b.name.data(), static_cast<uint32_t>(b.name.size()), var) == DPI_SUCCESS;
        if (!ok) {
            DbError e = LastError(nullptr);
            if (var) dpiVar_release(var);
            dpiStmt_release(st);
            throw DbError(e.what() + std::string(" (binding :") + b.name + ")", e.code);
        }
        dpiVar_release(var);
    }
    uint32_t columns = 0;
    const dpiExecMode mode = autocommit_ ? DPI_MODE_EXEC_COMMIT_ON_SUCCESS : DPI_MODE_EXEC_DEFAULT;
    if (dpiStmt_execute(st, mode, &columns) != DPI_SUCCESS) {
        DbError e = LastError(&sql);
        dpiStmt_release(st);
        throw e;
    }
    // Success can still carry a warning: ORA-24344 is a CREATE PROCEDURE (etc.) that compiled
    // with errors. Read it before any other call resets the error information.
    dpiErrorInfo warning{};
    dpiContext_getError(Context(), &warning);
    const bool compiledWithErrors = warning.isWarning && warning.code == 24344;

    ExecResult result;
    if (columns > 0) {
        result.cursor = std::make_unique<OracleCursor>(st, columns);
        return result;
    }
    dpiStmtInfo info{};
    dpiStmt_getInfo(st, &info);
    if (compiledWithErrors) {
        std::string message(warning.message, warning.messageLength);
        dpiStmt_release(st);
        const std::string errors = CompileErrors(sql);
        throw DbError(errors.empty() ? message : message + "\n" + errors, warning.code);
    }
    if (info.isDML) {
        uint64_t rows = 0;
        if (dpiStmt_getRowCount(st, &rows) == DPI_SUCCESS) result.affectedRows = static_cast<int64_t>(rows);
    }
    if (info.isPLSQL) {
        // DBMS_SQL.RETURN_RESULT: a block can hand back result sets, read like MySQL's CALL.
        dpiStmt* child = nullptr;
        if (dpiStmt_getImplicitResult(st, &child) == DPI_SUCCESS && child) {
            uint32_t n = 0;
            dpiStmt_getNumQueryColumns(child, &n);
            implicitParent_ = st;
            result.cursor = std::make_unique<OracleCursor>(child, n);
            return result;
        }
    }
    dpiStmt_release(st);
    return result;
}

std::vector<std::optional<std::string>> OracleConnection::RunBlock(const std::string& block, int outs) {
    dpiStmt* st = nullptr;
    if (dpiConn_prepareStmt(conn_, 0, block.data(), static_cast<uint32_t>(block.size()), nullptr, 0, &st) != DPI_SUCCESS)
        Throw(&block);
    std::vector<dpiVar*> vars(static_cast<size_t>(outs), nullptr);
    std::vector<dpiData*> data(static_cast<size_t>(outs), nullptr);
    auto release = [&] {
        for (dpiVar* v : vars)
            if (v) dpiVar_release(v);
        dpiStmt_release(st);
    };
    for (int i = 0; i < outs; ++i) {
        // 4000, not PL/SQL's 32767: a VARCHAR2 bind over 4000 bytes goes to the server as a LONG,
        // and every "r := ..." of a number into it fails PLS-00382 (tried for issue #52). An
        // answer that needs more takes more out-binds.
        if (dpiConn_newVar(conn_, DPI_ORACLE_TYPE_VARCHAR, DPI_NATIVE_TYPE_BYTES, 1, 4000, 0, 0, nullptr, &vars[i], &data[i]) != DPI_SUCCESS ||
            dpiStmt_bindByPos(st, static_cast<uint32_t>(i + 1), vars[i]) != DPI_SUCCESS) {
            DbError e = LastError(&block);
            release();
            throw e;
        }
    }
    if (dpiStmt_execute(st, DPI_MODE_EXEC_DEFAULT, nullptr) != DPI_SUCCESS) {
        DbError e = LastError(&block);
        release();
        throw e;
    }
    std::vector<std::optional<std::string>> out;
    for (int i = 0; i < outs; ++i) {
        if (data[i]->isNull)
            out.emplace_back(std::nullopt);
        else
            out.emplace_back(std::string(data[i]->value.asBytes.ptr, data[i]->value.asBytes.length));
    }
    release();
    return out;
}

bool OracleConnection::NextResult(ExecResult& out) {
    if (!implicitParent_) return false;
    dpiStmt* child = nullptr;
    if (dpiStmt_getImplicitResult(implicitParent_, &child) != DPI_SUCCESS || !child) {
        dpiStmt_release(implicitParent_);
        implicitParent_ = nullptr;
        return false;
    }
    uint32_t n = 0;
    dpiStmt_getNumQueryColumns(child, &n);
    out = {};
    out.cursor = std::make_unique<OracleCursor>(child, n);
    return true;
}

void OracleConnection::Cancel() {
    // OCIBreak: safe from another thread while the statement runs; it fails with ORA-01013.
    if (conn_) dpiConn_breakExecution(conn_);
}

// Issue #86. Through RunBlock, not Execute: RunBlock never commits, and with autocommit on
// Execute would - reading the output must not end the user's transaction.
void OracleConnection::SetServerOutput(bool on) {
    RunBlock(on ? "begin dbms_output.enable(null); end;" : "begin dbms_output.disable; end;", 0);
}

std::vector<std::string> OracleConnection::TakeServerOutput(bool& more) {
    std::vector<std::string> lines;
    more = false;
    const std::string block = output::OutputBlock();
    for (int call = 0; call < output::kMaxCalls; ++call) {
        for (auto& l : output::ReadOutput(RunBlock(block, output::kBinds + 1), more)) lines.push_back(std::move(l));
        if (!more) return lines;
    }
    // Still more: let it go (DISABLE empties the buffer), or it would come out after the next
    // statement as if that one had written it.
    RunBlock("begin dbms_output.disable; dbms_output.enable(null); end;", 0);
    return lines;
}

void OracleConnection::SetAutocommit(bool on) {
    // As MySQL does: switching autocommit on commits what was pending.
    if (on && !autocommit_ && InTransaction()) Commit();
    autocommit_ = on;
}

bool OracleConnection::InTransaction() {
    int inProgress = 0;
    if (dpiConn_getTransactionInProgress(conn_, &inProgress) == DPI_SUCCESS) return inProgress != 0;
    // Older clients cannot say; the server can.
    const auto rows = Query("SELECT DBMS_TRANSACTION.LOCAL_TRANSACTION_ID FROM dual");
    return !rows.empty() && !rows[0][0].null;
}

std::optional<bool> OracleConnection::ClientTransactionState() const {
    int inProgress = 0;
    if (dpiConn_getTransactionInProgress(conn_, &inProgress) != DPI_SUCCESS) return std::nullopt;
    return inProgress != 0;
}

void OracleConnection::Commit() {
    if (dpiConn_commit(conn_) != DPI_SUCCESS) Throw();
}

void OracleConnection::Rollback() {
    if (dpiConn_rollback(conn_) != DPI_SUCCESS) Throw();
}

std::string OracleConnection::CurrentSchema() {
    const auto rows = Query("SELECT SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA') FROM dual");
    return rows.empty() ? std::string() : rows[0][0].text;
}

void OracleConnection::UseSchema(const std::string& schema) { Exec("ALTER SESSION SET CURRENT_SCHEMA = " + Ident(schema)); }

void OracleConnection::Exec(const std::string& sql) {
    dpiStmt* st = nullptr;
    if (dpiConn_prepareStmt(conn_, 0, sql.data(), static_cast<uint32_t>(sql.size()), nullptr, 0, &st) != DPI_SUCCESS)
        Throw(&sql);
    if (dpiStmt_execute(st, DPI_MODE_EXEC_DEFAULT, nullptr) != DPI_SUCCESS) {
        DbError e = LastError(&sql);
        dpiStmt_release(st);
        throw e;
    }
    dpiStmt_release(st);
}

std::vector<Row> OracleConnection::Query(const std::string& sql) {
    dpiStmt* st = nullptr;
    if (dpiConn_prepareStmt(conn_, 0, sql.data(), static_cast<uint32_t>(sql.size()), nullptr, 0, &st) != DPI_SUCCESS)
        Throw(&sql);
    uint32_t columns = 0;
    if (dpiStmt_execute(st, DPI_MODE_EXEC_DEFAULT, &columns) != DPI_SUCCESS) {
        DbError e = LastError(&sql);
        dpiStmt_release(st);
        throw e;
    }
    OracleCursor cursor(st, columns);
    std::vector<Row> rows;
    Row row;
    while (cursor.Fetch(row)) rows.push_back(std::move(row));
    return rows;
}

// The errors of the object a CREATE statement just compiled, from ALL_ERRORS.
std::string OracleConnection::CompileErrors(const std::string& sql) {
    const std::wstring w = Widen(sql);
    std::vector<std::wstring> words;  // significant tokens, quoted names unquoted, others upper-cased
    std::vector<bool> quoted;
    for (const Token& t : Lex(w, Dialect::Oracle)) {
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline || t.kind == TokenKind::Comment) continue;
        std::wstring text = w.substr(t.begin, t.end - t.begin);
        const bool q = t.kind == TokenKind::Quoted && text.size() >= 2;
        if (q) {
            std::wstring inner;
            for (size_t i = 1; i + 1 < text.size(); ++i) {
                inner += text[i];
                if (text[i] == L'"' && text[i + 1] == L'"') ++i;
            }
            text = inner;
        } else {
            text = ToUpperAscii(text);
        }
        words.push_back(text);
        quoted.push_back(q);
        if (words.size() > 12) break;
    }
    // Issue #45: ALTER <type> [owner.]name COMPILE [DEBUG] [SPECIFICATION | BODY], the schema
    // browser's Compile. COMPILE alone on a package or type does both parts, so either part's
    // errors are the answer; SPECIFICATION or BODY narrows it to that one.
    if (words.size() >= 4 && words[0] == L"ALTER") {
        std::wstring type = words[1], owner, name = words[2];
        size_t k = 3;
        if (k + 1 < words.size() && words[k] == L".") {
            owner = name;
            name = words[k + 1];
            k += 2;
        }
        if (k >= words.size() || words[k] != L"COMPILE") return {};
        std::string types = Lit(Narrow(type));
        if (type == L"PACKAGE" || type == L"TYPE") {
            bool body = false, spec = false;
            for (size_t m = k + 1; m < words.size(); ++m) {
                body = body || words[m] == L"BODY";
                spec = spec || words[m] == L"SPECIFICATION";
            }
            if (body) types = Lit(Narrow(type + L" BODY"));
            else if (!spec) types += ", " + Lit(Narrow(type + L" BODY"));
        }
        const std::string ownerSql = owner.empty() ? "SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA')" : Lit(Narrow(owner));
        const auto rows = Query("SELECT type, line, position, text FROM all_errors WHERE owner = " + ownerSql +
                                " AND name = " + Lit(Narrow(name)) + " AND type IN (" + types + ")" +
                                " ORDER BY type, sequence");
        std::string out;
        for (const Row& r : rows) {
            if (!out.empty()) out += "\n";
            out += (r[0].text.find("BODY") != std::string::npos ? "Body line " : "Line ") + r[1].text + ", column " +
                   r[2].text + ": " + r[3].text;
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
        }
        return out;
    }
    size_t i = 1;
    while (i < words.size() && (words[i] == L"OR" || words[i] == L"REPLACE" || words[i] == L"EDITIONABLE" ||
                                words[i] == L"NONEDITIONABLE" || words[i] == L"EDITIONING"))
        ++i;
    if (words.empty() || words[0] != L"CREATE" || i >= words.size()) return {};
    std::wstring type = words[i++];
    if ((type == L"PACKAGE" || type == L"TYPE") && i < words.size() && words[i] == L"BODY") {
        type += L" BODY";
        ++i;
    }
    if (i >= words.size()) return {};
    std::wstring owner, name = words[i];
    if (i + 2 < words.size() && words[i + 1] == L".") {
        owner = name;
        name = words[i + 2];
    }
    const std::string ownerSql = owner.empty() ? "SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA')" : Lit(Narrow(owner));
    const auto rows = Query("SELECT line, position, text FROM all_errors WHERE owner = " + ownerSql +
                            " AND name = " + Lit(Narrow(name)) + " AND type = " + Lit(Narrow(type)) +
                            " ORDER BY sequence");
    std::string out;
    for (const Row& r : rows) {
        if (!out.empty()) out += "\n";
        out += "Line " + r[0].text + ", column " + r[1].text + ": " + r[2].text;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    }
    return out;
}

// --- catalog ------------------------------------------------------------------------------

namespace {

// The schemas worth showing: the ones people created, not Oracle's own (SYS, XDB, MDSYS...
// - dozens on a fresh database). ORACLE_MAINTAINED is 12c and later.
constexpr char kUserSchemas[] =
    "SELECT username FROM all_users WHERE oracle_maintained = 'N' OR username = USER"
    " OR username = SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA')";

constexpr char kObjectTypes[] = "('TABLE', 'VIEW', 'PROCEDURE', 'FUNCTION', 'TRIGGER', 'INDEX', 'PACKAGE', 'SEQUENCE', 'TYPE')";

ObjectType TypeOf(const std::string& oracleType) {
    if (oracleType == "VIEW") return ObjectType::View;
    if (oracleType == "PROCEDURE") return ObjectType::Procedure;
    if (oracleType == "FUNCTION") return ObjectType::Function;
    if (oracleType == "TRIGGER") return ObjectType::Trigger;
    if (oracleType == "INDEX") return ObjectType::Index;
    if (oracleType == "PACKAGE") return ObjectType::Package;
    if (oracleType == "SEQUENCE") return ObjectType::Sequence;
    if (oracleType == "TYPE") return ObjectType::Type;
    return ObjectType::Table;
}

const char* MetadataType(ObjectType type) {
    switch (type) {
        case ObjectType::Table: return "TABLE";
        case ObjectType::View: return "VIEW";
        case ObjectType::Procedure: return "PROCEDURE";
        case ObjectType::Function: return "FUNCTION";
        case ObjectType::Trigger: return "TRIGGER";
        case ObjectType::Index: return "INDEX";
        case ObjectType::Package: return "PACKAGE";
        case ObjectType::Sequence: return "SEQUENCE";
        case ObjectType::Type: return "TYPE";
        case ObjectType::Event: return "TABLE";  // MySQL only: never asked for
    }
    return "TABLE";
}

std::string TrimRight(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n' || s.back() == '\r' || s.back() == '\t')) s.pop_back();
    return s;
}

}  // namespace

std::vector<std::string> OracleConnection::Schemas() {
    std::vector<Row> rows;
    try {
        rows = Query(std::string(kUserSchemas) + " ORDER BY username");
    } catch (const DbError&) {
        rows = Query("SELECT username FROM all_users ORDER BY username");  // 11g: no ORACLE_MAINTAINED
    }
    std::vector<std::string> out;
    for (const Row& r : rows) out.push_back(r[0].text);
    return out;
}

std::vector<ObjectInfo> OracleConnection::Objects(const std::string& schema) {
    // Generated and secondary objects (system-named LOB indexes, recycle-bin BIN$ names,
    // domain index tables) are clutter in a tree; the user never created them.
    const auto rows = Query(
        "SELECT o.object_name, o.object_type,"
        " CASE o.object_type"
        "  WHEN 'INDEX' THEN (SELECT i.table_name FROM all_indexes i WHERE i.owner = o.owner AND i.index_name = o.object_name)"
        "  WHEN 'TRIGGER' THEN (SELECT t.table_name FROM all_triggers t WHERE t.owner = o.owner AND t.trigger_name = o.object_name)"
        " END"
        " FROM all_objects o WHERE o.owner = " + Lit(schema) + " AND o.object_type IN " + kObjectTypes +
        " AND o.generated = 'N' AND o.secondary = 'N' AND o.object_name NOT LIKE 'BIN$%'"
        " ORDER BY o.object_name");
    std::vector<ObjectInfo> out;
    for (const Row& r : rows) out.push_back({schema, r[0].text, TypeOf(r[1].text), r[2].null ? std::string() : r[2].text});
    return out;
}

std::vector<ColumnInfo> OracleConnection::TableColumns(const std::string& schema, const std::string& table) {
    // DATA_DEFAULT is a LONG: it may only be selected plainly, never passed to a function.
    const auto rows = Query(
        "SELECT c.column_name,"
        " CASE"
        "  WHEN c.data_type IN ('VARCHAR2', 'NVARCHAR2', 'CHAR', 'NCHAR') THEN c.data_type || '(' || c.char_length ||"
        "   CASE WHEN c.char_used = 'C' AND c.data_type IN ('VARCHAR2', 'CHAR') THEN ' CHAR' END || ')'"
        "  WHEN c.data_type = 'RAW' THEN 'RAW(' || c.data_length || ')'"
        "  WHEN c.data_type = 'NUMBER' AND c.data_precision IS NOT NULL THEN"
        "   'NUMBER(' || c.data_precision || CASE WHEN c.data_scale > 0 THEN ',' || c.data_scale END || ')'"
        "  WHEN c.data_type = 'NUMBER' AND c.data_scale = 0 THEN 'INTEGER'"
        "  ELSE c.data_type"
        " END,"
        " c.nullable, c.data_default,"
        " (SELECT SUBSTR(MIN(CASE k.constraint_type WHEN 'P' THEN '1PRI' WHEN 'U' THEN '2UNI' WHEN 'R' THEN '3MUL' END), 2)"
        "   FROM all_cons_columns kc JOIN all_constraints k ON k.owner = kc.owner AND k.constraint_name = kc.constraint_name"
        "  WHERE kc.owner = c.owner AND kc.table_name = c.table_name AND kc.column_name = c.column_name"
        "    AND k.constraint_type IN ('P', 'U', 'R')),"
        " CASE WHEN c.identity_column = 'YES' THEN 'IDENTITY' END,"
        " cc.comments"
        " FROM all_tab_columns c"
        " LEFT JOIN all_col_comments cc ON cc.owner = c.owner AND cc.table_name = c.table_name AND cc.column_name = c.column_name"
        " WHERE c.owner = " + Lit(schema) + " AND c.table_name = " + Lit(table) +
        " ORDER BY c.column_id");
    std::vector<ColumnInfo> out;
    for (const Row& r : rows) {
        ColumnInfo c;
        c.name = r[0].text;
        c.type = r[1].text;
        c.nullable = r[2].text == "Y";
        c.defaultIsNull = r[3].null;
        c.defaultValue = TrimRight(r[3].text);
        c.key = r[4].text;
        c.extra = r[5].text;
        c.comment = r[6].text;
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<IndexInfo> OracleConnection::TableIndexes(const std::string& schema, const std::string& table) {
    const auto rows = Query(
        "SELECT i.index_name,"
        " LISTAGG(ic.column_name, ', ') WITHIN GROUP (ORDER BY ic.column_position),"
        " i.index_type, i.uniqueness,"
        " CASE WHEN EXISTS (SELECT 1 FROM all_constraints k WHERE k.owner = i.table_owner AND k.table_name = i.table_name"
        "   AND k.constraint_type = 'P' AND k.index_name = i.index_name) THEN 'Y' ELSE 'N' END"
        " FROM all_indexes i JOIN all_ind_columns ic ON ic.index_owner = i.owner AND ic.index_name = i.index_name"
        " WHERE i.table_owner = " + Lit(schema) + " AND i.table_name = " + Lit(table) +
        " GROUP BY i.index_name, i.index_type, i.uniqueness, i.table_owner, i.table_name"
        " ORDER BY i.index_name");
    std::vector<IndexInfo> out;
    for (const Row& r : rows) out.push_back({r[0].text, r[1].text, r[2].text, r[3].text == "UNIQUE", r[4].text == "Y"});
    return out;
}

std::string OracleConnection::Ddl(const ObjectInfo& object) {
    if (!ddlTransformsSet_) {
        // DBMS_METADATA's defaults bury a CREATE TABLE under storage and tablespace clauses
        // nobody reads; leave them out, and end each statement with a terminator so the DDL
        // pasted into the editor runs as a script.
        try {
            Exec("BEGIN"
                 " DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SEGMENT_ATTRIBUTES', FALSE);"
                 " DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'STORAGE', FALSE);"
                 " DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SQLTERMINATOR', TRUE);"
                 " DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'PRETTY', TRUE);"
                 " END;");
        } catch (const DbError&) {
        }
        ddlTransformsSet_ = true;
    }
    const auto rows = Query(std::string("SELECT DBMS_METADATA.GET_DDL(") + Lit(MetadataType(object.type)) + ", " +
                            Lit(object.name) + ", " + Lit(object.schema) + ") FROM dual");
    if (rows.empty() || rows[0][0].null) return {};
    std::string ddl = rows[0][0].text;
    const size_t first = ddl.find_first_not_of(" \n\r\t");
    return first == std::string::npos ? std::string() : TrimRight(ddl.substr(first));
}

std::string OracleConnection::Source(const ObjectInfo& object, bool body) {
    // Issue #17. A view's stored text is only its query, so the script comes from
    // DBMS_METADATA, which rebuilds the column list around that text unchanged.
    if (object.type == ObjectType::View) {
        try {
            return Ddl(object);
        } catch (const DbError& e) {
            if (e.code == 31603) return {};  // ORA-31603: object not found
            // Issue #25. DBMS_METADATA is a PL/SQL package like any other and can be broken
            // on a real database: the test server's body is invalid (ORA-04063), and catproc/utlrp is a
            // DBA's job, not ours. The view itself is still in the dictionary, so rebuild its
            // script from that (empty when ALL_VIEWS has no such view, as for ORA-31603); only
            // if the dictionary query fails too does the original error stand.
            try {
                return ViewScriptFromDictionary(object);
            } catch (const DbError&) {
            }
            throw;
        }
    }
    const char* type = nullptr;
    switch (object.type) {
        case ObjectType::Procedure: type = "PROCEDURE"; break;
        case ObjectType::Function: type = "FUNCTION"; break;
        case ObjectType::Trigger: type = "TRIGGER"; break;
        case ObjectType::Package: type = body ? "PACKAGE BODY" : "PACKAGE"; break;
        case ObjectType::Type: type = body ? "TYPE BODY" : "TYPE"; break;
        default: return {};
    }
    // ALL_SOURCE is the text exactly as it was compiled, from the object keyword on: Oracle
    // drops "CREATE [OR REPLACE] [EDITIONABLE]" and keeps the rest, comments and layout
    // included. That is what makes a file and the database comparable line for line, which
    // DBMS_METADATA's re-quoted, re-cased header would not be.
    const auto rows = Query("SELECT text FROM all_source WHERE owner = " + Lit(object.schema) + " AND name = " + Lit(object.name) +
                            " AND type = " + Lit(type) + " ORDER BY line");
    if (rows.empty()) return {};
    std::string text;
    for (const Row& r : rows) text += r[0].text;
    text = TrimRight(text);
    return "CREATE OR REPLACE " + text + "\n/";
}

std::string OracleConnection::ViewScriptFromDictionary(const ObjectInfo& view) {
    // The shape DBMS_METADATA.GET_DDL gives (with the SQLTERMINATOR transform Ddl sets), so a
    // file saved from either path reads the same: the quoted owner and name, the column list,
    // then the stored query text unchanged.
    const auto text = Query("SELECT text FROM all_views WHERE owner = " + Lit(view.schema) + " AND view_name = " +
                            Lit(view.name));
    if (text.empty() || text[0][0].null) return {};
    const auto cols = Query("SELECT column_name FROM all_tab_columns WHERE owner = " + Lit(view.schema) +
                            " AND table_name = " + Lit(view.name) + " ORDER BY column_id");
    auto quote = [](const std::string& s) {
        std::string q = "\"";
        for (char ch : s) q += ch == '"' ? std::string("\"\"") : std::string(1, ch);
        return q + "\"";
    };
    std::string script = "CREATE OR REPLACE FORCE VIEW " + quote(view.schema) + "." + quote(view.name);
    if (!cols.empty()) {
        script += " (";
        for (size_t i = 0; i < cols.size(); ++i) script += (i ? ", " : "") + quote(cols[i][0].text);
        script += ")";
    }
    std::string query = TrimRight(text[0][0].text);
    const size_t first = query.find_first_not_of(" \n\r\t");
    query = first == std::string::npos ? std::string() : query.substr(first);
    return script + " AS\n" + query + ";";
}

namespace {

// "VARCHAR2(30)", "NUMBER(12,2)", "DATE": a type name with its length or precision, from the
// columns ALL_TYPE_ATTRS and ALL_COLL_TYPES share. `p` prefixes the column names.
std::string SizedType(const std::string& name, const std::string& p) {
    return "CASE WHEN " + p + "length IS NOT NULL AND " + name + " IN ('VARCHAR2', 'NVARCHAR2', 'CHAR', 'NCHAR', 'RAW')"
           " THEN " + name + " || '(' || " + p + "length || ')'"
           " WHEN " + p + "precision IS NOT NULL THEN " + name + " || '(' || " + p + "precision ||"
           " CASE WHEN " + p + "scale > 0 THEN ',' || " + p + "scale END || ')'"
           " ELSE " + name + " END";
}

}  // namespace

std::vector<ObjectMember> OracleConnection::Members(const ObjectInfo& object) {
    if (!HasMembers(object.type)) return {};
    using K = ObjectMember::Kind;
    std::vector<ObjectMember> out;
    const std::string owner = Lit(object.schema), name = Lit(object.name);
    const bool package = object.type == ObjectType::Package;

    // The specification and the body first, each with whether it compiles: the tree marks a
    // broken one, which is often why someone opens the package at all.
    for (const Row& r : Query("SELECT object_type, status FROM all_objects WHERE owner = " + owner +
                              " AND object_name = " + name + " AND object_type IN " +
                              (package ? "('PACKAGE', 'PACKAGE BODY')" : "('TYPE', 'TYPE BODY')") +
                              " ORDER BY object_type")) {
        ObjectMember m;
        m.kind = r[0].text.ends_with("BODY") ? K::Body : K::Specification;
        m.invalid = r[1].text != "VALID";
        out.push_back(std::move(m));
    }

    if (package) {
        // What the specification declares, in declaration order (SUBPROGRAM_ID), overloads as
        // separate rows. The signature comes from ALL_ARGUMENTS: DATA_LEVEL 0 leaves out the
        // fields of record arguments, POSITION 0 is a function's return value, and a routine
        // without parameters has one row with no ARGUMENT_NAME.
        const auto rows = Query(
            "SELECT p.procedure_name,"
            " (SELECT LISTAGG(LOWER(a.argument_name) || CASE WHEN a.in_out <> 'IN' THEN ' ' || REPLACE(a.in_out, '/', ' ') END"
            "    || ' ' || a.data_type, ', ') WITHIN GROUP (ORDER BY a.position)"
            "    FROM all_arguments a WHERE a.owner = p.owner AND a.package_name = p.object_name"
            "     AND a.object_name = p.procedure_name AND NVL(a.overload, '0') = NVL(p.overload, '0')"
            "     AND a.data_level = 0 AND a.position > 0 AND a.argument_name IS NOT NULL),"
            " (SELECT MAX(a.data_type) FROM all_arguments a WHERE a.owner = p.owner AND a.package_name = p.object_name"
            "     AND a.object_name = p.procedure_name AND NVL(a.overload, '0') = NVL(p.overload, '0')"
            "     AND a.data_level = 0 AND a.position = 0)"
            " FROM all_procedures p WHERE p.owner = " + owner + " AND p.object_name = " + name +
            " AND p.procedure_name IS NOT NULL ORDER BY p.subprogram_id");
        for (const Row& r : rows) {
            ObjectMember m;
            m.kind = r[2].null ? K::Procedure : K::Function;
            m.name = r[0].text;
            m.detail = "(" + r[1].text + ")" + (r[2].null ? "" : " RETURN " + r[2].text);
            out.push_back(std::move(m));
        }
        return out;
    }

    // A collection type (VARRAY / nested table) has an element type instead of attributes.
    for (const Row& r : Query("SELECT CASE c.coll_type WHEN 'TABLE' THEN 'TABLE OF ' ELSE 'VARRAY(' || c.upper_bound || ') OF ' END || " +
                              SizedType("c.elem_type_name", "c.") + " FROM all_coll_types c WHERE c.owner = " + owner +
                              " AND c.type_name = " + name)) {
        ObjectMember m;
        m.kind = K::Element;
        m.detail = r[0].text;
        out.push_back(std::move(m));
    }
    for (const Row& r : Query("SELECT a.attr_name, " + SizedType("a.attr_type_name", "a.") +
                              " FROM all_type_attrs a WHERE a.owner = " + owner + " AND a.type_name = " + name +
                              " ORDER BY a.attr_no")) {
        ObjectMember m;
        m.kind = K::Attribute;
        m.name = r[0].text;
        m.detail = r[1].text;
        out.push_back(std::move(m));
    }
    // Methods, without the implicit SELF parameter. METHOD_TYPE is MAP, ORDER or PUBLIC; only
    // the first two say something.
    for (const Row& r : Query(
             "SELECT m.method_name, m.method_type,"
             " (SELECT LISTAGG(LOWER(p.param_name) || ' ' || p.param_type_name, ', ') WITHIN GROUP (ORDER BY p.param_no)"
             "    FROM all_method_params p WHERE p.owner = m.owner AND p.type_name = m.type_name"
             "     AND p.method_name = m.method_name AND p.method_no = m.method_no AND p.param_name <> 'SELF'),"
             " (SELECT MAX(r.result_type_name) FROM all_method_results r WHERE r.owner = m.owner AND r.type_name = m.type_name"
             "     AND r.method_name = m.method_name AND r.method_no = m.method_no)"
             " FROM all_type_methods m WHERE m.owner = " + owner + " AND m.type_name = " + name +
             " ORDER BY m.method_no")) {
        ObjectMember m;
        m.kind = K::Method;
        m.name = r[0].text;
        m.detail = (r[1].text == "PUBLIC" ? std::string() : r[1].text + " ") + "(" + r[2].text + ")" +
                   (r[3].null ? std::string() : " RETURN " + r[3].text);
        out.push_back(std::move(m));
    }
    return out;
}

std::vector<ObjectInfo> OracleConnection::Search(const std::string& text, size_t limit) {
    std::string pattern = "%";
    for (char c : Narrow(ToUpperAscii(Widen(text)))) {
        if (c == '%' || c == '_' || c == '\\') pattern += '\\';
        pattern += c;
    }
    pattern += '%';
    const std::string p = Lit(pattern);
    // Objects before columns, and only in the schemas the tree shows (see kUserSchemas):
    // matching across SYS's tens of thousands of objects would be slow and useless.
    const auto rows = Query(
        std::string("WITH s AS (") + kUserSchemas + ")"
        " SELECT owner_, name_, type_, detail_ FROM ("
        "  SELECT o.owner owner_, o.object_name name_, o.object_type type_, NULL detail_, 0 col_ FROM all_objects o"
        "   WHERE o.owner IN (SELECT username FROM s) AND o.object_type IN " + kObjectTypes +
        "   AND o.generated = 'N' AND UPPER(o.object_name) LIKE " + p + " ESCAPE '\\'"
        "  UNION ALL"
        "  SELECT c.owner, c.table_name, o.object_type, c.column_name, 1 FROM all_tab_columns c"
        "   JOIN all_objects o ON o.owner = c.owner AND o.object_name = c.table_name AND o.object_type IN ('TABLE', 'VIEW')"
        "   WHERE c.owner IN (SELECT username FROM s) AND UPPER(c.column_name) LIKE " + p + " ESCAPE '\\'"
        " ) ORDER BY col_, owner_, name_, detail_ FETCH FIRST " + std::to_string(limit) + " ROWS ONLY");
    std::vector<ObjectInfo> out;
    for (const Row& r : rows) out.push_back({r[0].text, r[1].text, TypeOf(r[2].text), r[3].null ? std::string() : r[3].text});
    return out;
}

// --- schema browser tabs (issue #34) ---------------------------------------------------------
//
// All from the ALL_* views, which every login can read and which show what that login may see.
// Where a fuller answer needs a DBA view (segment sizes, other users' audit options) the DBA
// form is tried first and the ALL_/USER_ form is the fallback, so a DBA sees everything and
// an ordinary login still sees what it is allowed to. LONG columns (SEARCH_CONDITION,
// HIGH_VALUE) may only be selected plainly - never in a UNION, function or WHERE - which is
// why those queries stand alone.

namespace {

// The columns of a constraint, in key order.
std::string ConsColumns(const std::string& owner, const std::string& name) {
    return "(SELECT LISTAGG(x.column_name, ', ') WITHIN GROUP (ORDER BY x.position) FROM all_cons_columns x"
           " WHERE x.owner = " + owner + " AND x.constraint_name = " + name + ")";
}

// Megabytes of the segments that match `filter` (on s.*): from DBA_SEGMENTS, or for the
// login's own objects from USER_SEGMENTS (ALL_SEGMENTS does not exist).
std::string SegmentMb(bool dba, const std::string& owner, const std::string& filter) {
    if (dba)
        return "(SELECT ROUND(SUM(s.bytes) / 1048576, 2) FROM dba_segments s WHERE s.owner = " + owner + " AND " + filter + ")";
    return "CASE WHEN " + owner + " = USER THEN (SELECT ROUND(SUM(s.bytes) / 1048576, 2) FROM user_segments s WHERE " +
           filter + ") END";
}

}  // namespace

std::vector<DetailQuery> OracleConnection::DetailQueries(const ObjectInfo& o, DetailTab tab) {
    const std::string O = Lit(o.schema), N = Lit(o.name), T = Lit(MetadataType(o.type));
    auto one = [](std::string sql) { return std::vector<DetailQuery>{{std::move(sql)}}; };
    switch (tab) {
        case DetailTab::Columns:  // an index's; a table's and view's come from TableColumns
            // COLUMN_EXPRESSION is a LONG (no NVL): a function-based key shows it beside the
            // SYS_NC column Oracle made for it.
            return one("SELECT ic.column_position \"#\", ic.column_name \"Column\", ic.descend \"Order\","
                       " e.column_expression \"Expression\""
                       " FROM all_ind_columns ic LEFT JOIN all_ind_expressions e ON e.index_owner = ic.index_owner"
                       "  AND e.index_name = ic.index_name AND e.column_position = ic.column_position"
                       " WHERE ic.index_owner = " + O + " AND ic.index_name = " + N + " ORDER BY ic.column_position");

        case DetailTab::Constraints:
            return one("SELECT c.constraint_name \"Constraint\","
                       " DECODE(c.constraint_type, 'P', 'Primary key', 'U', 'Unique', 'R', 'Foreign key', 'C', 'Check',"
                       "  'V', 'Check option', 'O', 'Read only', c.constraint_type) \"Type\", " +
                       ConsColumns("c.owner", "c.constraint_name") + " \"Columns\", c.search_condition \"Condition\","
                       " (SELECT r.owner || '.' || r.table_name || ' (' || r.constraint_name || ')' FROM all_constraints r"
                       "   WHERE r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name) \"References\","
                       " c.delete_rule \"On delete\", c.status \"Status\", c.validated \"Validated\", c.deferrable \"Deferrable\","
                       " c.deferred \"Deferred\", c.index_name \"Index\", c.generated \"Name\", c.last_change \"Last change\""
                       " FROM all_constraints c WHERE c.owner = " + O + " AND c.table_name = " + N +
                       " ORDER BY DECODE(c.constraint_type, 'P', 1, 'U', 2, 'R', 3, 'C', 4, 5), c.constraint_name");

        case DetailTab::Referential: {
            // Both directions, so "what breaks if I delete from this?" is one look. Columns is
            // always this table's side, Their columns the other table's.
            DetailQuery q;
            q.sql = "SELECT 'References' \"Direction\", c.constraint_name \"Constraint\", " +
                    ConsColumns("c.owner", "c.constraint_name") + " \"Columns\", r.owner \"Schema\", r.table_name \"Table\", " +
                    ConsColumns("r.owner", "r.constraint_name") + " \"Their columns\", c.delete_rule \"On delete\", c.status \"Status\""
                    " FROM all_constraints c JOIN all_constraints r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name"
                    " WHERE c.owner = " + O + " AND c.table_name = " + N + " AND c.constraint_type = 'R'"
                    " UNION ALL"
                    " SELECT 'Referenced by', c.constraint_name, " + ConsColumns("r.owner", "r.constraint_name") +
                    ", c.owner, c.table_name, " + ConsColumns("c.owner", "c.constraint_name") + ", c.delete_rule, c.status"
                    " FROM all_constraints c JOIN all_constraints r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name"
                    " WHERE r.owner = " + O + " AND r.table_name = " + N + " AND c.constraint_type = 'R'"
                    " ORDER BY 1 DESC, 4, 5, 2";
            q.schemaColumn = 3;
            q.nameColumn = 4;
            return {q};
        }

        case DetailTab::Triggers: {
            DetailQuery q;
            q.sql = "SELECT owner \"Schema\", trigger_name \"Trigger\", trigger_type \"Timing\", triggering_event \"Event\","
                    " status \"Enabled\", when_clause \"When\", referencing_names \"Referencing\""
                    " FROM all_triggers WHERE table_owner = " + O + " AND table_name = " + N + " ORDER BY trigger_name";
            q.schemaColumn = 0;
            q.nameColumn = 1;
            q.linkType = ObjectType::Trigger;
            return {q};
        }

        case DetailTab::Partitions:
            if (o.type == ObjectType::Index)
                return one("SELECT p.partition_position \"#\", p.partition_name \"Partition\", p.high_value \"High value\","
                           " p.subpartition_count \"Subpartitions\", p.status \"Status\", p.tablespace_name \"Tablespace\","
                           " p.num_rows \"Rows\", p.leaf_blocks \"Leaf blocks\", p.last_analyzed \"Analysed\""
                           " FROM all_ind_partitions p WHERE p.index_owner = " + O + " AND p.index_name = " + N +
                           " ORDER BY p.partition_position");
            // The method and key repeat on every row: one query, because HIGH_VALUE is a LONG
            // and cannot be unioned with a header row.
            return one("SELECT p.partition_position \"#\", p.partition_name \"Partition\", p.high_value \"High value\","
                       " p.subpartition_count \"Subpartitions\", p.tablespace_name \"Tablespace\", p.num_rows \"Rows\","
                       " p.blocks \"Blocks\", p.last_analyzed \"Analysed\", p.compression \"Compression\","
                       " (SELECT t.partitioning_type || CASE WHEN t.subpartitioning_type <> 'NONE' THEN ' / ' || t.subpartitioning_type END"
                       "   FROM all_part_tables t WHERE t.owner = p.table_owner AND t.table_name = p.table_name) \"Method\","
                       " (SELECT LISTAGG(k.column_name, ', ') WITHIN GROUP (ORDER BY k.column_position) FROM all_part_key_columns k"
                       "   WHERE k.owner = p.table_owner AND k.name = p.table_name AND k.object_type = 'TABLE') \"Key\""
                       " FROM all_tab_partitions p WHERE p.table_owner = " + O + " AND p.table_name = " + N +
                       " ORDER BY p.partition_position");

        case DetailTab::Statistics: {
            std::vector<DetailQuery> out;
            for (bool dba : {true, false}) {
                if (o.type == ObjectType::Index) {
                    out.push_back({"SELECT i.table_owner || '.' || i.table_name \"Table\", i.index_type \"Type\","
                                   " i.uniqueness \"Uniqueness\", i.status \"Status\", i.num_rows \"Rows\","
                                   " i.distinct_keys \"Distinct keys\", i.blevel \"B-tree level\", i.leaf_blocks \"Leaf blocks\","
                                   " i.clustering_factor \"Clustering factor\", i.avg_leaf_blocks_per_key \"Leaf blocks per key\","
                                   " i.avg_data_blocks_per_key \"Data blocks per key\", i.last_analyzed \"Last analysed\", " +
                                   SegmentMb(dba, "i.owner", "s.segment_name = i.index_name") + " \"Size (MB)\","
                                   " i.tablespace_name \"Tablespace\", i.partitioned \"Partitioned\", i.visibility \"Visibility\","
                                   " i.compression \"Compression\", i.logging \"Logging\", TRIM(i.degree) \"Parallel degree\","
                                   " o.created \"Created\", o.last_ddl_time \"Last DDL\""
                                   " FROM all_indexes i JOIN all_objects o ON o.owner = i.owner AND o.object_name = i.index_name"
                                   "  AND o.object_type = 'INDEX'"
                                   " WHERE i.owner = " + O + " AND i.index_name = " + N});
                    continue;
                }
                out.push_back(
                    {"SELECT t.num_rows \"Rows\", t.blocks \"Blocks\", t.avg_row_len \"Average row length\","
                     " t.chain_cnt \"Chained rows\", t.sample_size \"Sample size\", t.last_analyzed \"Last analysed\","
                     " (SELECT st.stale_stats FROM all_tab_statistics st WHERE st.owner = t.owner AND st.table_name = t.table_name"
                     "   AND st.object_type = 'TABLE') \"Stale statistics\", " +
                     SegmentMb(dba, "t.owner", "s.segment_name = t.table_name") + " \"Table size (MB)\", " +
                     SegmentMb(dba, "t.owner",
                               "s.segment_name IN (SELECT i.index_name FROM all_indexes i WHERE i.table_owner = t.owner"
                               " AND i.table_name = t.table_name)") +
                     " \"Index size (MB)\", " +
                     SegmentMb(dba, "t.owner",
                               "s.segment_name IN (SELECT l.segment_name FROM all_lobs l WHERE l.owner = t.owner"
                               " AND l.table_name = t.table_name)") +
                     " \"LOB size (MB)\","
                     " t.tablespace_name \"Tablespace\", t.partitioned \"Partitioned\", t.temporary \"Temporary\","
                     " t.iot_type \"Index organised\", t.compression \"Compression\", t.logging \"Logging\","
                     " TRIM(t.degree) \"Parallel degree\", TRIM(t.cache) \"Cache\", t.row_movement \"Row movement\","
                     " o.created \"Created\", o.last_ddl_time \"Last DDL\", o.status \"Status\", cm.comments \"Comment\""
                     " FROM all_tables t JOIN all_objects o ON o.owner = t.owner AND o.object_name = t.table_name"
                     "  AND o.object_type = 'TABLE'"
                     " LEFT JOIN all_tab_comments cm ON cm.owner = t.owner AND cm.table_name = t.table_name"
                     " WHERE t.owner = " + O + " AND t.table_name = " + N});
            }
            return out;
        }

        case DetailTab::Grants: {
            const std::string table = "SELECT grantee \"Grantee\", privilege \"Privilege\", NULL \"Column\", grantable \"Grantable\","
                                      " hierarchy \"Hierarchy\", grantor \"Grantor\" FROM all_tab_privs WHERE table_schema = " + O +
                                      " AND table_name = " + N;
            return {{table + " UNION ALL SELECT grantee, privilege, column_name, grantable, NULL, grantor FROM all_col_privs"
                             " WHERE table_schema = " + O + " AND table_name = " + N + " ORDER BY 1, 2, 3"},
                    {table + " ORDER BY 1, 2"}};
        }

        case DetailTab::Synonyms:
            return one("SELECT owner \"Schema\", synonym_name \"Synonym\", db_link \"Database link\" FROM all_synonyms"
                       " WHERE table_owner = " + O + " AND table_name = " + N + " ORDER BY owner, synonym_name");

        case DetailTab::UsedBy: {
            DetailQuery q;
            q.sql = "SELECT owner \"Schema\", name \"Object\", type \"Type\", dependency_type \"Dependency\" FROM all_dependencies"
                    " WHERE referenced_owner = " + O + " AND referenced_name = " + N + " AND referenced_type = " + T +
                    " AND NOT (owner = " + O + " AND name = " + N + ") ORDER BY type, owner, name";
            q.schemaColumn = 0;
            q.nameColumn = 1;
            q.typeColumn = 2;
            return {q};
        }

        case DetailTab::Uses: {
            // SYS.STANDARD is what every PL/SQL unit depends on; listing it says nothing.
            DetailQuery q;
            q.sql = "SELECT referenced_owner \"Schema\", referenced_name \"Object\", referenced_type \"Type\","
                    " referenced_link_name \"Database link\", dependency_type \"Dependency\" FROM all_dependencies"
                    " WHERE owner = " + O + " AND name = " + N + " AND type IN (" + T + ", " + T + " || ' BODY')"
                    " AND NOT (referenced_owner = " + O + " AND referenced_name = " + N + ")"
                    " AND NOT (referenced_owner = 'SYS' AND referenced_name IN ('STANDARD', 'SYS_STUB_FOR_PURITY_ANALYSIS'))"
                    " ORDER BY referenced_type, referenced_owner, referenced_name";
            q.schemaColumn = 0;
            q.nameColumn = 1;
            q.typeColumn = 2;
            return {q};
        }

        case DetailTab::Auditing: {
            // Three kinds of object auditing: unified policies (12c+, needs AUDIT_VIEWER),
            // traditional AUDIT options (DBA_OBJ_AUDIT_OPTS, or USER_ for your own tables) and
            // fine-grained policies (ALL_AUDIT_POLICIES, readable by anyone). Each fallback
            // drops the part most likely to be what failed.
            std::string user;
            try {
                const auto rows = Query("SELECT USER FROM dual");
                if (!rows.empty()) user = rows[0][0].text;
            } catch (const DbError&) {
            }
            const bool own = user == o.schema;
            const std::string traditional =
                "SELECT 'Audit option' \"Kind\", opt \"Name\", val \"Setting\" FROM ("
                " SELECT alt, aud, com, del, gra, ind, ins, loc, ren, sel, upd, fbk FROM " +
                std::string(own ? "user_obj_audit_opts WHERE " : "dba_obj_audit_opts WHERE owner = " + O + " AND ") +
                "object_name = " + N + " AND object_type = 'TABLE')"
                " UNPIVOT (val FOR opt IN (alt AS 'ALTER', aud AS 'AUDIT', com AS 'COMMENT', del AS 'DELETE', gra AS 'GRANT',"
                "  ind AS 'INDEX', ins AS 'INSERT', loc AS 'LOCK', ren AS 'RENAME', sel AS 'SELECT', upd AS 'UPDATE',"
                "  fbk AS 'FLASHBACK'))"
                " WHERE val <> '-/-'";
            const std::string fga =
                "SELECT 'Fine-grained policy', policy_name, NVL(policy_column, 'any column') ||"
                " CASE WHEN enabled <> 'YES' THEN ' (disabled)' END FROM all_audit_policies"
                " WHERE object_schema = " + O + " AND object_name = " + N;
            const std::string unified =
                "SELECT 'Unified policy' \"Kind\", p.policy_name \"Name\", p.audit_option || CASE WHEN NOT EXISTS (SELECT 1 FROM"
                " audit_unified_enabled_policies e WHERE e.policy_name = p.policy_name) THEN ' (not enabled)' END \"Setting\""
                " FROM audit_unified_policies p WHERE p.object_schema = " + O + " AND p.object_name = " + N;
            return {{unified + " UNION ALL " + traditional + " UNION ALL " + fga},
                    {traditional + " UNION ALL " + fga},
                    // On the test server: ALL_AUDIT_POLICIES is a public synonym over a view that is not there
                    // (its catalog is incomplete, issue #25), which sank the traditional options too.
                    {traditional},
                    {"SELECT 'Fine-grained policy' \"Kind\", policy_name \"Name\", NVL(policy_column, 'any column') ||"
                     " CASE WHEN enabled <> 'YES' THEN ' (disabled)' END \"Setting\" FROM all_audit_policies"
                     " WHERE object_schema = " + O + " AND object_name = " + N}};
        }

        case DetailTab::Errors:
            return one("SELECT type \"Part\", line \"Line\", position \"Column\", attribute \"Severity\", text \"Message\""
                       " FROM all_errors WHERE owner = " + O + " AND name = " + N + " ORDER BY type, sequence");

        case DetailTab::Arguments: {
            const std::string type =
                " CASE WHEN type_name IS NOT NULL THEN type_owner || '.' || type_name ||"
                " CASE WHEN type_subname IS NOT NULL THEN '.' || type_subname END ELSE NVL(pls_type, data_type) END \"Type\"";
            const std::string name = " NVL(argument_name, CASE WHEN position = 0 THEN '(return)' END) \"Argument\",";
            if (o.type == ObjectType::Package)
                // A routine without arguments still has one row (no name, no type): kept, so
                // every routine of the package is listed.
                return one("SELECT object_name \"Routine\", overload \"Overload\", position \"#\"," + name +
                           " in_out \"Mode\"," + type + ", defaulted \"Has default\" FROM all_arguments"
                           " WHERE owner = " + O + " AND package_name = " + N + " AND data_level = 0"
                           " ORDER BY object_name, overload, sequence");
            return one("SELECT position \"#\"," + name + " in_out \"Mode\"," + type + ", defaulted \"Has default\""
                       " FROM all_arguments WHERE owner = " + O + " AND object_name = " + N + " AND package_name IS NULL"
                       " AND data_level = 0 AND data_type IS NOT NULL ORDER BY sequence");
        }

        case DetailTab::Attributes:
            return one("SELECT attr_no \"#\", attr_name \"Attribute\", CASE WHEN attr_type_owner IS NOT NULL THEN"
                       " attr_type_owner || '.' END || " + SizedType("attr_type_name", "") + " \"Type\", inherited \"Inherited\""
                       " FROM all_type_attrs WHERE owner = " + O + " AND type_name = " + N + " ORDER BY attr_no");

        case DetailTab::Methods:
            return one("SELECT method_no \"#\", method_name \"Method\", method_type \"Kind\", parameters \"Parameters\","
                       " results \"Results\", final \"Final\", instantiable \"Instantiable\", overriding \"Overriding\","
                       " inherited \"Inherited\" FROM all_type_methods WHERE owner = " + O + " AND type_name = " + N +
                       " ORDER BY method_no");

        case DetailTab::Properties:
            switch (o.type) {
                case ObjectType::View: {
                    const std::string from =
                        " FROM all_views v JOIN all_objects o ON o.owner = v.owner AND o.object_name = v.view_name"
                        "  AND o.object_type = 'VIEW'"
                        " LEFT JOIN all_tab_comments cm ON cm.owner = v.owner AND cm.table_name = v.view_name"
                        " WHERE v.owner = " + O + " AND v.view_name = " + N;
                    return {{"SELECT o.status \"Status\", o.created \"Created\", o.last_ddl_time \"Last DDL\","
                             " v.text_length \"Query length\", v.read_only \"Read only\", v.editioning_view \"Editioning view\","
                             " cm.comments \"Comment\"" + from},
                            {"SELECT o.status \"Status\", o.created \"Created\", o.last_ddl_time \"Last DDL\","
                             " v.text_length \"Query length\", cm.comments \"Comment\"" + from}};  // 11g: no READ_ONLY
                }
                case ObjectType::Trigger:
                    return one("SELECT t.table_owner || '.' || t.table_name \"On\", t.base_object_type \"Object type\","
                               " t.trigger_type \"Timing\", t.triggering_event \"Event\", t.status \"Enabled\","
                               " t.when_clause \"When\", t.referencing_names \"Referencing\", t.action_type \"Action\","
                               " o.status \"Status\", o.created \"Created\", o.last_ddl_time \"Last DDL\""
                               " FROM all_triggers t JOIN all_objects o ON o.owner = t.owner AND o.object_name = t.trigger_name"
                               "  AND o.object_type = 'TRIGGER'"
                               " WHERE t.owner = " + O + " AND t.trigger_name = " + N);
                case ObjectType::Sequence:
                    return one("SELECT s.min_value \"Minimum\", s.max_value \"Maximum\", s.increment_by \"Increment\","
                               " s.cycle_flag \"Cycles\", s.order_flag \"Ordered\", s.cache_size \"Cache\","
                               " s.last_number \"Last number cached\", o.created \"Created\","  // 12.1: aliases <= 30 characters
                               " o.last_ddl_time \"Last DDL\""
                               " FROM all_sequences s JOIN all_objects o ON o.owner = s.sequence_owner"
                               "  AND o.object_name = s.sequence_name AND o.object_type = 'SEQUENCE'"
                               " WHERE s.sequence_owner = " + O + " AND s.sequence_name = " + N);
                default:
                    return one("SELECT o.object_type \"Type\", o.status \"Status\","
                               " (SELECT b.status FROM all_objects b WHERE b.owner = o.owner AND b.object_name = o.object_name"
                               "   AND b.object_type = o.object_type || ' BODY') \"Body status\","
                               " o.created \"Created\", o.last_ddl_time \"Last DDL\", o.timestamp \"Specification timestamp\","
                               " (SELECT COUNT(*) FROM all_source s WHERE s.owner = o.owner AND s.name = o.object_name"
                               "   AND s.type = o.object_type) \"Lines\","
                               " (SELECT MAX(p.authid) FROM all_procedures p WHERE p.owner = o.owner"
                               "   AND p.object_name = o.object_name) \"Runs with rights of\","
                               " (SELECT MAX(p.deterministic) FROM all_procedures p WHERE p.owner = o.owner"
                               "   AND p.object_name = o.object_name AND p.procedure_name IS NULL) \"Deterministic\","
                               " (SELECT MAX(p.pipelined) FROM all_procedures p WHERE p.owner = o.owner"
                               "   AND p.object_name = o.object_name AND p.procedure_name IS NULL) \"Pipelined\""
                               " FROM all_objects o WHERE o.owner = " + O + " AND o.object_name = " + N +
                               " AND o.object_type = " + T);
            }

        default: return {};
    }
}

// Issue #48. Both read V$ views, which need SELECT_CATALOG_ROLE (or SELECT ANY DICTIONARY):
// without it the page shows ORA-00942, which names the cause better than an empty grid.
// Aliases stay under 30 characters for servers before 12.2 (ORA-00972, as on the test server).
std::vector<DetailQuery> OracleConnection::MonitorQueries(MonitorView view) {
    const std::string mine = "CASE WHEN s.client_info = " + ThisAppTagLiteral() + " THEN 'Yes' END";
    if (view == MonitorView::TopSql) {
        // Issue #96. V$SQLAREA: one row per statement, its child cursors added up. The figures
        // are since the statement was first cached, so a statement aged out of the shared pool
        // is gone from here. Not V$SQL_MONITOR or the AWR views: those are the Tuning and
        // Diagnostics Packs, licences of their own. SQL_FULLTEXT is the whole statement (the
        // driver reads a CLOB whole), so Open in editor has all of it; SQL_TEXT stops at 1000.
        // SYS's own recursive statements are left out: they are the server talking to itself.
        DetailQuery q;
        q.sql = "SELECT * FROM (SELECT s.sql_id \"SQL ID\", s.parsing_schema_name \"Schema\", s.executions \"Executions\","
                " ROUND(s.elapsed_time / 1e6, 3) \"Elapsed (s)\", ROUND(s.cpu_time / 1e6, 3) \"CPU (s)\","
                " ROUND(s.elapsed_time / NULLIF(s.executions, 0) / 1000, 3) \"Per run (ms)\", s.buffer_gets \"Buffer gets\","
                " s.disk_reads \"Disk reads\", s.rows_processed \"Rows\", s.last_active_time \"Last run\", s.module \"Module\","
                " s.sql_fulltext \"Statement\""
                " FROM v$sqlarea s WHERE s.parsing_schema_name <> 'SYS' AND s.executions > 0"
                " ORDER BY s.elapsed_time DESC) WHERE ROWNUM <= 200";
        return {q};
    }
    if (view == MonitorView::Sessions) {
        // V$SQLAREA rather than V$SQL: one row per SQL_ID, where V$SQL has one per child
        // cursor and would repeat the session. Background processes are left out (TYPE).
        // Issue #57: the columns this page is opened for first - who, what state, who blocks
        // it, what it waits on and runs - and the long identifying ones (Program, Module) last.
        // Issue #56: "This app" marks this process's own sessions by CLIENT_INFO; the session
        // running this query is left out.
        DetailQuery q;
        q.sessionColumn = 0;  // issue #59: SID and SERIAL# name the session to kill
        q.serialColumn = 15;
        q.sql = "SELECT s.sid \"SID\", s.username \"User\", " + mine + " \"This app\", s.status \"Status\","
                " s.blocking_session \"Blocked by\", s.event \"Waiting on\", s.last_call_et \"In this state (s)\","
                " q.sql_text \"Statement\", s.seconds_in_wait \"Waited (s)\", s.machine \"Machine\", s.osuser \"OS user\","
                " s.program \"Program\", s.module \"Module\", s.sql_id \"SQL ID\", s.logon_time \"Logged on\","
                " s.serial# \"Serial#\""
                " FROM v$session s LEFT JOIN v$sqlarea q ON q.sql_id = s.sql_id"
                " WHERE s.type = 'USER' AND s.sid <> SYS_CONTEXT('USERENV', 'SID')"
                " ORDER BY CASE s.status WHEN 'ACTIVE' THEN 0 ELSE 1 END, s.username, s.sid";
        return {q};
    }
    // TM locks name their table in ID1. A TX lock names no object, but a session waiting for
    // one records the object it is waiting on in ROW_WAIT_OBJ#, which is what the user wants
    // to see ("who is stuck on ORDERS"). DBA_OBJECTS first, so other schemas' objects are
    // named; ALL_OBJECTS for a login without it. Blockers first, then waiters.
    auto locks = [&](const char* objects) {
        const std::string mode = "DECODE(%, 0, 'None', 1, 'Null', 2, 'Row share', 3, 'Row exclusive', 4, 'Share',"
                                 " 5, 'Share row exclusive', 6, 'Exclusive', TO_CHAR(%))";
        auto modeOf = [&](const std::string& column) {
            std::string s = mode;
            for (size_t p; (p = s.find('%')) != std::string::npos;) s.replace(p, 1, column);
            return s;
        };
        DetailQuery q;
        q.sql = "SELECT l.sid \"SID\", s.serial# \"Serial#\", s.username \"User\", " + mine + " \"This app\", s.status \"Status\","
                " DECODE(l.type, 'TM', 'Table (TM)', 'TX', 'Transaction (TX)', 'UL', 'User (UL)', l.type) \"Lock\", " +
                modeOf("l.lmode") + " \"Held\", " + modeOf("l.request") + " \"Requested\","
                " o.owner \"Owner\", o.object_name \"Object\", o.object_type \"Object type\","
                " l.ctime \"Seconds\", DECODE(l.block, 0, 'No', 1, 'Yes', 'Global') \"Blocking others\","
                " s.blocking_session \"Blocked by\""
                " FROM v$lock l JOIN v$session s ON s.sid = l.sid"
                " LEFT JOIN " + objects + " o ON o.object_id ="
                "  CASE WHEN l.type = 'TM' THEN l.id1 WHEN l.request > 0 THEN s.row_wait_obj# END"
                " WHERE l.type IN ('TM', 'TX', 'UL')"
                " ORDER BY l.block DESC, l.request DESC, l.sid";
        q.schemaColumn = 8;
        q.nameColumn = 9;
        q.typeColumn = 10;
        q.sessionColumn = 0;  // issue #59
        q.serialColumn = 1;
        return q;
    };
    return {locks("dba_objects"), locks("all_objects")};
}

}  // namespace sqc
