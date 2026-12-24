#pragma once

// Oracle through ODPI-C (issue #16; see CMakeLists.txt for why that library). ODPI-C loads oci.dll from
// an installed Oracle Client - Instant Client or a full client - at the first connect, so the
// rest of the app never needs one.
//
// Oracle differences the rest of the app relies on this class to absorb:
//   * A plain SQL statement must not end in ";" (ORA-00911); a PL/SQL block must. Execute
//     strips or keeps it (IsPlSqlBlock in Core decides), so selections and scripts copied
//     from SQL*Plus run unchanged.
//   * "EXEC proc(...)" is SQL*Plus shorthand, not SQL: it is run as BEGIN proc(...); END;.
//   * CREATE PROCEDURE with compile errors "succeeds" with ORA-24344; it is reported as a
//     failure listing the errors from ALL_ERRORS, as Toad does.
//   * Dates, timestamps and numbers come back as text formatted by the session's NLS
//     settings, which Connect pins to ISO formats so the grid and CSV export are unambiguous.

#include <optional>

#include "Engine.h"

struct dpiConn;
struct dpiStmt;

namespace sqc {

class OracleConnection final : public Connection {
public:
    explicit OracleConnection(const ConnectionProfile& profile);
    ~OracleConnection() override;

    EngineKind Kind() const override { return EngineKind::Oracle; }
    std::string ServerVersion() const override { return version_; }

    ExecResult Execute(const std::string& sql) override;
    ExecResult Execute(const std::string& sql, const std::vector<BindValue>& binds) override;  // issue #87
    bool NextResult(ExecResult& out) override;
    void Cancel() override;

    void SetServerOutput(bool on) override;                       // issue #86
    std::vector<std::string> TakeServerOutput(bool& more) override;
    void SetAutocommit(bool on) override;
    bool Autocommit() const override { return autocommit_; }
    bool InTransaction() override;
    void Commit() override;
    void Rollback() override;

    std::string CurrentSchema() override;
    void UseSchema(const std::string& schema) override;

    std::vector<std::string> Schemas() override;
    std::vector<ObjectInfo> Objects(const std::string& schema) override;
    std::vector<ColumnInfo> TableColumns(const std::string& schema, const std::string& table) override;
    std::vector<IndexInfo> TableIndexes(const std::string& schema, const std::string& table) override;
    std::string Ddl(const ObjectInfo& object) override;
    std::string Source(const ObjectInfo& object, bool body) override;
    std::vector<DetailQuery> DetailQueries(const ObjectInfo& object, DetailTab tab) override;  // issue #34
    std::vector<DetailQuery> MonitorQueries(MonitorView view) override;                     // issue #48
    std::vector<ObjectInfo> Search(const std::string& text, size_t limit) override;
    std::vector<ObjectMember> Members(const ObjectInfo& object) override;
    std::string ExplainStatement(const std::string& sql) const override { return "EXPLAIN PLAN FOR " + sql; }

    // The last ODPI-C error as a DbError. offsetSql, when given, is the statement it came
    // from: Oracle reports where in it the error is, and the message says which line/column.
    [[noreturn]] void Throw(const std::string* offsetSql = nullptr) const;

    // Issue #49: a PL/SQL block whose answers come back through out-binds :o1 .. :o<outs>,
    // each a VARCHAR2(4000), in order - the debugger's DBMS_DEBUG calls, which answer in OUT
    // parameters and records that only PL/SQL can unpack. A NULL comes back as nullopt. Inputs
    // are literals in the block's text (sqc::debug quotes them). Never commits: DBMS_DEBUG has
    // no transaction of its own, and the target session's is the user's to end.
    std::vector<std::optional<std::string>> RunBlock(const std::string& block, int outs);
    // Whether a transaction is open, as the client library knows it - no round trip and, unlike
    // InTransaction's fallback query, no PL/SQL, so it is safe on a session being debugged
    // (issue #49). nullopt when the client cannot say.
    std::optional<bool> ClientTransactionState() const;

private:
    void Exec(const std::string& sql);                // run one statement, no result
    std::vector<Row> Query(const std::string& sql);  // a small, fully read result (catalog)
    std::string CompileErrors(const std::string& sql);
    std::string ViewScriptFromDictionary(const ObjectInfo& view);  // when DBMS_METADATA can't (issue #25)

    dpiConn* conn_ = nullptr;
    dpiStmt* implicitParent_ = nullptr;  // a PL/SQL block whose DBMS_SQL.RETURN_RESULT sets are being read
    std::string version_;
    bool autocommit_ = true;
    bool ddlTransformsSet_ = false;
};

}  // namespace sqc
