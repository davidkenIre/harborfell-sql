#pragma once

// MySQL through MariaDB Connector/C (see CMakeLists.txt for why that library).

#include <atomic>
#include <mutex>

#include "Engine.h"

struct st_mysql;
struct st_mysql_res;

namespace sqc {

class MySqlCursor;

class MySqlConnection final : public Connection {
public:
    explicit MySqlConnection(const ConnectionProfile& profile);
    ~MySqlConnection() override;

    EngineKind Kind() const override { return EngineKind::MySql; }
    std::string ServerVersion() const override { return version_; }

    ExecResult Execute(const std::string& sql) override;
    ExecResult Execute(const std::string& sql, const std::vector<BindValue>& binds) override;  // issue #87
    bool NextResult(ExecResult& out) override;
    void Cancel() override;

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
    std::string ExplainStatement(const std::string& sql) const override { return "EXPLAIN " + sql; }

    // Used by the cursor.
    [[noreturn]] void Throw() const;
    void KillRunningQuery();  // KILL QUERY on a side connection
    void CursorClosed(MySqlCursor* cursor);

private:
    st_mysql* Connect() const;  // a new handle with this profile's options, connected
    ExecResult TakeResult();
    std::vector<Row> Query(const std::string& sql);  // a small, fully read result (catalog)
    std::string Literal(const std::string& value) const;
    std::string Ident(const std::string& name) const;
    void CloseCursor();

    ConnectionProfile profile_;
    st_mysql* db_ = nullptr;
    std::string version_;
    unsigned long threadId_ = 0;
    bool autocommit_ = true;
    MySqlCursor* cursor_ = nullptr;  // the open streamed result, which must close before the next statement
    std::mutex cancelLock_;
};

}  // namespace sqc
