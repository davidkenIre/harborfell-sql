#pragma once

// SQL Server through Microsoft's ODBC Driver for SQL Server (issue #115), by way of Windows' own
// ODBC layer (odbc32), so the exe gains no library to build or ship. The driver is the one
// thing a user installs, as Oracle users install Instant Client; without it the connect says
// which one. ODBC was chosen over the older OLE DB providers and over speaking TDS ourselves:
// it is Microsoft's supported client, it does TLS, Windows authentication and Azure's
// redirects, and its C API fits the Connection interface as closely as MySQL's does.

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "Engine.h"

namespace sqc {

class SqlServerCursor;

class SqlServerConnection final : public Connection {
public:
    explicit SqlServerConnection(const ConnectionProfile& profile);
    ~SqlServerConnection() override;

    EngineKind Kind() const override { return EngineKind::SqlServer; }
    std::string ServerVersion() const override { return version_; }

    ExecResult Execute(const std::string& sql) override;
    ExecResult Execute(const std::string& sql, const std::vector<BindValue>& binds) override;
    bool NextResult(ExecResult& out) override;
    void Cancel() override;

    // PRINT and RAISERROR below severity 11 are T-SQL's DBMS_OUTPUT: they come back as
    // informational messages, collected here whatever the setting, handed over when asked.
    void SetServerOutput(bool on) override { (void)on; }
    std::vector<std::string> TakeServerOutput(bool& more) override;

    void SetAutocommit(bool on) override;
    bool Autocommit() const override { return autocommit_; }
    bool InTransaction() override;
    void Commit() override;
    void Rollback() override;

    std::string CurrentSchema() override;
    void UseSchema(const std::string& schema) override;
    std::string CurrentDatabase() override;
    std::vector<std::string> Databases() override;
    void UseDatabase(const std::string& database) override;

    std::vector<std::string> Schemas() override;
    std::vector<ObjectInfo> Objects(const std::string& schema) override;
    std::vector<ColumnInfo> TableColumns(const std::string& schema, const std::string& table) override;
    std::vector<IndexInfo> TableIndexes(const std::string& schema, const std::string& table) override;
    std::string Ddl(const ObjectInfo& object) override;
    std::string Source(const ObjectInfo& object, bool body) override;
    std::vector<DetailQuery> MonitorQueries(MonitorView view) override;
    std::vector<ObjectInfo> Search(const std::string& text, size_t limit) override;
    // SHOWPLAN has to be alone in its batch, so no single statement shows a plan; Explain goes
    // through plan::Statements instead, which sends the three batches.
    std::string ExplainStatement(const std::string& sql) const override { return sql; }

    // Used by the cursor.
    [[noreturn]] void ThrowStatement(void* stmt);
    void CollectMessages(short handleType, void* handle);
    void CursorFinished(SqlServerCursor* cursor, bool abandoned);

private:
    ExecResult Run(const std::string& sql, const std::vector<BindValue>* binds);
    ExecResult TakeResult();
    void CloseStatement();
    std::vector<Row> Query(const std::string& sql);  // a small, fully read result (catalog)
    std::string Scalar(const std::string& sql);
    std::string TableDdl(const ObjectInfo& o);

    ConnectionProfile profile_;
    void* env_ = nullptr;
    void* dbc_ = nullptr;
    void* stmt_ = nullptr;         // the statement whose results are being read
    bool resultsEnded_ = true;     // stmt_ has no more results to move to
    SqlServerCursor* cursor_ = nullptr;
    std::mutex stmtLock_;          // Cancel runs on another thread: stmt_ is not freed under it
    std::string version_;
    bool autocommit_ = true;
    std::vector<std::string> output_;
};

}  // namespace sqc
