#pragma once

// SQLite through the amalgamation linked into the exe. A "server" is a file; schemas are the
// attached databases (main, temp, and any ATTACHed ones).

#include "Engine.h"

struct sqlite3;
struct sqlite3_stmt;

namespace sqc {

class SqliteConnection final : public Connection {
public:
    explicit SqliteConnection(const ConnectionProfile& profile);
    ~SqliteConnection() override;

    EngineKind Kind() const override { return EngineKind::Sqlite; }
    std::string ServerVersion() const override;

    ExecResult Execute(const std::string& sql) override;
    ExecResult Execute(const std::string& sql, const std::vector<BindValue>& binds) override;  // issue #87
    bool NextResult(ExecResult&) override { return false; }
    void Cancel() override;

    void SetAutocommit(bool on) override { autocommit_ = on; }
    bool Autocommit() const override { return autocommit_; }
    bool InTransaction() override;
    void Commit() override;
    void Rollback() override;

    std::string CurrentSchema() override { return "main"; }
    void UseSchema(const std::string&) override {}

    std::vector<std::string> Schemas() override;
    std::vector<ObjectInfo> Objects(const std::string& schema) override;
    std::vector<ColumnInfo> TableColumns(const std::string& schema, const std::string& table) override;
    std::vector<IndexInfo> TableIndexes(const std::string& schema, const std::string& table) override;
    std::string Ddl(const ObjectInfo& object) override;
    std::string Source(const ObjectInfo& object, bool body) override;
    std::vector<DetailQuery> DetailQueries(const ObjectInfo& object, DetailTab tab) override;  // issue #34
    std::vector<ObjectInfo> Search(const std::string& text, size_t limit) override;
    std::string ExplainStatement(const std::string& sql) const override { return "EXPLAIN QUERY PLAN " + sql; }

    [[noreturn]] void Throw(int rc) const;
    sqlite3* Handle() const { return db_; }

private:
    std::vector<Row> Query(const std::string& sql, const std::vector<std::string>& params = {});
    void Exec(const std::string& sql);

    sqlite3* db_ = nullptr;
    bool autocommit_ = true;
};

}  // namespace sqc
