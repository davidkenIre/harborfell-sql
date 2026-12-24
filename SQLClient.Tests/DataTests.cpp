#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "AppPaths.h"
#include "AssistantGit.h"
#include "AssistantTools.h"
#include "ChangeScripts.h"
#include "Code.h"
#include "Engines.h"
#include "Git.h"
#include "HistoryStore.h"
#include "Instances.h"
#include "Json.h"
#include "ObjectActions.h"
#include "TestMySqlServer.h"
#include "ObjectDetails.h"
#include "OracleDebugger.h"
#include "RoutineCall.h"
#include "ProfileStore.h"
#include "Session.h"
#include "TableDesign.h"
#include "SchemaCompare.h"
#include "Plan.h"
#include "McpHost.h"
#include "SshTunnel.h"
#include "TestFramework.h"
#include "Text.h"
#include "TnsNames.h"

using namespace sqc;

namespace {

std::wstring TempPath(const wchar_t* name) {
    wchar_t dir[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    return std::wstring(dir) + L"SQLClientTests-" + std::to_wstring(GetCurrentProcessId()) + L"-" + name;
}

ConnectionProfile SqliteProfile(const std::wstring& file) {
    ConnectionProfile p;
    p.engine = EngineKind::Sqlite;
    p.file = file;
    p.createIfMissing = true;
    return p;
}

struct TempFile {
    std::wstring path;
    explicit TempFile(const wchar_t* name) : path(TempPath(name)) { std::filesystem::remove(path); }
    ~TempFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path + L"-wal", ec);
        std::filesystem::remove(path + L"-shm", ec);
    }
};

// Drives a Session synchronously: waits for events until a predicate over all events so far
// holds, so the tests exercise the real worker threads.
class SessionProbe {
public:
    explicit SessionProbe(const ConnectionProfile& profile)
        : session(profile, [this] {
              std::lock_guard l(lock);
              ++signals;
              cv.notify_all();
          }) {}

    template <class Pred>
    bool WaitFor(Pred done, int seconds = 30) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        for (;;) {
            for (auto& e : session.TakeEvents()) events.push_back(std::move(e));
            if (done()) return true;
            std::unique_lock l(lock);
            if (cv.wait_until(l, deadline, [&] { return signals > seen; }) == false) return false;
            seen = signals;
        }
    }
    bool Has(SessionEvent::Type t) const {
        for (const auto& e : events)
            if (e.type == t) return true;
        return false;
    }
    const SessionEvent* Last(SessionEvent::Type t) const {
        for (auto it = events.rbegin(); it != events.rend(); ++it)
            if (it->type == t) return &*it;
        return nullptr;
    }
    size_t Count(SessionEvent::Type t) const {
        size_t n = 0;
        for (const auto& e : events) n += e.type == t;
        return n;
    }
    size_t RowCount() const {
        size_t n = 0;
        for (const auto& e : events)
            if (e.type == SessionEvent::Type::Rows) n += e.rows.size();
        return n;
    }

    Session session;
    std::vector<SessionEvent> events;
    std::mutex lock;
    std::condition_variable cv;
    int signals = 0, seen = 0;
};

// The test MySQL server (TestMySqlServer.h), or a skip.
ConnectionProfile HouseOrSkip() {
    ConnectionProfile p;
    std::wstring error;
    if (!ReadTestMySqlProfile(p, error)) SKIP(Narrow(error));
    const TestResult t = TestConnection(p);
    if (!t.ok) SKIP("MySQL server unreachable: " + Narrow(t.message));
    return p;
}

// Issue #91: an import over several batches, with a bad row in one of them: that batch goes
// again a row at a time, the bad row is refused with its line and reason, and the rest load.
void ImportsWithRefusals(const ConnectionProfile& profile, Dialect dialect, const std::string& table) {
    SessionProbe probe(profile);
    probe.session.Connect(false);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    auto data = std::make_shared<import::Table>();
    data->header = {"id", "name", "born"};
    for (int i = 1; i <= 1205; ++i) data->rows.push_back({std::to_string(i), "n" + std::to_string(i), "02/03/2001"});
    data->rows[700][1].clear();  // NOT NULL
    data->rows[701][0] = "5";    // the key again
    import::Plan plan;
    std::vector<std::wstring> taken;
    const bool oracle = dialect == Dialect::Oracle;
    plan.table = Widen(table);
    for (const auto& h : data->header) plan.columns.push_back(import::ColumnName(h, dialect, taken));
    plan.create = Widen("CREATE TABLE " + table + (oracle ? " (ID NUMBER(10) PRIMARY KEY, NAME VARCHAR2(20) NOT NULL, BORN DATE)"
                                                          : " (id INTEGER PRIMARY KEY, name TEXT NOT NULL, born TEXT)"));
    plan.source = {0, 1, 2};
    plan.kinds = {import::Kind::Integer, import::Kind::Text, import::Kind::Date};
    plan.dates = import::DateOrder::Dmy;
    plan.firstLine = 2;
    probe.session.Import(plan, data, dialect);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::ImportFinished); }, 120));
    const auto* done = probe.Last(SessionEvent::Type::ImportFinished);
    CHECK(done && !done->error && !done->cancelled);
    CHECK_EQ(done->count, 1203u);
    CHECK_EQ(done->affected, 2);
    CHECK(done->names.size() == 2 && done->names[0].rfind("row 702: ", 0) == 0 && done->names[1].rfind("row 703: ", 0) == 0);
    CHECK(!done->pendingChanges);  // committed at the end
    CHECK(probe.Count(SessionEvent::Type::ImportProgress) >= 3);
    probe.events.clear();
    probe.session.Run({"SELECT COUNT(*), MAX(" + std::string(oracle ? "TO_CHAR(BORN, 'YYYY-MM-DD')" : "born") + ") FROM " + table,
                       "DROP TABLE " + table + (oracle ? " PURGE" : "")},
                      {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    const SessionEvent* rows = probe.Last(SessionEvent::Type::Rows);
    CHECK(rows && rows->rows[0][0].text == "1203" && rows->rows[0][1].text == "2001-03-02");
}
}  // namespace

// --- SQLite engine -------------------------------------------------------------------------

// Issue #87: SQLite binds by name as written and bare "?" by place; a number binds as a number.
// Issue #131: only a plain name makes a profile, so a typo cannot point the app at another
// key or folder ("..\\x", a path, spaces). This run has no profile: everything is as before.
TEST(SettingsProfileNamesArePlain) {
    using sqc::ValidProfileName;
    CHECK(ValidProfileName(L"screenshots") && ValidProfileName(L"demo-2") && ValidProfileName(L"A1"));
    CHECK(!ValidProfileName(L"") && !ValidProfileName(L"..\\x") && !ValidProfileName(L"a b") && !ValidProfileName(L"a/b"));
    CHECK(!ValidProfileName(std::wstring(33, L'a')));
    CHECK(sqc::ProfileSuffix().empty() && sqc::SettingsKey() == L"Software\\HarborfellSQL" && sqc::ProfileName().empty());
}

TEST(SqliteBindsVariables) {
    TempFile db(L"binds.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE t (id INTEGER, name TEXT)");
    c->Execute("INSERT INTO t VALUES (1, 'it''s'), (2, 'b')");
    using T = BindValue::Type;
    auto r = c->Execute("SELECT name, typeof(?), ? + 1 FROM t WHERE id = :id OR name = $n",
                        {{":id", T::Number, "1"}, {"", T::Null, ""}, {"", T::Number, "41"}, {"$n", T::Text, "nobody' OR 1=1 --"}});
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "it's");
    CHECK(row[1].text == "null");
    CHECK(row[2].text == "42");
    CHECK(!r.cursor->Fetch(row));  // the quote in the value stayed data
}

TEST(SqliteRunsDdlDmlAndQueries) {
    TempFile db(L"engine.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, amount REAL, data BLOB)");
    CHECK_EQ(c->Execute("INSERT INTO t (name, amount, data) VALUES ('a', 1.5, x'00FF'), ('b', NULL, NULL)").affectedRows, 2);
    auto r = c->Execute("SELECT id, name, amount, data, count(*) OVER () AS n FROM t ORDER BY id");
    CHECK(r.cursor != nullptr);
    Row row;
    CHECK(r.cursor->Fetch(row));
    const auto& cols = r.cursor->Columns();
    CHECK_EQ(cols.size(), 5u);
    CHECK(cols[0].numeric);
    CHECK(!cols[1].numeric);
    CHECK(cols[4].numeric);  // untyped expression: numeric from the first row's value
    CHECK(row[1].text == "a");
    CHECK(row[3].text == "0x00FF");
    CHECK(r.cursor->Fetch(row));
    CHECK(row[2].null);
    CHECK(!r.cursor->Fetch(row));
}

TEST(SqliteErrorsCarryTheMessage) {
    TempFile db(L"error.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    bool threw = false;
    try {
        c->Execute("SELECT * FROM no_such_table");
    } catch (const DbError& e) {
        threw = std::string(e.what()).find("no_such_table") != std::string::npos;
    }
    CHECK(threw);
}

TEST(SqliteMissingFileIsAnErrorUnlessCreating) {
    ConnectionProfile p = SqliteProfile(TempPath(L"missing.db"));
    p.createIfMissing = false;
    bool threw = false;
    try {
        OpenConnection(p);
    } catch (const DbError&) {
        threw = true;
    }
    CHECK(threw);
}

TEST(SqliteAutocommitOffNeedsCommit) {
    TempFile db(L"tx.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE t (n INTEGER)");
    c->SetAutocommit(false);
    c->Execute("INSERT INTO t VALUES (1)");
    CHECK(c->InTransaction());
    c->Rollback();
    CHECK(!c->InTransaction());
    c->Execute("INSERT INTO t VALUES (2)");
    c->Commit();
    auto r = c->Execute("SELECT group_concat(n) FROM t");
    Row row;
    CHECK(r.cursor->Fetch(row));
    CHECK(row[0].text == "2");
}

TEST(SqliteCatalog) {
    TempFile db(L"catalog.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE customers (id INTEGER PRIMARY KEY, email TEXT NOT NULL UNIQUE, created TEXT DEFAULT 'now')");
    c->Execute("CREATE VIEW v_customers AS SELECT id, email FROM customers");
    c->Execute("CREATE INDEX customers_created ON customers(created)");
    const auto objects = c->Objects("main");
    CHECK_EQ(objects.size(), 3u);
    const auto cols = c->TableColumns("main", "customers");
    CHECK_EQ(cols.size(), 3u);
    CHECK(cols[0].key == "PRI");
    CHECK(!cols[1].nullable);
    CHECK(cols[2].defaultValue == "'now'");
    const auto idx = c->TableIndexes("main", "customers");
    CHECK_EQ(idx.size(), 2u);
    CHECK(c->Ddl({"main", "customers", ObjectType::Table, {}}).find("CREATE TABLE customers") == 0);
    const auto found = c->Search("mail", 10);
    CHECK(!found.empty());
    CHECK(found.back().detail == "email");
}

// --- Session (real worker threads) -----------------------------------------------------------

TEST(SessionRunsAScriptAndStreamsRows) {
    TempFile db(L"session.db");
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));

    RunOptions options;
    options.fetchLimit = 1000;
    probe.session.Run({"CREATE TABLE n (v INTEGER)",
                       "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 2500) "
                       "INSERT INTO n SELECT x FROM c",
                       "SELECT v FROM n ORDER BY v"},
                      options);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    CHECK_EQ(probe.RowCount(), 1000u);
    const auto* result = probe.Last(SessionEvent::Type::ResultFinished);
    CHECK(result && result->limited && result->count == 1000);
    int finished = 0;
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::StatementFinished) {
            CHECK(!e.error);
            ++finished;
        }
    CHECK_EQ(finished, 3);
}

// Issue #90: a SQLite rebuild keeps the table's rows, check, index and trigger, and - with
// foreign keys on, as the app runs SQLite - cascades nothing into the tables that reference it.
TEST(SqliteTableDesignRebuildsSafely) {
    TempFile db(L"design.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    auto rows = [&](const std::string& sql) {
        std::vector<Row> out;
        auto r = c->Execute(sql);
        Row row;
        if (r.cursor)
            while (r.cursor->Fetch(row)) out.push_back(row);
        return out;
    };
    c->Execute("CREATE TABLE parent (id INTEGER PRIMARY KEY, name TEXT CONSTRAINT short CHECK (length(name) < 20), note TEXT)");
    c->Execute("CREATE INDEX ix_parent_name ON parent (name)");
    c->Execute("CREATE TRIGGER tr_parent AFTER INSERT ON parent BEGIN UPDATE parent SET note = 'new' WHERE id = NEW.id; END");
    c->Execute("CREATE TABLE child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES parent (id) ON DELETE CASCADE)");
    c->Execute("INSERT INTO parent (id, name) VALUES (1, 'a'), (2, 'b')");
    c->Execute("INSERT INTO child VALUES (10, 1), (11, 2)");
    const ObjectInfo o{"main", "parent", ObjectType::Table, {}};
    using namespace sqc::design;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    Table before = FromCatalog(o, c->TableColumns("main", "parent"), c->TableIndexes("main", "parent"), Dialect::Sqlite);
    ReadForeignKeys(before, rows(ForeignKeysQuery("main", "parent", Dialect::Sqlite)), Dialect::Sqlite);
    ReadSqliteExtras(before, rows(SqliteExtrasQuery("main", "parent")));
    CHECK(before.columns.size() == 3 && before.columns[0].key && before.indexes.size() == 1);
    CHECK(before.checks.size() == 1 && before.checks[0].name == "short" && before.triggers.size() == 1 && before.unsupported.empty());
    Table after = before;
    after.columns[2].nullable = false;  // NOT NULL: a rebuild
    after.columns[2].defaultValue = "'none'";
    const Script s = Alter(before, after, Dialect::Sqlite);
    CHECK(s.rebuild && s.outsideTransaction && s.error.empty());
    for (const auto& sql : s.statements) c->Execute(sql);
    CHECK_EQ(rows("SELECT COUNT(*) FROM child")[0][0].text, std::string("2"));  // nothing cascaded
    CHECK(rows("PRAGMA foreign_key_check").empty());
    CHECK_EQ(rows("SELECT COUNT(*) FROM parent WHERE note = 'new'")[0][0].text, std::string("2"));
    CHECK_EQ(rows("SELECT COUNT(*) FROM sqlite_master WHERE name IN ('ix_parent_name', 'tr_parent')")[0][0].text, std::string("2"));
    CHECK(rows("SELECT \"notnull\" FROM pragma_table_info('parent') WHERE name = 'note'")[0][0].text == "1");
    bool refused = false;
    try {
        c->Execute("INSERT INTO parent (id, name) VALUES (3, 'a name far longer than twenty')");  // the check came across
    } catch (const DbError&) {
        refused = true;
    }
    CHECK(refused);
    refused = false;
    try {
        c->Execute("INSERT INTO child VALUES (12, 99)");  // and child's foreign key still holds
    } catch (const DbError&) {
        refused = true;
    }
    CHECK(refused);
    CHECK(rows("SELECT name FROM sqlite_master WHERE name = 'parent__rebuild'").empty());
    // In place: a new column with a constant default.
    Table now = FromCatalog(o, c->TableColumns("main", "parent"), c->TableIndexes("main", "parent"), Dialect::Sqlite);
    ReadSqliteExtras(now, rows(SqliteExtrasQuery("main", "parent")));
    Table more = now;
    Column added;
    added.name = "rank";
    added.type = "INTEGER";
    added.defaultValue = "0";
    more.columns.push_back(added);
    const Script add = Alter(now, more, Dialect::Sqlite);
    CHECK(!add.rebuild && add.statements.size() == 1);
    for (const auto& sql : add.statements) c->Execute(sql);
    CHECK_EQ(rows("SELECT SUM(rank) FROM parent")[0][0].text, std::string("0"));
}
// Issue #95: two databases' designs loaded by the session, compared, the script run on the
// target - and then nothing is left to change.
TEST(SqliteSchemaCompareConverges) {
    TempFile sourceDb(L"compare_source.db"), targetDb(L"compare_target.db");
    {
        auto s = OpenConnection(SqliteProfile(sourceDb.path));
        s->Execute("CREATE TABLE parent (id INTEGER PRIMARY KEY, name TEXT NOT NULL DEFAULT 'x' CHECK (length(name) < 20), rank INTEGER)");
        s->Execute("CREATE INDEX ix_parent_name ON parent (name)");
        s->Execute("CREATE TABLE child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES parent (id) ON DELETE CASCADE)");
        auto t = OpenConnection(SqliteProfile(targetDb.path));
        t->Execute("CREATE TABLE parent (id INTEGER PRIMARY KEY, name TEXT)");
        t->Execute("CREATE TABLE old_stuff (id INTEGER)");
        t->Execute("INSERT INTO parent VALUES (1, 'a'), (2, 'b')");
    }
    auto load = [](const std::wstring& path) {
        SessionProbe probe(SqliteProfile(path));
        probe.session.Connect(true);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
        probe.session.LoadDesigns(7, "main");
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Designs); }));
        const SessionEvent* e = probe.Last(SessionEvent::Type::Designs);
        CHECK(e && !e->error && e->run == 7u);
        return e ? e->designs : std::vector<design::Table>{};
    };
    const auto source = load(sourceDb.path);
    CHECK_EQ(source.size(), 2u);
    auto entries = compare::Compare(source, load(targetDb.path), "main", Dialect::Sqlite);
    CHECK_EQ(entries.size(), 3u);
    CHECK(entries[0].name == "child" && entries[0].status == compare::Status::OnlySource);
    CHECK(entries[1].name == "old_stuff" && entries[1].status == compare::Status::OnlyTarget);
    CHECK(entries[2].name == "parent" && entries[2].status == compare::Status::Differs && entries[2].rebuild);
    {
        auto t = OpenConnection(SqliteProfile(targetDb.path));
        for (const auto& e : entries)
            for (const auto& sql : e.statements) t->Execute(sql);
        Row row;
        auto r = t->Execute("SELECT COUNT(*) FROM parent WHERE name IN ('a', 'b')");
        CHECK(r.cursor && r.cursor->Fetch(row) && row[0].text == "2");  // the rebuild kept the rows
    }
    entries = compare::Compare(source, load(targetDb.path), "main", Dialect::Sqlite);
    CHECK_EQ(entries.size(), 3u);
    for (const auto& e : entries) {
        CHECK(e.status == (e.name == "old_stuff" ? compare::Status::OnlyTarget : compare::Status::Same));
        for (const auto& diff : e.differences) std::printf("  %s: %s\n", e.name.c_str(), diff.c_str());
    }
}

// Issue #96: the plan statements run on a real engine, and their rows read as a tree.
ResultData RunPlanStatements(Connection& c, const plan::Request& request) {
    ResultData data;
    for (const auto& sql : request.statements) {
        ExecResult r = c.Execute(Narrow(sql));
        if (!r.cursor) continue;
        data = {};
        data.columns = r.cursor->Columns();
        Row row;
        while (r.cursor->Fetch(row)) data.rows.push_back(row);
    }
    return data;
}

TEST(SqlitePlanIsATree) {
    TempFile db(L"plan.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE c (id INTEGER PRIMARY KEY, name TEXT)");
    c->Execute("CREATE TABLE o (id INTEGER PRIMARY KEY, c_id INTEGER)");
    const plan::Server s = plan::ParseServer(Dialect::Sqlite, c->ServerVersion());
    const auto request = plan::Statements(L"SELECT * FROM c JOIN o ON o.c_id = c.id WHERE c.name IN (SELECT name FROM c GROUP BY name)", s, false, 1);
    const plan::Plan p = plan::Parse(RunPlanStatements(*c, request), Dialect::Sqlite);
    CHECK(p.nodes.size() >= 3);
    bool nested = false;
    for (const auto& n : p.nodes) nested = nested || n.depth > 0;
    CHECK(nested);
}

TEST(SessionImportsAFile) {
    TempFile db(L"import.db");
    ImportsWithRefusals(SqliteProfile(db.path), Dialect::Sqlite, "fruit");
}

TEST(SessionStopsAtTheFirstError) {
    TempFile db(L"stop.db");
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.Connect(true);
    probe.session.Run({"SELECT 1", "SELEC 2", "SELECT 3"}, {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    int finished = 0;
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::StatementFinished) ++finished;
    CHECK_EQ(finished, 2);
    CHECK(probe.Last(SessionEvent::Type::StatementFinished)->error);
}

// Issue #12: the UI keeps a tab's run id across reconnects, so a new session must never
// hand out an id an earlier session already used.
TEST(SessionRunIdsAreUniqueAcrossSessions) {
    TempFile a(L"runid-a.db"), b(L"runid-b.db");
    uint64_t first = 0, second = 0;
    {
        SessionProbe probe(SqliteProfile(a.path));
        probe.session.Connect(true);
        first = probe.session.Run({"SELECT 1"}, {});
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    }
    {
        SessionProbe probe(SqliteProfile(b.path));
        probe.session.Connect(true);
        second = probe.session.Run({"SELECT 1"}, {});
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
        CHECK_EQ(probe.Last(SessionEvent::Type::RunFinished)->run, second);
    }
    CHECK(second != first);
}

TEST(SessionReportsPendingChanges) {
    TempFile db(L"pending.db");
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.Connect(false);
    probe.session.Run({"CREATE TABLE t (n INTEGER)"}, {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    probe.events.clear();
    probe.session.Run({"INSERT INTO t VALUES (1)"}, {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    CHECK(probe.Last(SessionEvent::Type::RunFinished)->pendingChanges);
    probe.session.Commit();
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::TransactionEnded); }));
    CHECK(!probe.Last(SessionEvent::Type::TransactionEnded)->pendingChanges);
}

TEST(SessionMetadataRunsOnItsOwnConnection) {
    TempFile db(L"meta.db");
    {
        auto c = OpenConnection(SqliteProfile(db.path));
        c->Execute("CREATE TABLE orders (id INTEGER)");
    }
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.LoadObjects("main");
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Objects); }));
    const auto* e = probe.Last(SessionEvent::Type::Objects);
    CHECK(e->objects.size() == 1 && e->objects[0].name == "orders");
}

// --- Assistant tools (issue #14), against SQLite: no network ----------------------------------

namespace {

assistant::ToolCall Call(const char* name, const std::string& input) { return {"id", name, json::Parse(input)}; }

int64_t CountRows(Connection& c, const char* table) {
    ExecResult r = c.Execute(std::string("SELECT COUNT(*) FROM ") + table);
    Row row;
    r.cursor->Fetch(row);
    return std::stoll(row[0].text);
}

}  // namespace

TEST(AssistantToolsReadTheSchema) {
    TempFile db(L"tools.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL, price REAL)");
    c->Execute("CREATE INDEX ix_items_name ON items(name)");
    const auto a = assistant::Access::SchemaOnly;

    ToolOutcome r = RunAssistantTool(*c, Call("list_schemas", "{}"), a, Dialect::Sqlite);
    CHECK(!r.error && r.content.find("main") != std::string::npos);
    r = RunAssistantTool(*c, Call("list_objects", R"({"schema":"main","name_filter":"ITE"})"), a, Dialect::Sqlite);
    CHECK(!r.error && r.content.find("items") != std::string::npos);
    r = RunAssistantTool(*c, Call("describe_table", R"({"schema":"main","table":"items"})"), a, Dialect::Sqlite);
    CHECK(!r.error);
    CHECK(r.content.find("price") != std::string::npos && r.content.find("ix_items_name") != std::string::npos);
    CHECK(r.summary.find("3 columns") != std::string::npos);
    r = RunAssistantTool(*c, Call("get_ddl", R"({"schema":"main","name":"ITEMS"})"), a, Dialect::Sqlite);
    CHECK(!r.error && r.content.find("CREATE TABLE") != std::string::npos);
    r = RunAssistantTool(*c, Call("describe_table", R"({"schema":"main","table":"nope"})"), a, Dialect::Sqlite);
    CHECK(r.error);
    r = RunAssistantTool(*c, Call("explain", R"({"sql":"SELECT * FROM items WHERE name = 'x'"})"), a, Dialect::Sqlite);
    CHECK(!r.error && !r.content.empty());
}

TEST(AssistantQueriesAreReadOnlyAndCapped) {
    TempFile db(L"readonly.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE t (n INTEGER)");
    c->Execute("WITH RECURSIVE s(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM s WHERE n < 80) INSERT INTO t SELECT n FROM s");
    const auto data = assistant::Access::SchemaAndData;

    ToolOutcome r = RunAssistantTool(*c, Call("run_read_only_query", R"({"sql":"SELECT n FROM t ORDER BY n"})"), data, Dialect::Sqlite);
    CHECK(!r.error);
    CHECK(r.summary.find("50+ rows") != std::string::npos);
    CHECK(r.content.find("\n50\n") != std::string::npos && r.content.find("\n51\n") == std::string::npos);

    // Refused before reaching the server...
    for (const char* sql : {"DELETE FROM t", "SELECT 1; DELETE FROM t", "WITH x AS (SELECT 1) DELETE FROM t", "DROP TABLE t",
                            "PRAGMA query_only = OFF"}) {
        r = RunAssistantTool(*c, Call("run_read_only_query", std::string(R"({"sql":)") + json::Quote(sql) + "}"), data,
                             Dialect::Sqlite);
        CHECK(r.error);
    }
    CHECK_EQ(CountRows(*c, "t"), 80);
    // ...and without "Schema and data", no query at all.
    r = RunAssistantTool(*c, Call("run_read_only_query", R"({"sql":"SELECT 1"})"), assistant::Access::SchemaOnly, Dialect::Sqlite);
    CHECK(r.error);

    // The engine's read-only mode is switched off again afterwards: the metadata connection
    // is shared with the object tree, and the user's own writes must still work.
    c->Execute("INSERT INTO t VALUES (81)");
    CHECK_EQ(CountRows(*c, "t"), 81);
}

TEST(SessionAnswersAssistantToolCalls) {
    TempFile db(L"session-tools.db");
    {
        auto c = OpenConnection(SqliteProfile(db.path));
        c->Execute("CREATE TABLE orders (id INTEGER)");
    }
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.AssistantTool(42, Call("describe_table", R"({"schema":"main","table":"orders"})"), assistant::Access::SchemaOnly);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::ToolResult); }));
    const auto* e = probe.Last(SessionEvent::Type::ToolResult);
    CHECK_EQ(e->run, 42u);
    CHECK(!e->error);
    CHECK(e->summary.find("orders") != std::string::npos);
}

// --- Stores --------------------------------------------------------------------------------

TEST(ProfilesRoundTripWithEncryptedPassword) {
    const std::wstring key = L"Software\\HarborfellSQL-Tests\\" + std::to_wstring(GetCurrentProcessId());
    ProfileStore store(key);
    ConnectionProfile p;
    p.name = L"Dev";
    p.host = L"db.local";
    p.port = 3307;
    p.user = L"app";
    p.password = L"s3cr\u00E9t";
    p.environment = Environment::Test;
    store.Save(p);
    CHECK(!p.id.empty());
    const auto loaded = store.Load();
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\HarborfellSQL-Tests");  // only if empty
    CHECK_EQ(loaded.size(), 1u);
    CHECK(loaded[0].password == p.password);
    CHECK(loaded[0].port == 3307);
    CHECK(loaded[0].environment == Environment::Test);
}

// Issue #116: engine 3 used to read back as MySQL, so a saved SQL Server connection and its
// instance became MySQL ones on the next start. Unnamed instances get unique automatic names.
TEST(SqlServerProfilesAndInstancesReloadAsSqlServer) {
    const std::wstring key = L"Software\\HarborfellSQL-Tests\\" + std::to_wstring(GetCurrentProcessId()) + L"-mssql";
    ProfileStore store(key);
    InstanceProfile inst;
    inst.engine = EngineKind::SqlServer;
    inst.host = L"db.example.com";
    inst.port = 1433;
    store.SaveInstance(inst);
    InstanceProfile second = inst;  // the same automatic name: a second gets " (2)"
    second.id.clear();
    second.name.clear();
    second.host = L"db.example.org";
    store.SaveInstance(second);
    ConnectionProfile c;
    c.name = L"sa@db";
    c.user = L"sa";
    ApplyInstance(c, inst);
    store.Save(c);
    const auto loaded = store.Load();
    const auto instances = store.LoadInstances();
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\HarborfellSQL-Tests");
    CHECK_EQ(loaded.size(), 1u);
    CHECK(loaded[0].engine == EngineKind::SqlServer);
    CHECK_EQ(instances.size(), 2u);
    CHECK(instances[0].engine == EngineKind::SqlServer && instances[1].engine == EngineKind::SqlServer);
    CHECK(instances[0].name == L"db | SQL Server | 1433");
    CHECK(instances[1].name == L"db | SQL Server | 1433 (2)");
}

// Issue #23: connections saved before instances (no Instance value) are grouped into instances
// on load, the git folder moves onto the instance, and saving the instance keeps the copies on
// its connections - which an older version of the app reads - in step.
TEST(ProfilesSavedBeforeInstancesAreGroupedOnLoad) {
    const std::wstring root = L"Software\\HarborfellSQL-Tests\\" + std::to_wstring(GetCurrentProcessId()) + L"-inst";
    auto writeLegacy = [&root](const wchar_t* id, const wchar_t* user, const wchar_t* git) {
        HKEY key = nullptr;
        RegCreateKeyExW(HKEY_CURRENT_USER, (root + L"\\Connections\\" + id).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
        auto str = [key](const wchar_t* name, const std::wstring& v) {
            RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), static_cast<DWORD>((v.size() + 1) * 2));
        };
        const DWORD engine = 2, port = 1521;
        RegSetValueExW(key, L"Engine", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&engine), 4);
        RegSetValueExW(key, L"Port", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&port), 4);
        str(L"Name", std::wstring(user) + L"@DBSERVER");
        str(L"Host", L"dbserver.example.com");
        str(L"Service", L"DBSERVER");
        str(L"User", user);
        str(L"GitFolder", git);
        RegCloseKey(key);
    };
    writeLegacy(L"{A}", L"acme", L"");
    writeLegacy(L"{B}", L"system", L"C:\\repos\\dbserver");

    ProfileStore store(root);
    const auto loaded = store.Load();
    const auto instances = store.LoadInstances();
    CHECK_EQ(loaded.size(), 2u);
    CHECK_EQ(instances.size(), 1u);
    CHECK(loaded[0].instanceId == instances[0].id && loaded[1].instanceId == instances[0].id);
    CHECK(loaded[0].gitFolder == L"C:\\repos\\dbserver");  // acme now shares system's folder
    CHECK(instances[0].name == L"dbserver | Oracle | 1521 | DBSERVER");

    // A new git folder on the instance reaches both connections, and their stored copies.
    sqc::InstanceProfile inst = instances[0];
    inst.gitFolder = L"D:\\code\\dbserver";
    store.SaveInstance(inst);
    const auto reloaded = store.Load();
    CHECK(reloaded[0].gitFolder == L"D:\\code\\dbserver");
    wchar_t copy[MAX_PATH] = {};
    DWORD size = sizeof(copy);
    RegGetValueW(HKEY_CURRENT_USER, (root + L"\\Connections\\{A}").c_str(), L"GitFolder", RRF_RT_REG_SZ, nullptr, copy, &size);
    CHECK(std::wstring(copy) == L"D:\\code\\dbserver");

    // A connection saved with no instance, to the same server, joins it rather than adding one.
    ConnectionProfile third;
    third.name = L"third";
    third.engine = EngineKind::Oracle;
    third.host = L"DBSERVER.example.com";
    third.port = 1521;
    third.service = L"dbserver";
    third.user = L"app_test";
    store.Save(third);
    CHECK(third.instanceId == inst.id);
    CHECK(third.gitFolder == L"D:\\code\\dbserver");
    CHECK_EQ(store.LoadInstances().size(), 1u);
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\HarborfellSQL-Tests");
}

TEST(HistoryRecordsAndFilters) {
    TempFile file(L"history.db");
    {
        HistoryStore h(file.path);
        CHECK(h.IsOpen());
        h.Add({0, 1, L"Dev", L"SELECT * FROM customers", 0.01, 3, true, L""});
        h.Add({0, 2, L"Dev", L"UPDATE orders SET x = 1", 0.02, 5, true, L""});
        CHECK_EQ(h.Find(L"", 10).size(), 2u);
        const auto found = h.Find(L"CUSTOMERS", 10);
        CHECK_EQ(found.size(), 1u);
        CHECK(found[0].rows == 3);
        CHECK(h.Find(L"", 10)[0].sql.find(L"UPDATE") == 0);  // newest first
    }
}

// --- MySQL (skips without the house server) --------------------------------------------------

TEST(MySqlConnectsAndQueries) {
    auto c = OpenConnection(HouseOrSkip());
    CHECK(c->ServerVersion().size() > 3);
    auto r = c->Execute("SELECT 1 AS one, 'caf\xC3\xA9' AS word, NULL AS nothing, 2.50 AS amount");
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "1");
    CHECK(row[1].text == "caf\xC3\xA9");
    CHECK(row[2].null);
    CHECK(r.cursor->Columns()[3].numeric);
    CHECK(!r.cursor->Fetch(row));
}

// Issue #87: MySQL's ? placeholders, through PREPARE ... EXECUTE USING. A SELECT only: the
// test server is the house server.
TEST(MySqlBindsPlaceholders) {
    auto c = OpenConnection(HouseOrSkip());
    using T = BindValue::Type;
    auto r = c->Execute("SELECT ? + 1, ?, ? IS NULL, CAST(? AS DATE)",
                        {{"", T::Number, "41"}, {"", T::Text, "it's"}, {"", T::Null, ""}, {"", T::Date, "2024-02-29"}});
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "42");
    CHECK(row[1].text == "it's");
    CHECK(row[2].text == "1");
    CHECK(row[3].text == "2024-02-29");
    CHECK(!r.cursor->Fetch(row));
    r.cursor.reset();
    bool threw = false;
    try {
        c->Execute("SELECT ?", {{"", T::Number, "1; DROP TABLE x"}});
    } catch (const DbError&) {
        threw = true;  // never reaches the server as SQL
    }
    CHECK(threw);
    CHECK(c->Execute("SELECT 1").cursor != nullptr);  // and the connection carries on
}

TEST(MySqlAbandonedResultLeavesConnectionUsable) {
    auto c = OpenConnection(HouseOrSkip());
    auto r = c->Execute("SELECT * FROM information_schema.COLUMNS");
    Row row;
    CHECK(r.cursor->Fetch(row));
    r.cursor->Abandon();
    auto again = c->Execute("SELECT 42");
    CHECK(again.cursor->Fetch(row));
    CHECK(row[0].text == "42");
}

TEST(MySqlCatalog) {
    auto c = OpenConnection(HouseOrSkip());
    const auto schemas = c->Schemas();
    CHECK(!schemas.empty());
    const auto cols = c->TableColumns("information_schema", "TABLES");
    CHECK(cols.size() > 5);
    CHECK(!c->Search("TABLE_NAME", 5).empty());
}

TEST(MySqlCancelStopsALongQuery) {
    const ConnectionProfile p = HouseOrSkip();
    SessionProbe probe(p);
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    const auto start = std::chrono::steady_clock::now();
    probe.session.Run({"SELECT SLEEP(20)"}, {});
    Sleep(500);
    probe.session.Cancel();
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }, 15));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
}

// --- Oracle engine -------------------------------------------------------------------------
// Needs SQC_TEST_ORACLE=user/password@host:port/service, pointing at a throwaway database:
// these tests create and drop SQC_T_* objects. Unset or unreachable, they skip (house rule).

namespace {

ConnectionProfile OracleOrSkip() {
    wchar_t buf[512];
    const DWORD n = GetEnvironmentVariableW(L"SQC_TEST_ORACLE", buf, 512);
    if (n == 0 || n >= 512) SKIP("SQC_TEST_ORACLE not set (user/password@host:port/service)");
    const std::wstring spec(buf, n);
    const size_t slash = spec.find(L'/');
    const size_t at = slash == std::wstring::npos ? std::wstring::npos : spec.find(L'@', slash);
    if (at == std::wstring::npos) SKIP("SQC_TEST_ORACLE is not user/password@host:port/service");
    ConnectionProfile p;
    p.engine = EngineKind::Oracle;
    p.user = spec.substr(0, slash);
    p.password = spec.substr(slash + 1, at - slash - 1);
    std::wstring target = spec.substr(at + 1);
    if (const size_t svc = target.find(L'/'); svc != std::wstring::npos) {
        p.service = target.substr(svc + 1);
        target.resize(svc);
    }
    const size_t colon = target.find(L':');
    p.port = colon == std::wstring::npos ? 1521 : _wtoi(target.c_str() + colon + 1);
    p.host = target.substr(0, colon);
    const TestResult t = TestConnection(p);
    if (!t.ok) SKIP("Oracle server unreachable: " + Narrow(t.message));
    return p;
}

void DropQuietly(Connection& c, const std::string& sql) {
    try {
        c.Execute(sql);
    } catch (const DbError&) {
    }
}

}  // namespace

TEST(OracleConnectsAndFormatsValues) {
    auto c = OpenConnection(OracleOrSkip());
    CHECK(c->ServerVersion().rfind("Oracle ", 0) == 0);
    // The trailing ";" is SQL*Plus habit; Oracle itself rejects it, so the engine strips it.
    // UNISTR, not a 'café' literal: it is NVARCHAR2, Unicode on every database, where a plain
    // literal is only as good as the database character set (the test server's is US7ASCII: '?').
    auto r = c->Execute("SELECT 1 AS one, UNISTR('caf\\00e9') AS word, NULL AS nothing, 2.5 AS amount,"
                        " DATE '2024-02-29' AS d, 12345678901234567890123 AS big, HEXTORAW('0AFF') AS bin FROM dual;");
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "1");
    CHECK(row[1].text == "caf\xC3\xA9");
    CHECK(row[2].null);
    CHECK(row[3].text == "2.5");
    CHECK(row[4].text == "2024-02-29 00:00:00");
    CHECK(row[5].text == "12345678901234567890123");  // exact: never through a double
    CHECK(row[6].text == "0AFF");
    CHECK(r.cursor->Columns()[0].numeric);
    CHECK(!r.cursor->Fetch(row));
}

TEST(OracleRunsDdlDmlPlSqlAndTransactions) {
    auto c = OpenConnection(OracleOrSkip());
    DropQuietly(*c, "DROP TABLE sqc_t_items PURGE");
    c->Execute("CREATE TABLE sqc_t_items (id NUMBER(10) PRIMARY KEY, name VARCHAR2(40), notes CLOB)");
    CHECK_EQ(c->Execute("INSERT INTO sqc_t_items VALUES (1, 'one', 'long text')").affectedRows, 1);
    // Autocommit off: the change is pending until Rollback, which undoes it.
    c->SetAutocommit(false);
    c->Execute("INSERT INTO sqc_t_items (id, name) VALUES (2, 'two')");
    CHECK(c->InTransaction());
    c->Rollback();
    CHECK(!c->InTransaction());
    c->SetAutocommit(true);
    // No MIN/MAX straight on the CLOB: Oracle rejects that with ORA-00932 (issue #24), so a LOB
    // goes through DBMS_LOB.SUBSTR to aggregate.
    auto r = c->Execute("SELECT COUNT(*), MAX(DBMS_LOB.SUBSTR(notes, 100, 1)) FROM sqc_t_items");
    Row row;
    CHECK(r.cursor->Fetch(row));
    CHECK(row[0].text == "1");
    CHECK(row[1].text == "long text");
    r.cursor->Abandon();
    auto lob = c->Execute("SELECT notes FROM sqc_t_items");
    CHECK(lob.cursor->Fetch(row));
    CHECK(row[0].text == "long text");  // a CLOB, fetched inline
    lob.cursor->Abandon();
    // A PL/SQL block keeps its semicolons; EXEC is SQL*Plus shorthand.
    c->Execute("BEGIN UPDATE sqc_t_items SET name = 'uno' WHERE id = 1; END;");
    c->Execute("EXEC NULL");
    // DBMS_SQL.RETURN_RESULT comes back as a result set.
    auto ir = c->Execute("DECLARE k SYS_REFCURSOR; BEGIN OPEN k FOR SELECT name FROM sqc_t_items; DBMS_SQL.RETURN_RESULT(k); END;");
    CHECK(ir.cursor && ir.cursor->Fetch(row));
    CHECK(row[0].text == "uno");
    ir.cursor.reset();
    ExecResult next;
    CHECK(!c->NextResult(next));
    c->Execute("DROP TABLE sqc_t_items PURGE");
}

// Issue #86: DBMS_OUTPUT, read in several calls when there is more than one call carries, with
// a line too long for its part cut short, and nothing left over for the next statement.
// Issue #90 on Oracle: a designed table is created, read back from the catalog the way the
// designer reads it, and changed - a rename, NOT NULL, a new column, a check, an index, a key.
// Issue #95: Oracle names unnamed constraints itself (SYS_C...), differently each time a table
// is made. The same table made twice must still compare as the same.
TEST(OracleSchemaCompareIgnoresSystemNames) {
    const ConnectionProfile profile = OracleOrSkip();
    auto c = OpenConnection(profile);
    const std::string schema = c->CurrentSchema();
    const char* create[] = {"CREATE TABLE sqc_t_cmp_parent (id NUMBER(10) PRIMARY KEY)",
                            "CREATE TABLE sqc_t_cmp (id NUMBER(10) PRIMARY KEY, qty NUMBER(10) NOT NULL CHECK (qty > 0), "
                            "parent_id NUMBER(10) REFERENCES sqc_t_cmp_parent (id) ON DELETE CASCADE, note VARCHAR2(40), UNIQUE (note))",
                            "CREATE INDEX sqc_t_cmp_qty ON sqc_t_cmp (qty, parent_id)"};
    auto remake = [&] {
        DropQuietly(*c, "DROP TABLE sqc_t_cmp PURGE");
        DropQuietly(*c, "DROP TABLE sqc_t_cmp_parent PURGE");
        for (const char* sql : create) c->Execute(sql);
    };
    auto load = [&] {
        SessionProbe probe(profile);
        probe.session.Connect(true);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
        probe.session.LoadDesigns(1, schema);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Designs); }, 120));
        std::vector<design::Table> out;
        if (const SessionEvent* e = probe.Last(SessionEvent::Type::Designs); e && !e->error)
            for (const auto& t : e->designs)
                if (t.name.rfind("SQC_T_CMP", 0) == 0) out.push_back(t);
        return out;
    };
    remake();
    const auto source = load();
    CHECK_EQ(source.size(), 2u);
    remake();  // new SYS_C names throughout
    auto entries = compare::Compare(source, load(), schema, Dialect::Oracle);
    CHECK_EQ(entries.size(), 2u);
    for (const auto& e : entries) {
        CHECK(e.status == compare::Status::Same);
        for (const auto& diff : e.differences) std::printf("  %s: %s\n", e.name.c_str(), diff.c_str());
        for (const auto& sql : e.statements) std::printf("  %s\n", sql.c_str());
    }
    // Take parts away from the target; the script puts them back.
    c->Execute("ALTER TABLE sqc_t_cmp DROP COLUMN note");
    c->Execute("DROP INDEX sqc_t_cmp_qty");
    c->Execute("ALTER TABLE sqc_t_cmp MODIFY (qty NULL)");
    entries = compare::Compare(source, load(), schema, Dialect::Oracle);
    CHECK(entries.size() == 2u && entries[0].status == compare::Status::Differs && entries[0].error.empty());
    if (entries.size() == 2u)
        for (const auto& sql : entries[0].statements) c->Execute(sql);
    entries = compare::Compare(source, load(), schema, Dialect::Oracle);
    for (const auto& e : entries) {
        CHECK(e.status == compare::Status::Same);
        for (const auto& diff : e.differences) std::printf("  %s: %s\n", e.name.c_str(), diff.c_str());
    }
    DropQuietly(*c, "DROP TABLE sqc_t_cmp PURGE");
    DropQuietly(*c, "DROP TABLE sqc_t_cmp_parent PURGE");
}

TEST(OraclePlanWithStatistics) {
    auto c = OpenConnection(OracleOrSkip());
    const plan::Server s = plan::ParseServer(Dialect::Oracle, c->ServerVersion());
    const std::wstring sql =
        L"WITH n AS (SELECT LEVEL k FROM dual CONNECT BY LEVEL <= 300)"
        L" SELECT a.k, COUNT(*) FROM n a JOIN n b ON MOD(b.k, 10) = MOD(a.k, 10) WHERE a.k > 5 GROUP BY a.k ORDER BY 1";
    const plan::Plan estimate = plan::Parse(RunPlanStatements(*c, plan::Statements(sql, s, false, 9001)), Dialect::Oracle);
    CHECK(estimate.nodes.size() >= 4 && estimate.costs && !estimate.actual);
    CHECK(estimate.nodes[0].operation == "SELECT STATEMENT" && estimate.nodes[1].depth == 1);
    const plan::Request run = plan::Statements(sql, s, true, static_cast<uint64_t>(GetTickCount64()));
    CHECK(run.error.empty());
    const plan::Plan actual = plan::Parse(RunPlanStatements(*c, run), Dialect::Oracle);
    CHECK(actual.actual && actual.nodes.size() >= 4);
    // gather_plan_statistics took effect from inside the WITH: rows counted at every step.
    double most = 0;
    int counted = 0;
    for (const auto& n : actual.nodes) {
        most = std::max(most, n.actualRows);
        counted += n.actualRows >= 0;
        std::printf("  %*s%s %s rows=%g actual=%g ms=%g\n", n.depth * 2, "", n.operation.c_str(), n.object.c_str(), n.rows, n.actualRows, n.timeMs);
    }
    CHECK(counted >= 3 && most >= 295);
}

TEST(OracleTableDesign) {
    auto c = OpenConnection(OracleOrSkip());
    DropQuietly(*c, "DROP TABLE sqc_t_design_child PURGE");
    DropQuietly(*c, "DROP TABLE sqc_t_design PURGE");
    auto rows = [&](const std::string& sql) {
        std::vector<Row> out;
        auto r = c->Execute(sql);
        Row row;
        if (r.cursor)
            while (r.cursor->Fetch(row)) out.push_back(row);
        return out;
    };
    using namespace sqc::design;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    const std::string schema = c->CurrentSchema();
    Table t;
    t.schema = schema;
    t.name = "sqc_t_design";
    Column id, name, born;
    id.name = "id";
    id.type = "NUMBER(10)";
    id.nullable = false;
    id.key = true;
    name.name = "name";
    name.type = "VARCHAR2(40)";
    name.comment = "who";
    born.name = "born";
    born.type = "DATE";
    born.defaultValue = "SYSDATE";
    t.columns = {id, name, born};
    t.comment = "designed";
    const Script made = Create(t, Dialect::Oracle);
    CHECK(made.error.empty());
    for (const auto& sql : made.statements) c->Execute(sql);
    c->Execute("INSERT INTO sqc_t_design (id, name) VALUES (1, 'one')");

    const ObjectInfo o{schema, "SQC_T_DESIGN", ObjectType::Table, {}};
    Table before = FromCatalog(o, c->TableColumns(schema, "SQC_T_DESIGN"), c->TableIndexes(schema, "SQC_T_DESIGN"), Dialect::Oracle);
    ReadForeignKeys(before, rows(ForeignKeysQuery(schema, "SQC_T_DESIGN", Dialect::Oracle)), Dialect::Oracle);
    ReadChecks(before, rows(ChecksQuery(schema, "SQC_T_DESIGN", Dialect::Oracle)), Dialect::Oracle);
    ReadTableComment(before, rows(TableCommentQuery(schema, "SQC_T_DESIGN", Dialect::Oracle)));
    CHECK(before.columns.size() == 3 && before.columns[0].key && !before.keyName.empty());
    CHECK(before.comment == "designed");  // issue #127
    CHECK(before.columns[1].comment == "who" && before.columns[2].defaultValue == "SYSDATE");
    CHECK(before.checks.empty());  // the NOT NULL check on ID is not one of them
    Table after = before;
    after.columns[1].name = "full_name";
    after.columns[1].nullable = false;
    Column qty;
    qty.name = "qty";
    qty.type = "NUMBER";
    qty.defaultValue = "0";
    after.columns.push_back(qty);
    after.checks.push_back({"sqc_t_design_qty", "qty >= 0", "", false});
    after.indexes.push_back({"sqc_t_design_name", "full_name", true, false, ""});
    after.comment.clear();  // issue #127: taken away, now that it can be seen
    const Script changed = Alter(before, after, Dialect::Oracle);
    CHECK(changed.error.empty());
    for (const auto& sql : changed.statements) c->Execute(sql);
    Table now = FromCatalog(o, c->TableColumns(schema, "SQC_T_DESIGN"), c->TableIndexes(schema, "SQC_T_DESIGN"), Dialect::Oracle);
    ReadChecks(now, rows(ChecksQuery(schema, "SQC_T_DESIGN", Dialect::Oracle)), Dialect::Oracle);
    ReadTableComment(now, rows(TableCommentQuery(schema, "SQC_T_DESIGN", Dialect::Oracle)));
    CHECK(now.comment.empty());
    CHECK(now.columns.size() == 4 && now.columns[1].name == "FULL_NAME" && !now.columns[1].nullable && now.columns[3].defaultValue == "0");
    CHECK(now.checks.size() == 1 && now.checks[0].name == "SQC_T_DESIGN_QTY");
    CHECK(now.indexes.size() == 1 && now.indexes[0].unique);
    // A child table's foreign key, read back.
    c->Execute("CREATE TABLE sqc_t_design_child (id NUMBER PRIMARY KEY, design_id NUMBER(10),"
               " CONSTRAINT sqc_t_design_fk FOREIGN KEY (design_id) REFERENCES sqc_t_design (id) ON DELETE CASCADE)");
    Table child;
    child.schema = schema;
    child.name = "SQC_T_DESIGN_CHILD";
    ReadForeignKeys(child, rows(ForeignKeysQuery(schema, "SQC_T_DESIGN_CHILD", Dialect::Oracle)), Dialect::Oracle);
    CHECK(child.foreignKeys.size() == 1 && child.foreignKeys[0].refTable == "SQC_T_DESIGN" && child.foreignKeys[0].onDelete == "CASCADE" &&
          child.foreignKeys[0].columns == "DESIGN_ID" && child.foreignKeys[0].refColumns == "ID");
    c->Execute("DROP TABLE sqc_t_design_child PURGE");
    c->Execute("DROP TABLE sqc_t_design PURGE");
}
TEST(OracleImportsAFile) {
    const ConnectionProfile p = OracleOrSkip();
    {
        auto c = OpenConnection(p);
        DropQuietly(*c, "DROP TABLE sqc_t_import PURGE");
    }
    ImportsWithRefusals(p, Dialect::Oracle, "sqc_t_import");
}

TEST(OracleServerOutputIsCollected) {
    auto c = OpenConnection(OracleOrSkip());
    bool more = true;
    c->SetServerOutput(true);
    c->Execute("BEGIN DBMS_OUTPUT.PUT_LINE('hello'); DBMS_OUTPUT.PUT_LINE(NULL); DBMS_OUTPUT.PUT_LINE('world'); END;");
    auto lines = c->TakeServerOutput(more);
    CHECK(!more);
    CHECK_EQ(lines.size(), size_t{3});
    CHECK(lines.size() == 3 && lines[0] == "hello" && lines[1].empty() && lines[2] == "world");
    CHECK(c->TakeServerOutput(more).empty());  // taken: gone
    // 120 lines of 1000 bytes is three calls' worth; then one line of 3000.
    c->Execute("BEGIN FOR i IN 1..120 LOOP DBMS_OUTPUT.PUT_LINE(RPAD(TO_CHAR(i), 1000, 'x')); END LOOP;"
               " DBMS_OUTPUT.PUT_LINE(RPAD('y', 3000, 'y')); END;");
    lines = c->TakeServerOutput(more);
    CHECK(!more);
    CHECK_EQ(lines.size(), size_t{121});
    if (lines.size() == 121) {
        CHECK(lines[0].rfind("1x", 0) == 0 && lines[0].size() == 1000);
        CHECK(lines[119].rfind("120x", 0) == 0);
        CHECK_EQ(lines[120].size(), size_t{2000});
        CHECK(lines[120].substr(1997) == "...");
    }
    // Off: nothing is kept.
    c->SetServerOutput(false);
    c->Execute("BEGIN DBMS_OUTPUT.PUT_LINE('unseen'); END;");
    CHECK(c->TakeServerOutput(more).empty());
}

// Issue #86 through the Session, as the editor runs a script: each statement carries its own
// output, a failing one too, and a run without the option gets none.
TEST(OracleSessionReportsServerOutputPerStatement) {
    SessionProbe probe(OracleOrSkip());
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    RunOptions options;
    options.serverOutput = true;
    options.stopOnError = false;
    probe.session.Run({"BEGIN DBMS_OUTPUT.PUT_LINE('first'); END;", "SELECT 1 FROM dual",
                       "BEGIN DBMS_OUTPUT.PUT_LINE('before'); RAISE_APPLICATION_ERROR(-20001, 'boom'); END;"},
                      options);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    std::vector<const SessionEvent*> fin;
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::StatementFinished) fin.push_back(&e);
    CHECK_EQ(fin.size(), size_t(3));
    if (fin.size() == 3) {
        CHECK(fin[0]->output == std::vector<std::string>{"first"});
        CHECK(fin[1]->output.empty());
        CHECK(fin[2]->error);
        CHECK(fin[2]->output == std::vector<std::string>{"before"});
    }
    probe.events.clear();
    probe.session.Run({"BEGIN DBMS_OUTPUT.PUT_LINE('quiet'); END;"}, {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    const auto* last = probe.Last(SessionEvent::Type::StatementFinished);
    CHECK(last && last->output.empty());
}

// Issue #87: Oracle binds by name, each as its type; one name, every place it appears.
TEST(OracleBindsVariables) {
    auto c = OpenConnection(OracleOrSkip());
    using T = BindValue::Type;
    auto r = c->Execute("SELECT :n + 1, :s, NVL(:z, 'none'), :d + 1, :N * 2 FROM dual",
                        {{"N", T::Number, "41"}, {"S", T::Text, "it's"}, {"Z", T::Null, ""}, {"D", T::Date, "2024-02-28 13:45"}});
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "42");
    CHECK(row[1].text == "it's");
    CHECK(row[2].text == "none");
    CHECK(row[3].text == "2024-02-29 13:45:00");
    CHECK(row[4].text == "82");
    r.cursor.reset();
    // A PL/SQL block takes them too.
    c->SetServerOutput(true);
    c->Execute("BEGIN DBMS_OUTPUT.PUT_LINE('got ' || :v); END;", {{"V", T::Text, "x"}});
    bool more = false;
    const auto out = c->TakeServerOutput(more);
    CHECK(out.size() == 1 && out[0] == "got x");
    c->SetServerOutput(false);
}

TEST(OracleCompileErrorsAreFailures) {
    auto c = OpenConnection(OracleOrSkip());
    bool threw = false;
    try {
        c->Execute("CREATE OR REPLACE PROCEDURE sqc_t_bad AS BEGIN no_such_thing; END;");
    } catch (const DbError& e) {
        threw = true;
        CHECK(std::string(e.what()).find("Line ") != std::string::npos);
    }
    CHECK(threw);
    DropQuietly(*c, "DROP PROCEDURE sqc_t_bad");
}

// Issues #42, #45: the schema browser's Compile and trigger actions, run as the UI runs them.
TEST(OracleCompileAndTriggerActions) {
    auto c = OpenConnection(OracleOrSkip());
    auto runAction = [&](const ObjectInfo& o, const char* id) {
        for (const auto& a : actions::ActionsFor(EngineKind::Oracle, o))
            if (a.id == id)
                for (const auto& s : a.statements) c->Execute(Narrow(s));
    };
    auto one = [&](const std::string& sql) {
        auto r = c->Execute(sql);
        Row row;
        std::string v = r.cursor && r.cursor->Fetch(row) && !row.empty() ? row[0].text : std::string();
        if (r.cursor) r.cursor->Abandon();
        return v;
    };
    const std::string me = one("SELECT USER FROM dual");
    // A body that no longer compiles: Compile body fails, saying which body line.
    c->Execute("CREATE OR REPLACE PACKAGE sqc_t_cp AS PROCEDURE p; END;");
    c->Execute("CREATE OR REPLACE PACKAGE BODY sqc_t_cp AS PROCEDURE p IS BEGIN NULL; END; END;");
    const ObjectInfo pkg{me, "SQC_T_CP", ObjectType::Package, {}};
    runAction(pkg, "compile");  // valid: no error
    try {
        c->Execute("CREATE OR REPLACE PACKAGE BODY sqc_t_cp AS PROCEDURE p IS BEGIN no_such_thing; END; END;");
    } catch (const DbError&) {
    }
    bool threw = false;
    try {
        runAction(pkg, "compile-body");
    } catch (const DbError& e) {
        threw = true;
        CHECK(std::string(e.what()).find("Body line ") != std::string::npos);
    }
    CHECK(threw);
    DropQuietly(*c, "DROP PACKAGE sqc_t_cp");

    // Disable and enable a trigger, and all of a table's.
    DropQuietly(*c, "DROP TABLE sqc_t_trg PURGE");
    c->Execute("CREATE TABLE sqc_t_trg (n NUMBER)");
    c->Execute("CREATE OR REPLACE TRIGGER sqc_t_trg_bi BEFORE INSERT ON sqc_t_trg FOR EACH ROW BEGIN :new.n := 1; END;");
    const std::string status = "SELECT status FROM user_triggers WHERE trigger_name = 'SQC_T_TRG_BI'";
    const ObjectInfo trg{me, "SQC_T_TRG_BI", ObjectType::Trigger, "SQC_T_TRG"};
    runAction(trg, "disable");
    CHECK_EQ(one(status), std::string("DISABLED"));
    runAction(trg, "enable");
    CHECK_EQ(one(status), std::string("ENABLED"));
    runAction({me, "SQC_T_TRG", ObjectType::Table, {}}, "disable-triggers");
    CHECK_EQ(one(status), std::string("DISABLED"));
    runAction({me, "SQC_T_TRG", ObjectType::Table, {}}, "enable-triggers");
    CHECK_EQ(one(status), std::string("ENABLED"));
    DropQuietly(*c, "DROP TABLE sqc_t_trg PURGE");
}

// Issues #43, #44: table, index and constraint actions on Oracle, run as the UI runs them.
TEST(OracleTableIndexAndConstraintActions) {
    auto c = OpenConnection(OracleOrSkip());
    auto one = [&](const std::string& sql) {
        auto r = c->Execute(sql);
        Row row;
        std::string v = r.cursor && r.cursor->Fetch(row) && !row.empty() ? row[0].text : std::string();
        if (r.cursor) r.cursor->Abandon();
        return v;
    };
    auto run = [&](std::vector<actions::Action> list, const char* id, const wchar_t* input = nullptr) {
        for (auto& a : list)
            if (a.id == id) {
                std::wstring error;
                if (input) CHECK(actions::WithInput(a, input, Dialect::Oracle, error));
                for (const auto& s : a.statements) c->Execute(Narrow(s));
                return true;
            }
        CHECK(false);  // the action should be offered
        return false;
    };
    const std::string me = one("SELECT USER FROM dual");
    for (const char* t : {"SQC_T_CHILD", "SQC_T_PARENT", "SQC_T_PARENT2", "SQC_T_PCOPY"})
        DropQuietly(*c, std::string("DROP TABLE ") + t + " CASCADE CONSTRAINTS PURGE");
    c->Execute("CREATE TABLE sqc_t_parent (id NUMBER CONSTRAINT sqc_t_parent_pk PRIMARY KEY, name VARCHAR2(20))");
    c->Execute("CREATE TABLE sqc_t_child (id NUMBER, parent_id NUMBER CONSTRAINT sqc_t_child_fk REFERENCES sqc_t_parent)");
    c->Execute("CREATE INDEX sqc_t_parent_ix ON sqc_t_parent (name)");
    c->Execute("INSERT INTO sqc_t_parent VALUES (1, 'a')");
    c->Execute("COMMIT");
    const ObjectInfo parent{me, "SQC_T_PARENT", ObjectType::Table, {}};
    const auto table = actions::ActionsFor(EngineKind::Oracle, parent);
    run(table, "stats");
    run(table, "comment", L"Parent's rows");
    CHECK_EQ(one("SELECT comments FROM user_tab_comments WHERE table_name = 'SQC_T_PARENT'"), std::string("Parent's rows"));
    run(table, "copy-structure", L"sqc_t_pcopy");
    CHECK_EQ(one("SELECT COUNT(*) FROM user_tables WHERE table_name = 'SQC_T_PCOPY'"), std::string("1"));
    run(table, "rebuild-indexes");
    // The child's key is switched off, so the parent truncates; then back on.
    const std::string fkStatus = "SELECT status FROM user_constraints WHERE constraint_name = 'SQC_T_CHILD_FK'";
    run(table, "disable-referencing");
    CHECK_EQ(one(fkStatus), std::string("DISABLED"));
    run(table, "truncate");
    CHECK_EQ(one("SELECT COUNT(*) FROM sqc_t_parent"), std::string("0"));
    run(table, "enable-referencing");
    CHECK_EQ(one(fkStatus), std::string("ENABLED"));

    // The child's foreign key from its Constraints row: disable, enable without checking, validate.
    const actions::ConstraintInfo fk{me, "SQC_T_CHILD", "SQC_T_CHILD_FK", actions::ConstraintKind::ForeignKey};
    run(actions::ActionsForConstraint(EngineKind::Oracle, fk), "disable");
    run(actions::ActionsForConstraint(EngineKind::Oracle, fk), "enable-novalidate");
    CHECK_EQ(one("SELECT validated FROM user_constraints WHERE constraint_name = 'SQC_T_CHILD_FK'"), std::string("NOT VALIDATED"));
    run(actions::ActionsForConstraint(EngineKind::Oracle, fk), "validate");
    CHECK_EQ(one("SELECT validated FROM user_constraints WHERE constraint_name = 'SQC_T_CHILD_FK'"), std::string("VALIDATED"));
    run(actions::ActionsForConstraint(EngineKind::Oracle, fk), "rename", L"sqc_t_child_fk2");
    // The parent's key, with the foreign key to it: the plain disable is refused, the cascade isn't.
    const actions::ConstraintInfo pk{me, "SQC_T_PARENT", "SQC_T_PARENT_PK", actions::ConstraintKind::PrimaryKey};
    bool refused = false;
    try {
        run(actions::ActionsForConstraint(EngineKind::Oracle, pk), "disable");
    } catch (const DbError&) {
        refused = true;
    }
    CHECK(refused);
    run(actions::ActionsForConstraint(EngineKind::Oracle, pk), "disable-cascade");
    CHECK_EQ(one("SELECT status FROM user_constraints WHERE constraint_name = 'SQC_T_CHILD_FK2'"), std::string("DISABLED"));
    run(actions::ActionsForConstraint(EngineKind::Oracle, pk), "enable");

    // The index.
    const ObjectInfo ix{me, "SQC_T_PARENT_IX", ObjectType::Index, "SQC_T_PARENT"};
    const auto index = actions::ActionsFor(EngineKind::Oracle, ix);
    run(index, "rebuild");
    run(index, "coalesce");
    run(index, "stats");
    run(index, "invisible");
    CHECK_EQ(one("SELECT visibility FROM user_indexes WHERE index_name = 'SQC_T_PARENT_IX'"), std::string("INVISIBLE"));
    run(index, "visible");
    run(index, "rename", L"sqc_t_parent_ix2");
    CHECK_EQ(one("SELECT COUNT(*) FROM user_indexes WHERE index_name = 'SQC_T_PARENT_IX2'"), std::string("1"));

    // Rename the table last, then clean up under the new name.
    run(table, "rename", L"sqc_t_parent2");
    CHECK_EQ(one("SELECT COUNT(*) FROM user_tables WHERE table_name = 'SQC_T_PARENT2'"), std::string("1"));
    for (const char* t : {"SQC_T_CHILD", "SQC_T_PARENT2", "SQC_T_PCOPY"})
        DropQuietly(*c, std::string("DROP TABLE ") + t + " CASCADE CONSTRAINTS PURGE");
}

// Issues #46, #47 on Oracle: grant and revoke, a synonym, the schema commands and its DDL script.
TEST(OracleGrantSynonymAndSchemaActions) {
    auto c = OpenConnection(OracleOrSkip());
    auto one = [&](const std::string& sql) {
        auto r = c->Execute(sql);
        Row row;
        std::string v = r.cursor && r.cursor->Fetch(row) && !row.empty() ? row[0].text : std::string();
        if (r.cursor) r.cursor->Abandon();
        return v;
    };
    auto runAll = [&](actions::Action a, const wchar_t* input) {
        std::wstring error;
        if (input) CHECK(actions::WithInput(a, input, Dialect::Oracle, error));
        for (const auto& s : a.statements) c->Execute(Narrow(s));
    };
    auto find = [](const std::vector<actions::Action>& list, const char* id) {
        for (const auto& a : list)
            if (a.id == id) return a;
        CHECK(false);
        return actions::Action{};
    };
    const std::string me = one("SELECT USER FROM dual");
    DropQuietly(*c, "DROP TABLE sqc_t_grant_c PURGE");
    DropQuietly(*c, "DROP TABLE sqc_t_grant PURGE");
    c->Execute("CREATE TABLE sqc_t_grant (n NUMBER PRIMARY KEY)");
    c->Execute("CREATE TABLE sqc_t_grant_c (n NUMBER REFERENCES sqc_t_grant)");
    const ObjectInfo t{me, "SQC_T_GRANT", ObjectType::Table, {}};
    const std::string granted = "SELECT COUNT(*) FROM user_tab_privs_made WHERE table_name = 'SQC_T_GRANT' AND grantee = 'PUBLIC'";
    runAll(find(actions::ActionsFor(EngineKind::Oracle, t), "grant-select"), L"public");
    CHECK_EQ(one(granted), std::string("1"));
    for (const auto& a : actions::ActionsForGrants(EngineKind::Oracle, {{t, "PUBLIC", "SELECT", ""}})) runAll(a, nullptr);
    CHECK_EQ(one(granted), std::string("0"));
    // A private synonym needs CREATE SYNONYM; a login without it gets the server's refusal.
    try {
        runAll(find(actions::ActionsFor(EngineKind::Oracle, t), "synonym"), L"sqc_t_grant_syn");
        CHECK_EQ(one("SELECT COUNT(*) FROM user_synonyms WHERE synonym_name = 'SQC_T_GRANT_SYN'"), std::string("1"));
        runAll(actions::ActionsForSynonym(EngineKind::Oracle, {me, "SQC_T_GRANT_SYN"})[0], nullptr);
        CHECK_EQ(one("SELECT COUNT(*) FROM user_synonyms WHERE synonym_name = 'SQC_T_GRANT_SYN'"), std::string("0"));
    } catch (const DbError& e) {
        CHECK_EQ(e.code, 1031);  // ORA-01031 insufficient privileges
    }

    // The schema's commands run, and its DDL comes back in order with the table in it.
    const auto schema = actions::ActionsForSchema(EngineKind::Oracle, me);
    runAll(find(schema, "recompile-invalid"), nullptr);
    {
        auto r = c->Execute(Narrow(find(schema, "recompile-invalid").followUp));
        if (r.cursor) r.cursor->Abandon();
        auto p = c->Execute(Narrow(find(schema, "find-problems").statements[0]));
        if (p.cursor) p.cursor->Abandon();
    }
    auto ddl = c->Execute(actions::SchemaDdlQuery(me));
    std::vector<std::vector<std::string>> rows;
    Row row;
    while (ddl.cursor && ddl.cursor->Fetch(row)) {
        std::vector<std::string> cells;
        for (const auto& cell : row) cells.push_back(cell.null ? std::string() : cell.text);
        rows.push_back(cells);
    }
    const std::wstring script = actions::AssembleSchemaScript(me, rows);
    CHECK(script.find(L"CREATE TABLE \"" + Widen(me) + L"\".\"SQC_T_GRANT\"") != std::wstring::npos);
    // Foreign keys come in their own section, after the tables...
    CHECK(script.find(L"-- Foreign keys") != std::wstring::npos);
    // ...and the DDL tab still shows a table's foreign keys: the transform was put back.
    CHECK(c->Ddl({me, "SQC_T_GRANT_C", ObjectType::Table, {}}).find("FOREIGN KEY") != std::string::npos);
    DropQuietly(*c, "DROP TABLE sqc_t_grant_c PURGE");
    DropQuietly(*c, "DROP TABLE sqc_t_grant PURGE");
}

// The same on SQLite, and the generated UPDATE / DELETE / upsert run (unbound ? are NULL).
TEST(SqliteTableActionsAndGeneratedDml) {
    TempFile db(L"actions.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT)");
    c->Execute("CREATE INDEX t_ix ON t (name)");
    c->Execute("INSERT INTO t (name) VALUES ('a'), ('b')");
    const ObjectInfo t{"main", "t", ObjectType::Table, {}};
    auto list = actions::ActionsFor(EngineKind::Sqlite, t);
    auto run = [&](const char* id, const wchar_t* input = nullptr) {
        for (auto a : list)
            if (a.id == id) {
                std::wstring error;
                if (input) CHECK(actions::WithInput(a, input, Dialect::Sqlite, error));
                for (const auto& s : a.statements) c->Execute(Narrow(s));
                return;
            }
        CHECK(false);
    };
    run("stats");
    run("copy-structure", L"t_copy");
    run("truncate");
    run("vacuum");
    for (const auto& a : actions::ActionsFor(EngineKind::Sqlite, {"main", "t_ix", ObjectType::Index, "t"}))
        if (a.id == "reindex") c->Execute(Narrow(a.statements[0]));
    const auto columns = c->TableColumns("main", "t");
    for (auto kind : {actions::Generate::Update, actions::Generate::Delete, actions::Generate::Merge})
        c->Execute(Narrow(actions::GenerateStatement(kind, L"\"t\"", columns, Dialect::Sqlite)));
    run("rename", L"t2");
    auto r = c->Execute("SELECT COUNT(*) FROM sqlite_master WHERE name IN ('t2', 't_copy')");
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row) && row[0].text == "2");
}

TEST(OracleErrorsSayWhere) {
    auto c = OpenConnection(OracleOrSkip());
    bool threw = false;
    try {
        c->Execute("SELECT 1\nFROM dual\nWHERE nope = 1");
    } catch (const DbError& e) {
        threw = true;
        CHECK_EQ(e.code, 904);  // ORA-00904 invalid identifier
        CHECK(std::string(e.what()).find("line 3") != std::string::npos);
    }
    CHECK(threw);
}

TEST(OracleCatalogAndDdl) {
    auto c = OpenConnection(OracleOrSkip());
    DropQuietly(*c, "DROP TABLE sqc_t_cat PURGE");
    DropQuietly(*c, "DROP SEQUENCE sqc_t_seq");
    c->Execute("CREATE TABLE sqc_t_cat (id NUMBER(10) PRIMARY KEY, label VARCHAR2(20) DEFAULT 'x' NOT NULL)");
    c->Execute("CREATE SEQUENCE sqc_t_seq");
    const std::string schema = c->CurrentSchema();
    CHECK(!schema.empty());
    const auto schemas = c->Schemas();
    CHECK(std::find(schemas.begin(), schemas.end(), schema) != schemas.end());
    bool table = false, seq = false;
    for (const auto& o : c->Objects(schema)) {
        table = table || (o.name == "SQC_T_CAT" && o.type == ObjectType::Table);
        seq = seq || (o.name == "SQC_T_SEQ" && o.type == ObjectType::Sequence);
    }
    CHECK(table);
    CHECK(seq);
    const auto cols = c->TableColumns(schema, "SQC_T_CAT");
    CHECK_EQ(cols.size(), 2u);
    CHECK(cols[0].type == "NUMBER(10)");
    CHECK(cols[0].key == "PRI");
    CHECK(cols[1].type == "VARCHAR2(20)");
    CHECK(!cols[1].nullable);
    CHECK(cols[1].defaultValue == "'x'");
    CHECK_EQ(c->TableIndexes(schema, "SQC_T_CAT").size(), 1u);
    const std::string ddl = c->Ddl({schema, "SQC_T_CAT", ObjectType::Table, ""});
    CHECK(ddl.find("CREATE TABLE") != std::string::npos);
    CHECK(ddl.find("STORAGE") == std::string::npos);
    CHECK(!c->Search("sqc_t_ca", 10).empty());
    c->Execute("DROP TABLE sqc_t_cat PURGE");
    c->Execute("DROP SEQUENCE sqc_t_seq");
}

// The object tree's parts of a package and of a type (issue #22).
TEST(OracleMembersOfPackagesAndTypes) {
    auto c = OpenConnection(OracleOrSkip());
    DropQuietly(*c, "DROP PACKAGE sqc_t_pkg");
    DropQuietly(*c, "DROP TYPE sqc_t_list FORCE");
    DropQuietly(*c, "DROP TYPE sqc_t_obj FORCE");
    c->Execute("CREATE PACKAGE sqc_t_pkg AS\n"
               "  FUNCTION total(p_id IN NUMBER) RETURN NUMBER;\n"
               "  PROCEDURE touch;\n"
               "  PROCEDURE touch(p_name IN VARCHAR2, p_out OUT NUMBER);\n"
               "END sqc_t_pkg;");
    // A body that does not compile: the tree marks it.
    try {
        c->Execute("CREATE PACKAGE BODY sqc_t_pkg AS\n"
                   "  FUNCTION total(p_id IN NUMBER) RETURN NUMBER IS BEGIN RETURN no_such_thing; END;\n"
                   "  PROCEDURE touch IS BEGIN NULL; END;\n"
                   "  PROCEDURE touch(p_name IN VARCHAR2, p_out OUT NUMBER) IS BEGIN p_out := 1; END;\n"
                   "END sqc_t_pkg;");
    } catch (const DbError&) {
        // Expected: compile errors are failures (OracleCompileErrorsAreFailures).
    }
    c->Execute("CREATE TYPE sqc_t_obj AS OBJECT (name VARCHAR2(30), amount NUMBER(12,2),\n"
               "  MEMBER FUNCTION label(p_prefix IN VARCHAR2) RETURN VARCHAR2)");
    c->Execute("CREATE TYPE sqc_t_list AS VARRAY(5) OF VARCHAR2(30)");
    const std::string schema = c->CurrentSchema();
    using K = ObjectMember::Kind;

    const auto pkg = c->Members({schema, "SQC_T_PKG", ObjectType::Package, ""});
    CHECK_EQ(pkg.size(), 5u);  // spec, body, total, touch, touch
    CHECK(pkg[0].kind == K::Specification && !pkg[0].invalid);
    CHECK(pkg[1].kind == K::Body && pkg[1].invalid);
    CHECK(pkg[2].kind == K::Function && pkg[2].name == "TOTAL");
    CHECK(pkg[2].detail == "(p_id NUMBER) RETURN NUMBER");
    CHECK(pkg[3].kind == K::Procedure && pkg[3].detail == "()");
    CHECK(pkg[4].detail == "(p_name VARCHAR2, p_out OUT NUMBER)");

    const auto obj = c->Members({schema, "SQC_T_OBJ", ObjectType::Type, ""});
    CHECK_EQ(obj.size(), 4u);  // spec, name, amount, label (no body)
    CHECK(obj[0].kind == K::Specification);
    CHECK(obj[1].kind == K::Attribute && obj[1].name == "NAME" && obj[1].detail == "VARCHAR2(30)");
    CHECK(obj[2].detail == "NUMBER(12,2)");
    CHECK(obj[3].kind == K::Method && obj[3].detail == "(p_prefix VARCHAR2) RETURN VARCHAR2");

    const auto list = c->Members({schema, "SQC_T_LIST", ObjectType::Type, ""});
    CHECK_EQ(list.size(), 2u);
    CHECK(list[1].kind == K::Element && list[1].detail == "VARRAY(5) OF VARCHAR2(30)");

    CHECK(c->Members({schema, "SQC_T_OBJ", ObjectType::Table, ""}).empty());  // only packages and types
    c->Execute("DROP PACKAGE sqc_t_pkg");
    c->Execute("DROP TYPE sqc_t_list FORCE");
    c->Execute("DROP TYPE sqc_t_obj FORCE");
}

// Issue #54: LOCK TABLE changes nothing, but its lock lasts until Rollback, so the session
// reports an open transaction - one holding locks only - and Rollback ends it.
TEST(OracleLockTableIsAnOpenTransaction) {
    const ConnectionProfile p = OracleOrSkip();
    {
        auto c = OpenConnection(p);
        DropQuietly(*c, "DROP TABLE sqc_t_locks PURGE");
        c->Execute("CREATE TABLE sqc_t_locks (id NUMBER(10) PRIMARY KEY)");
    }
    {
        SessionProbe probe(p);
        probe.session.Connect(false);  // autocommit off
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
        probe.session.Run({"LOCK TABLE sqc_t_locks IN ROW EXCLUSIVE MODE"}, {});
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
        const SessionEvent* run = probe.Last(SessionEvent::Type::RunFinished);
        CHECK(run && run->pendingChanges && run->locksOnly);

        probe.session.Run({"INSERT INTO sqc_t_locks VALUES (1)"}, {});
        CHECK(probe.WaitFor([&] { return probe.Count(SessionEvent::Type::RunFinished) == 2; }));
        run = probe.Last(SessionEvent::Type::RunFinished);
        CHECK(run && run->pendingChanges && !run->locksOnly);  // now a change, not just locks

        probe.session.Rollback();
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::TransactionEnded); }));
        const SessionEvent* ended = probe.Last(SessionEvent::Type::TransactionEnded);
        CHECK(ended && !ended->pendingChanges && !ended->locksOnly);

        probe.session.Run({"SELECT id FROM sqc_t_locks FOR UPDATE"}, {});
        CHECK(probe.WaitFor([&] { return probe.Count(SessionEvent::Type::RunFinished) == 3; }));
        run = probe.Last(SessionEvent::Type::RunFinished);
        CHECK(run && run->pendingChanges && run->locksOnly);
        probe.session.Rollback();
        CHECK(probe.WaitFor([&] { return probe.Count(SessionEvent::Type::TransactionEnded) == 2; }));
    }
    auto c = OpenConnection(p);
    c->Execute("DROP TABLE sqc_t_locks PURGE");
}

TEST(OracleCancelStopsALongStatement) {
    const ConnectionProfile p = OracleOrSkip();
    SessionProbe probe(p);
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    const auto start = std::chrono::steady_clock::now();
    // DBMS_SESSION.SLEEP is 18c and later; a counting loop runs anywhere and needs no grant.
    probe.session.Run({"DECLARE n NUMBER := 0; BEGIN WHILE n < 1e10 LOOP n := n + 1; END LOOP; END;"}, {});
    Sleep(1000);
    probe.session.Cancel();
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }, 15));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
}


// --- Database code in git (issue #17) ------------------------------------------------------

TEST(SqliteSourceComparesWithItsFileAndDeploys) {
    TempFile db(L"source.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE t (a INTEGER, b TEXT)");
    const std::wstring viewFile = L"-- the a column\ncreate view v_a as\nselect a from t;\n";
    for (const auto& s : code::DeployStatements(viewFile, Dialect::Sqlite, L"main", code::Kind::View)) c->Execute(Narrow(s));
    const std::string viewSource = c->Source({"main", "v_a", ObjectType::View, {}}, false);
    CHECK(code::SameCode(viewFile, Widen(viewSource), Dialect::Sqlite));
    // A trigger body holds semicolons; the splitter keeps it whole.
    const std::wstring triggerFile = L"CREATE TRIGGER t_b AFTER INSERT ON t BEGIN\n  UPDATE t SET b = 'x' WHERE a = NEW.a;\nEND;\n";
    for (const auto& s : code::DeployStatements(triggerFile, Dialect::Sqlite, L"main", code::Kind::Trigger)) c->Execute(Narrow(s));
    CHECK(code::SameCode(triggerFile, Widen(c->Source({"main", "t_b", ObjectType::Trigger, {}}, false)), Dialect::Sqlite));
    // Changed in git: different until deployed, the same after - and deploying twice works.
    const std::wstring changed = L"create view v_a as\nselect a, b from t;\n";
    CHECK(!code::SameCode(changed, Widen(c->Source({"main", "v_a", ObjectType::View, {}}, false)), Dialect::Sqlite));
    for (int round = 0; round < 2; ++round)
        for (const auto& s : code::DeployStatements(changed, Dialect::Sqlite, L"main", code::Kind::View)) c->Execute(Narrow(s));
    CHECK(code::SameCode(changed, Widen(c->Source({"main", "v_a", ObjectType::View, {}}, false)), Dialect::Sqlite));
    // Not there, and not code: empty, not an error.
    CHECK(c->Source({"main", "nope", ObjectType::View, {}}, false).empty());
    CHECK(c->Source({"main", "t", ObjectType::Table, {}}, false).empty());
}

TEST(SessionLoadsSourceForATab) {
    TempFile db(L"session-source.db");
    {
        auto c = OpenConnection(SqliteProfile(db.path));
        c->Execute("CREATE VIEW v AS SELECT 1 AS one");
    }
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    probe.session.LoadSource(41, {"main", "v", ObjectType::View, {}}, false);
    probe.session.LoadSource(42, {"nosuch", "v", ObjectType::View, {}}, false);  // a schema that is not attached
    CHECK(probe.WaitFor([&] { return probe.Count(SessionEvent::Type::SourceLoaded) == 2; }));
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::SourceLoaded) {
            if (e.run == 41) CHECK(!e.error && e.ddl.find("CREATE VIEW v") == 0);
            if (e.run == 42) CHECK(e.error && !e.message.empty());
        }
}

TEST(SessionExportsEveryCodeObjectToItsFile) {
    TempFile db(L"session-export.db");
    {
        auto c = OpenConnection(SqliteProfile(db.path));
        c->Execute("CREATE TABLE t (id INTEGER PRIMARY KEY, n TEXT)");
        c->Execute("CREATE VIEW v AS SELECT id FROM t");
        c->Execute("CREATE TRIGGER t_ins AFTER INSERT ON t BEGIN UPDATE t SET n = 'x' WHERE id = new.id; END");
    }
    const std::wstring folder = TempPath(L"export");
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder + L"\\main\\view");
    {
        // An existing file under a second extension is the one overwritten, not a new .sql.
        std::ofstream old(folder + L"\\main\\view\\v.vw");
        old << "stale";
    }
    code::Extensions ext = code::DefaultExtensions(EngineKind::Sqlite);
    ext[code::Kind::View] = {L"sql", L"vw"};
    SessionProbe probe(SqliteProfile(db.path));
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    probe.session.ExportCode(7, {"main"}, folder, ext, std::make_shared<std::atomic<bool>>(false));
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::ExportFinished); }));
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::ExportFinished) {
            CHECK(!e.error);
            CHECK_EQ(e.count, 2u);  // the view and the trigger; the table is not code
            CHECK(e.names.empty());
        }
    auto read = [](const std::wstring& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    CHECK(read(folder + L"\\main\\view\\v.vw").find("CREATE VIEW v AS SELECT id FROM t") == 0);
    CHECK(!std::filesystem::exists(folder + L"\\main\\view\\v.sql"));
    const std::string trigger = read(folder + L"\\main\\trigger\\t_ins.sql");
    CHECK(trigger.find("CREATE TRIGGER t_ins") == 0);
    CHECK(trigger.find("\r\n") != std::string::npos);  // CRLF, as the editor saves

    // With tables (issue #111): the table's CREATE TABLE too, in main\table, and what schema
    // compare reads from the database is the same as that file.
    probe.events.clear();
    probe.session.ExportCode(8, {"main"}, folder, ext, std::make_shared<std::atomic<bool>>(false), {}, true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::ExportFinished); }));
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::ExportFinished) CHECK(!e.error && e.count == 3u && e.names.empty());
    const std::string table = read(folder + L"\\main\\table\\t.sql");
    CHECK(table.find("CREATE TABLE") == 0 && table.find("\r\n") != std::string::npos);
    CHECK(table.find("main") == std::string::npos);  // unqualified
    probe.events.clear();
    probe.session.LoadDesigns(9, "main");
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Designs); }));
    for (const auto& e : probe.events)
        if (e.type == SessionEvent::Type::Designs) {
            const auto entries = compare::CompareWithFiles(e.designs, {{"t", table}}, Dialect::Sqlite);
            CHECK(entries.size() == 1 && entries[0].status == compare::Status::Same);
        }
    std::filesystem::remove_all(folder, ec);
}
namespace {

// A scratch working copy, removed afterwards; tests skip without git rather than fail.
struct TempRepo {
    std::wstring path;
    TempRepo() : path(TempPath(L"repo")) {
        if (git::Executable().empty()) SKIP("git is not installed");
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path + L"\\db\\DBSERVER");
        Git({L"init", L"-q"});
        // A local identity and branch name, so the test does not depend on the machine's config.
        Git({L"config", L"user.name", L"SQLClient tests"});
        Git({L"config", L"user.email", L"tests@example.invalid"});
        Git({L"config", L"commit.gpgsign", L"false"});
        Git({L"symbolic-ref", L"HEAD", L"refs/heads/main"});
    }
    ~TempRepo() {
        std::error_code ec;
        // git marks its objects read-only; clear that or remove_all fails on them.
        for (auto& e : std::filesystem::recursive_directory_iterator(path, ec))
            SetFileAttributesW(e.path().c_str(), FILE_ATTRIBUTE_NORMAL);
        std::filesystem::remove_all(path, ec);
    }
    void Git(const std::vector<std::wstring>& args) {
        const git::Result r = git::Run(path, args);
        if (!r.Ok()) SQC_FAIL("git " + Narrow(args[0]) + ": " + Narrow(r.Message()));
    }
    void Write(const std::wstring& rel, const std::string& text) {
        std::filesystem::create_directories(std::filesystem::path(path + L"\\" + rel).parent_path());
        std::ofstream f(std::filesystem::path(path + L"\\" + rel), std::ios::binary);
        CHECK(f.good());
        f << text;
    }
};

}  // namespace

TEST(GitWorkingCopyStatusCommitAndBranches) {
    TempRepo repo;
    const std::wstring instance = repo.path + L"\\db\\DBSERVER";
    git::RepoInfo info = git::Inspect(instance);
    CHECK(info.ok);
    CHECK(info.prefix == L"db\\DBSERVER\\");
    CHECK(info.branch == L"main");
    CHECK(git::Inspect(repo.path + L"\\missing").error.find(L"doesn't exist") != std::wstring::npos);

    repo.Write(L"db\\DBSERVER\\APP_TEST\\procedure\\DO_IT.prc", "create procedure do_it is begin null; end;\n/\n");
    repo.Write(L"notes.txt", "outside the instance folder\n");
    std::wstring error;
    auto changes = git::Status(instance, error);
    CHECK(error.empty());
    // Only the instance's files, with paths from the root.
    CHECK_EQ(changes.size(), 1u);
    CHECK(changes[0].path == L"db\\DBSERVER\\APP_TEST\\procedure\\DO_IT.prc");
    CHECK(changes[0].Untracked() && changes[0].Describe() == L"New");

    git::Result r = git::Commit(info.topLevel, L"Add DO_IT", {changes[0].path});
    CHECK(r.Ok());
    CHECK(git::Status(instance, error).empty());
    // notes.txt was not part of it.
    CHECK(git::Run(repo.path, {L"status", L"--porcelain"}).out.find("notes.txt") != std::string::npos);

    CHECK(git::CreateBranch(instance, L"feature/x").Ok());
    CHECK(git::Inspect(instance).branch == L"feature/x");
    repo.Write(L"db\\DBSERVER\\APP_TEST\\procedure\\DO_IT.prc", "create procedure do_it is begin null; null; end;\n/\n");
    changes = git::Status(instance, error);
    CHECK(changes.size() == 1 && changes[0].Describe() == L"Modified");
    CHECK(git::Commit(info.topLevel, L"Change DO_IT", {changes[0].path}).Ok());
    const git::Branches b = git::ListBranches(instance, error);
    CHECK(b.local.size() == 2);
    CHECK(git::Switch(instance, L"main", false).Ok());
    CHECK(git::Inspect(instance).branch == L"main");
    // Pull with no remote fails with git's own words, never hangs.
    r = git::Pull(instance);
    CHECK(!r.Ok() && !r.Message().empty());
}

// Issue #63: the assistant's git read tools see only the instance folder, paths relative to
// it, and author names only where data is allowed.
TEST(AssistantGitToolsReadOnlyTheInstanceFolder) {
    TempRepo repo;
    const std::wstring instance = repo.path + L"\\db\\DBSERVER";
    repo.Write(L"db\\DBSERVER\\HR\\procedure\\DO_IT.prc", "create procedure do_it is begin null; end;\n/\n");
    repo.Write(L"notes.txt", "outside\n");
    repo.Git({L"add", L"-A"});
    repo.Git({L"commit", L"-q", L"-m", L"First"});
    repo.Write(L"db\\DBSERVER\\HR\\procedure\\DO_IT.prc", "create procedure do_it is begin null; null; end;\n/\n");
    repo.Write(L"notes.txt", "outside, changed\n");
    auto call = [](const char* name, const char* input) {
        return assistant::ToolCall{"id", name, json::Parse(input)};
    };
    using assistant::Access;

    ToolOutcome o = RunGitReadTool(instance, call("git_status", "{}"), Access::SchemaOnly);
    CHECK(!o.error);
    CHECK(o.content.find("Branch: main") != std::string::npos);
    CHECK(o.content.find("Modified\tHR/procedure/DO_IT.prc") != std::string::npos);
    CHECK(o.content.find("notes.txt") == std::string::npos);

    o = RunGitReadTool(instance, call("git_diff", R"({"from":"","to":"","path":""})"), Access::SchemaOnly);
    CHECK(!o.error);
    CHECK(o.content.find("+create procedure do_it is begin null; null; end;") != std::string::npos);
    CHECK(o.content.find("notes.txt") == std::string::npos);

    o = RunGitReadTool(instance, call("git_log", R"({"path":""})"), Access::SchemaOnly);
    CHECK(o.content.find("First") != std::string::npos);
    CHECK(o.content.find("SQLClient tests") == std::string::npos);  // no author at Schema only
    o = RunGitReadTool(instance, call("git_log", R"({"path":"HR"})"), Access::SchemaAndData);
    CHECK(o.content.find("SQLClient tests") != std::string::npos);
    CHECK(o.content.find("tests@example.invalid") == std::string::npos);  // never the email

    o = RunGitReadTool(instance, call("git_show_file", R"({"revision":"HEAD","path":"HR\\procedure\\DO_IT.prc"})"), Access::SchemaOnly);
    CHECK(!o.error);
    CHECK(o.content == "create procedure do_it is begin null; end;\n/\n");
    o = RunGitReadTool(instance, call("git_show_file", R"({"revision":"HEAD","path":"nothing.sql"})"), Access::SchemaOnly);
    CHECK(o.error && !o.content.empty());
    // An empty revision reads the file as it is now, even one never committed.
    repo.Write(L"db\\DBSERVER\\HR\\function\\NEW_ONE.fnc", "create function new_one return number is begin return 1; end;\n");
    o = RunGitReadTool(instance, call("git_show_file", R"({"revision":"","path":"HR/function/NEW_ONE.fnc"})"), Access::SchemaOnly);
    CHECK(!o.error && o.content.find("new_one") != std::string::npos);
    o = RunGitReadTool(instance, call("git_show_file", R"({"revision":"","path":"HR"})"), Access::SchemaOnly);
    CHECK(o.error);  // a folder is not a file
}

// Issue #67: git_compare_database is the export page's comparison: a real export through the
// session, against a real repository, one object in each state.
TEST(AssistantComparesTheDatabasesCodeWithTheBranch) {
    TempRepo repo;
    const std::wstring instance = repo.path + L"\\db\\DBSERVER";
    repo.Write(L"db\\DBSERVER\\main\\view\\v_same.sql", "CREATE VIEW v_same AS SELECT id FROM t;\n");
    repo.Write(L"db\\DBSERVER\\main\\view\\v_diff.sql", "CREATE VIEW v_diff AS SELECT id FROM t;\n");
    repo.Write(L"db\\DBSERVER\\main\\view\\v_gitonly.sql", "CREATE VIEW v_gitonly AS SELECT 2 AS y;\n");
    repo.Write(L"db\\DBSERVER\\README.md", "not code\n");
    repo.Git({L"add", L"-A"});
    repo.Git({L"commit", L"-q", L"-m", L"First"});
    // Edited since the commit, to what the database has: "does the database have my edit yet?"
    repo.Write(L"db\\DBSERVER\\main\\view\\v_diff.sql", "create view v_diff AS SELECT id, name FROM t;\r\n");

    TempFile db(L"compare.db");
    {
        auto c = OpenConnection(SqliteProfile(db.path));
        c->Execute("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT)");
        c->Execute("CREATE VIEW v_same AS SELECT id FROM t");
        c->Execute("CREATE VIEW v_diff AS SELECT id, name FROM t");
        c->Execute("CREATE VIEW v_dbonly AS SELECT 1 AS x");
    }
    const std::wstring exported = TempPath(L"compare-export");
    std::error_code ec;
    std::filesystem::remove_all(exported, ec);
    std::filesystem::create_directories(exported);
    const code::Extensions extensions = code::DefaultExtensions(EngineKind::Sqlite);
    {
        SessionProbe probe(SqliteProfile(db.path));
        probe.session.Connect(true);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
        probe.session.ExportCode(7, {"main"}, exported, extensions, std::make_shared<std::atomic<bool>>(false), instance);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::ExportFinished); }));
        CHECK(!probe.Last(SessionEvent::Type::ExportFinished)->error);
    }

    CodeComparison in;
    in.folder = instance;
    in.exported = exported;
    in.schema = L"main";
    in.engine = EngineKind::Sqlite;
    in.dialect = Dialect::Sqlite;
    in.extensions = extensions;
    ToolOutcome o = CompareCodeWithGit(in);
    CHECK(!o.error);
    CHECK(o.content.find("1 match, 1 differ, 1 only in the database, 1 only in git") != std::string::npos);
    CHECK(o.content.find("differs\tView\tv_diff\tmain/view/v_diff.sql\tuncommitted edits: the folder's copy matches the database, so the database has the edit and the commit doesn't") !=
          std::string::npos);
    CHECK(o.content.find("only in the database\tView\tv_dbonly") != std::string::npos);
    CHECK(o.content.find("only in git\tView\tv_gitonly") != std::string::npos);
    CHECK(o.content.find("README") == std::string::npos);
    CHECK(o.content.find("against the database (") == std::string::npos);  // diffs only for one object
    CHECK(o.summary == "Compared main with git: 3 differ, 1 file with uncommitted edits");

    in.object = L"V_DIFF";  // any case
    o = CompareCodeWithGit(in);
    CHECK(o.content.find("0 match, 1 differ, 0 only in the database, 0 only in git") != std::string::npos);
    CHECK(o.content.find("The last commit against the database") != std::string::npos);
    CHECK(o.content.find("+ ") != std::string::npos && o.content.find("name") != std::string::npos);

    in.object = L"v_same";
    o = CompareCodeWithGit(in);
    CHECK(o.summary == "Compared main.v_same with git: all match");

    in.object = L"t";  // a table: not code
    o = CompareCodeWithGit(in);
    CHECK(!o.error && o.content.find("No code object named t") != std::string::npos);
    std::filesystem::remove_all(exported, ec);
}

// Issue #28: the Database export page compares with the branch's commit, read in one go.
TEST(GitCommittedFilesAreTheBranchsCopy) {
    TempRepo repo;
    const std::wstring instance = repo.path + L"\\db\\DBSERVER";
    std::wstring error;
    auto all = [](const std::wstring&) { return true; };
    CHECK(git::CommittedFiles(instance, all, error).empty());  // no commits yet: nothing, and no error
    CHECK(error.empty());

    repo.Write(L"db\\DBSERVER\\HR\\procedure\\DO_IT.prc", "committed\n");  // LF: autocrlf would store CRLF as LF anyway
    repo.Write(L"db\\DBSERVER\\HR\\view\\V A.vw", "with a space\n");
    repo.Write(L"db\\DBSERVER\\README.md", "not code\n");
    repo.Write(L"db\\OTHER\\HR\\view\\X.vw", "another instance\n");
    repo.Git({L"add", L"-A"});
    repo.Git({L"commit", L"-q", L"-m", L"files"});
    repo.Write(L"db\\DBSERVER\\HR\\procedure\\DO_IT.prc", "edited, not committed\n");

    const auto files = git::CommittedFiles(instance, [](const std::wstring& rel) { return rel.find(L"HR\\") == 0; }, error);
    CHECK(error.empty());
    CHECK_EQ(files.size(), 2u);  // the instance's own HR files: not README.md, not db\OTHER
    const auto it = files.find(L"HR\\procedure\\DO_IT.prc");
    CHECK(it != files.end() && it->second == "committed\n");  // the commit's bytes, not the edit
    CHECK(files.count(L"HR\\view\\V A.vw") == 1);
}

TEST(OracleSourceComparesWithItsFile) {
    auto c = OpenConnection(OracleOrSkip());
    const std::string schema = c->CurrentSchema();
    const std::wstring wschema = Widen(schema);
    DropQuietly(*c, "DROP PROCEDURE sqc_t_git_proc");
    DropQuietly(*c, "DROP PACKAGE sqc_t_git_pkg");
    DropQuietly(*c, "DROP TYPE sqc_t_git_type");
    DropQuietly(*c, "DROP VIEW sqc_t_git_view");
    auto deploy = [&](const std::wstring& file, code::Kind kind) {
        for (const auto& s : code::DeployStatements(file, Dialect::Oracle, wschema, kind)) c->Execute(Narrow(s));
    };
    auto same = [&](const std::wstring& file, ObjectType type, const char* name, bool body) {
        return code::SameCode(file, Widen(c->Source({schema, name, type, {}}, body)), Dialect::Oracle);
    };

    const std::wstring proc = L"-- header comment\ncreate procedure sqc_t_git_proc (p in number) is\nbegin\n  null; -- keep\nend;\n/\n";
    deploy(proc, code::Kind::Procedure);
    CHECK(same(proc, ObjectType::Procedure, "SQC_T_GIT_PROC", false));
    CHECK(!same(L"create procedure sqc_t_git_proc (p in number) is\nbegin\n  null;\nend;\n/", ObjectType::Procedure,
                "SQC_T_GIT_PROC", false));

    const std::wstring spec = L"create package sqc_t_git_pkg as\n  function f return number;\nend sqc_t_git_pkg;\n/\n";
    const std::wstring body = L"create package body sqc_t_git_pkg as\n  function f return number is\n  begin\n    return 1;\n  end;\nend sqc_t_git_pkg;\n/\n";
    deploy(spec, code::Kind::PackageSpec);
    deploy(body, code::Kind::PackageBody);
    CHECK(same(spec, ObjectType::Package, "SQC_T_GIT_PKG", false));
    CHECK(same(body, ObjectType::Package, "SQC_T_GIT_PKG", true));
    CHECK(!same(spec, ObjectType::Package, "SQC_T_GIT_PKG", true));

    const std::wstring type = L"create type sqc_t_git_type as object (x number);\n/\n";
    deploy(type, code::Kind::TypeSpec);
    CHECK(same(type, ObjectType::Type, "SQC_T_GIT_TYPE", false));

    const std::wstring view = L"create view sqc_t_git_view as\nselect 1 as one from dual;\n";
    deploy(view, code::Kind::View);
    CHECK(same(view, ObjectType::View, "SQC_T_GIT_VIEW", false));
    deploy(view, code::Kind::View);  // again: OR REPLACE makes a redeploy fine

    bool sawType = false;
    for (const auto& o : c->Objects(schema)) sawType = sawType || (o.name == "SQC_T_GIT_TYPE" && o.type == ObjectType::Type);
    CHECK(sawType);
    CHECK(c->Source({schema, "SQC_T_GIT_NOPE", ObjectType::Procedure, {}}, false).empty());
    CHECK(c->Source({schema, "SQC_T_GIT_NOPE", ObjectType::View, {}}, false).empty());

    c->Execute("DROP VIEW sqc_t_git_view");
    c->Execute("DROP TYPE sqc_t_git_type");
    c->Execute("DROP PACKAGE sqc_t_git_pkg");
    c->Execute("DROP PROCEDURE sqc_t_git_proc");
}
// --- Schema browser tabs (issue #34) ---------------------------------------------------------

namespace {

// Whether some row holds every one of `cells` (in any columns): the tests say what must be
// there without pinning column order.
bool HasRow(const ObjectDetail& d, std::initializer_list<std::string> cells) {
    for (const Row& r : d.rows) {
        bool all = true;
        for (const std::string& want : cells) {
            bool found = false;
            for (const Cell& c : r) found = found || (!c.null && c.text == want);
            all = all && found;
        }
        if (all) return true;
    }
    return false;
}

std::string Describe(const ObjectInfo& o, DetailTab tab, const ObjectDetail& d) {
    return o.name + " / " + Narrow(DetailTabName(tab)) + ": " + d.error;
}

// Every tab the browser offers for `o` loads without a server error.
void EveryTabLoads(Connection& c, const ObjectInfo& o) {
    for (DetailTab tab : DetailTabsFor(c.Kind(), o.type)) {
        if (o.type == ObjectType::Table || o.type == ObjectType::View)
            if (tab == DetailTab::Columns || tab == DetailTab::Indexes) continue;  // TableColumns / TableIndexes
        const ObjectDetail d = LoadObjectDetail(c, o, tab, 50);
        if (!d.error.empty()) SQC_FAIL(Describe(o, tab, d));
    }
}

}  // namespace

TEST(SqliteObjectDetailTabs) {
    TempFile db(L"details.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    c->Execute("CREATE TABLE parent (id INTEGER PRIMARY KEY, code TEXT NOT NULL UNIQUE)");
    c->Execute("CREATE TABLE child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES parent(id) ON DELETE CASCADE)");
    c->Execute("CREATE VIEW v_parent AS SELECT code FROM parent");
    c->Execute("CREATE TRIGGER parent_touch AFTER INSERT ON parent BEGIN SELECT 1; END");
    c->Execute("CREATE INDEX child_parent ON child(parent_id DESC)");
    c->Execute("INSERT INTO parent (code) VALUES ('a'), ('b')");
    const ObjectInfo parent{"main", "parent", ObjectType::Table, {}}, child{"main", "child", ObjectType::Table, {}};

    ObjectDetail d = LoadObjectDetail(*c, parent, DetailTab::Constraints, 100);
    CHECK(d.error.empty());
    CHECK(HasRow(d, {"PRIMARY KEY", "id"}));
    CHECK(HasRow(d, {"UNIQUE", "code"}));
    CHECK(HasRow(d, {"NOT NULL", "code"}));

    d = LoadObjectDetail(*c, parent, DetailTab::Referential, 100);
    CHECK(HasRow(d, {"Referenced by", "child", "id", "parent_id", "CASCADE"}));
    CHECK_EQ(d.nameColumn, 1);  // a double-click opens the child table
    d = LoadObjectDetail(*c, child, DetailTab::Referential, 100);
    CHECK(HasRow(d, {"References", "parent", "parent_id", "id"}));

    d = LoadObjectDetail(*c, parent, DetailTab::Triggers, 100);
    CHECK(HasRow(d, {"parent_touch"}));
    CHECK(d.linkType == ObjectType::Trigger);

    d = LoadObjectDetail(*c, parent, DetailTab::Statistics, 100);  // one row, shown as name/value pairs
    CHECK(d.error.empty());
    CHECK_EQ(d.columns.size(), 2u);
    CHECK(HasRow(d, {"Rows", "2"}));
    CHECK(HasRow(d, {"Indexes", "1"}));
    bool sized = false;
    for (const Row& r : d.rows) sized = sized || (r[0].text == "Size (bytes)" && !r[1].null);
    CHECK(sized);  // dbstat is compiled in

    d = LoadObjectDetail(*c, parent, DetailTab::UsedBy, 100);
    CHECK(HasRow(d, {"v_parent", "VIEW"}));
    CHECK(HasRow(d, {"child", "TABLE"}));

    d = LoadObjectDetail(*c, parent, DetailTab::Data, 100);
    CHECK_EQ(d.rows.size(), 2u);
    CHECK_EQ(d.columns.size(), 2u);
    CHECK(!d.limited);
    CHECK(LoadObjectDetail(*c, parent, DetailTab::Data, 2).limited);

    d = LoadObjectDetail(*c, {"main", "child_parent", ObjectType::Index, "child"}, DetailTab::Columns, 100);
    CHECK(HasRow(d, {"parent_id", "DESC"}));
    CHECK(LoadObjectDetail(*c, {"main", "parent_touch", ObjectType::Trigger, "parent"}, DetailTab::Source, 1)
              .text.find("CREATE TRIGGER") == 0);
    CHECK(!LoadObjectDetail(*c, parent, DetailTab::Grants, 1).error.empty());  // SQLite has none: an error, not a throw

    EveryTabLoads(*c, parent);
    EveryTabLoads(*c, {"main", "v_parent", ObjectType::View, {}});
}

// Read-only (house rule: nothing is created or changed on the house server): every tab of a
// table, a view and a routine that the server already has.
TEST(MySqlObjectDetailTabsReadOnly) {
    auto c = OpenConnection(HouseOrSkip());
    auto first = [&](const std::string& sql, ObjectType type) {
        auto r = c->Execute(sql);
        Row row;
        ObjectInfo o{"", "", type, {}};
        if (r.cursor && r.cursor->Fetch(row)) {
            o.schema = row[0].text;
            o.name = row[1].text;
            if (row.size() > 2 && row[2].text == "FUNCTION") o.type = ObjectType::Function;
            r.cursor->Abandon();
        }
        return o;
    };
    const ObjectInfo table = first("SELECT TABLE_SCHEMA, TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = 'mysql'"
                                   " AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME LIMIT 1",
                                   ObjectType::Table);
    CHECK(!table.name.empty());
    EveryTabLoads(*c, table);
    const ObjectDetail stats = LoadObjectDetail(*c, table, DetailTab::Statistics, 10);
    bool engine = false;
    for (const Row& r : stats.rows) engine = engine || r[0].text == "Engine";
    CHECK(engine);
    const ObjectInfo view = first("SELECT TABLE_SCHEMA, TABLE_NAME FROM information_schema.VIEWS ORDER BY 1, 2 LIMIT 1",
                                  ObjectType::View);
    if (!view.name.empty()) EveryTabLoads(*c, view);
    const ObjectInfo routine = first("SELECT ROUTINE_SCHEMA, ROUTINE_NAME, ROUTINE_TYPE FROM information_schema.ROUTINES"
                                     " ORDER BY 1, 2 LIMIT 1",
                                     ObjectType::Procedure);
    if (!routine.name.empty()) EveryTabLoads(*c, routine);
}

// Issue #48: the Monitor pages. Read only on every engine, so the MySQL one is safe on the
// house server. A login without the privilege gets the server's reason, never a throw.
TEST(MonitorViewsSqliteNotAvailable) {
    TempFile db(L"monitor.db");
    auto c = OpenConnection(SqliteProfile(db.path));
    for (MonitorView v : {MonitorView::Sessions, MonitorView::Locks}) {
        const ObjectDetail d = LoadMonitor(*c, v, 100);
        CHECK(!d.error.empty());
        CHECK(d.rows.empty());
    }
}

namespace {
std::string ConnectionIdOf(Connection& c, const char* sql) {
    auto r = c.Execute(sql);
    Row row;
    std::string id;
    if (r.cursor && r.cursor->Fetch(row) && !row.empty()) id = row[0].text;
    if (r.cursor) r.cursor->Abandon();
    return id;
}
int ColumnNamed(const ObjectDetail& d, const std::string& name) {
    for (size_t i = 0; i < d.columns.size(); ++i)
        if (d.columns[i].name == name) return static_cast<int>(i);
    return -1;
}
}  // namespace

TEST(MySqlMonitorViewsReadOnly) {
    auto c = OpenConnection(HouseOrSkip());
    auto other = OpenConnection(HouseOrSkip());  // another of this app's connections
    const std::string me = ConnectionIdOf(*c, "SELECT CONNECTION_ID()");
    const std::string them = ConnectionIdOf(*other, "SELECT CONNECTION_ID()");
    const ObjectDetail sessions = LoadMonitor(*c, MonitorView::Sessions, 5000);
    CHECK(sessions.error.empty());
    // Issue #56: the monitor's own connection is left out; this app's others are marked.
    const int own = ColumnNamed(sessions, "This app");
    CHECK(own >= 0);
    bool sawMe = false, sawThem = false, marked = false;
    for (const Row& s : sessions.rows) {
        sawMe = sawMe || s[0].text == me;
        if (s[0].text == them) {
            sawThem = true;
            marked = own >= 0 && s[own].text == "Yes";
        }
    }
    CHECK(!sawMe);
    CHECK(sawThem);
    CHECK(marked);
    const ObjectDetail locks = LoadMonitor(*c, MonitorView::Locks, 5000);
    CHECK(locks.error.empty() || locks.rows.empty());
    if (locks.error.empty()) CHECK(!locks.columns.empty());
}

// Without V$ access (app_test before issue #58's grant) only the clean privilege error is
// checked; with it, the grids themselves: this app's other session listed and marked, the
// monitor's own left out, and a table lock appearing and going with its transaction.
TEST(OracleTopSql) {  // issue #96
    auto c = OpenConnection(OracleOrSkip());
    for (int i = 0; i < 3; ++i) c->Execute("SELECT /* sqc-topsql-test */ COUNT(*) FROM all_objects WHERE ROWNUM < 50");
    const ObjectDetail top = LoadMonitor(*c, MonitorView::TopSql, 5000);
    if (!top.error.empty()) {
        CHECK(top.error.find("ORA-") != std::string::npos);
        SKIP("no V$ access for this login");
    }
    const int statement = ColumnNamed(top, "Statement"), runs = ColumnNamed(top, "Executions");
    CHECK(statement >= 0 && runs >= 0 && ColumnNamed(top, "Elapsed (s)") >= 0 && ColumnNamed(top, "Buffer gets") >= 0);
    CHECK(top.rows.size() <= 200);
    bool found = false;
    for (const Row& r : top.rows) found = found || r[statement].text.find("sqc-topsql-test") != std::string::npos;
    CHECK(found || top.rows.size() == 200);  // ours - unless a busy server has 200 costlier
    std::printf("  %zu statements; ours %s\n", top.rows.size(), found ? "listed" : "not in the top 200");
}

TEST(OracleMonitorViews) {
    const ConnectionProfile profile = OracleOrSkip();
    auto c = OpenConnection(profile);
    auto other = OpenConnection(profile);
    const std::string me = ConnectionIdOf(*c, "SELECT SYS_CONTEXT('USERENV', 'SID') FROM dual");
    const std::string them = ConnectionIdOf(*other, "SELECT SYS_CONTEXT('USERENV', 'SID') FROM dual");
    const ObjectDetail sessions = LoadMonitor(*c, MonitorView::Sessions, 5000);
    if (!sessions.error.empty()) {
        CHECK(sessions.error.find("ORA-") != std::string::npos);  // a privilege, said by the server
        const ObjectDetail locks = LoadMonitor(*c, MonitorView::Locks, 5000);
        CHECK(locks.error.find("ORA-") != std::string::npos);
        SKIP("no V$ access for this login: GRANT SELECT_CATALOG_ROLE to check the grids (issue #58)");
    }
    CHECK_EQ(sessions.sessionColumn, 0);
    CHECK_EQ(ColumnNamed(sessions, "Serial#"), sessions.serialColumn);
    const int own = ColumnNamed(sessions, "This app");
    CHECK(own >= 0);
    bool sawMe = false, sawThem = false, marked = false;
    for (const Row& s : sessions.rows) {
        sawMe = sawMe || s[0].text == me;
        if (s[0].text == them) {
            sawThem = true;
            marked = own >= 0 && s[own].text == "Yes";
        }
    }
    CHECK(!sawMe);
    CHECK(sawThem && marked);

    c->Execute("BEGIN EXECUTE IMMEDIATE 'CREATE TABLE sqc_t_lockme (n NUMBER)'; EXCEPTION WHEN OTHERS THEN NULL; END;");
    auto lockedBy = [&](const std::string& sid) {
        const ObjectDetail locks = LoadMonitor(*c, MonitorView::Locks, 5000);
        CHECK(locks.error.empty());
        CHECK_EQ(locks.nameColumn, 9);
        CHECK_EQ(locks.sessionColumn, 0);
        CHECK_EQ(locks.serialColumn, 1);
        for (const Row& l : locks.rows)
            if (l[0].text == sid && locks.nameColumn >= 0 && l[static_cast<size_t>(locks.nameColumn)].text == "SQC_T_LOCKME")
                return true;
        return false;
    };
    // A connection opened directly autocommits (only the app's session turns it off), and a
    // committed LOCK TABLE has already let go: with autocommit on, this check saw no lock at all
    // the first time it could run, after issue #58's grant.
    other->SetAutocommit(false);
    other->Execute("LOCK TABLE sqc_t_lockme IN EXCLUSIVE MODE");
    CHECK(lockedBy(them));
    other->Execute("ROLLBACK");
    CHECK(!lockedBy(them));
    c->Execute("DROP TABLE sqc_t_lockme");
}

// Issue #59: the kill statements parse on a real server. Aimed at the test's own second
// connection with a serial# that cannot match, so the worst case is ending that connection;
// app_test has no ALTER SYSTEM, so the expected answer is ORA-01031 (or ORA-00030, no such
// session) - either way not a syntax error.
TEST(OracleKillStatementsParse) {
    auto c = OpenConnection(OracleOrSkip());
    auto victim = OpenConnection(OracleOrSkip());
    auto r = victim->Execute(OwnSessionQuery(EngineKind::Oracle));
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    const std::string sid = row[0].text;
    r.cursor->Abandon();
    for (KillKind kind : {KillKind::Session, KillKind::Statement}) {
        const std::string sql = KillStatement(EngineKind::Oracle, sid, "0", kind);
        CHECK(!sql.empty());
        try {
            c->Execute(sql);
        } catch (const DbError& e) {
            const std::string m = e.what();
            CHECK(m.find("ORA-01031") != std::string::npos || m.find("ORA-00030") != std::string::npos ||
                  m.find("ORA-00027") != std::string::npos);
        }
    }
}

TEST(OracleObjectDetailTabs) {
    auto c = OpenConnection(OracleOrSkip());
    for (const char* drop : {"DROP VIEW sqc_t_dv", "DROP TABLE sqc_t_dchild PURGE", "DROP TABLE sqc_t_dparent PURGE",
                             "DROP PACKAGE sqc_t_dpkg", "DROP PROCEDURE sqc_t_dproc", "DROP SEQUENCE sqc_t_dseq",
                             "DROP TYPE sqc_t_dobj FORCE"})
        DropQuietly(*c, drop);
    c->Execute("CREATE TABLE sqc_t_dparent (id NUMBER(10) PRIMARY KEY, code VARCHAR2(10) NOT NULL"
               " CONSTRAINT sqc_t_dparent_uk UNIQUE, qty NUMBER CONSTRAINT sqc_t_dparent_ck CHECK (qty >= 0))");
    c->Execute("CREATE TABLE sqc_t_dchild (id NUMBER(10) PRIMARY KEY, parent_id NUMBER(10)"
               " CONSTRAINT sqc_t_dchild_fk REFERENCES sqc_t_dparent (id) ON DELETE CASCADE)");
    c->Execute("CREATE INDEX sqc_t_dchild_ix ON sqc_t_dchild (parent_id)");
    c->Execute("CREATE VIEW sqc_t_dv AS SELECT id, code FROM sqc_t_dparent");
    c->Execute("CREATE OR REPLACE TRIGGER sqc_t_dtrg BEFORE INSERT ON sqc_t_dparent FOR EACH ROW BEGIN NULL; END;");
    c->Execute("CREATE OR REPLACE PROCEDURE sqc_t_dproc (p_id IN NUMBER, p_code OUT VARCHAR2) AS"
               " BEGIN SELECT code INTO p_code FROM sqc_t_dparent WHERE id = p_id; END;");
    c->Execute("CREATE OR REPLACE PACKAGE sqc_t_dpkg AS FUNCTION twice (x NUMBER) RETURN NUMBER; END;");
    c->Execute("CREATE OR REPLACE PACKAGE BODY sqc_t_dpkg AS FUNCTION twice (x NUMBER) RETURN NUMBER IS BEGIN RETURN x * 2; END; END;");
    c->Execute("CREATE OR REPLACE TYPE sqc_t_dobj AS OBJECT (n NUMBER, label VARCHAR2(20), MEMBER FUNCTION show RETURN VARCHAR2)");
    c->Execute("CREATE SEQUENCE sqc_t_dseq INCREMENT BY 5");
    c->Execute("INSERT INTO sqc_t_dparent VALUES (1, 'a', 3)");
    c->Execute("COMMIT");
    const std::string s = c->CurrentSchema();
    const ObjectInfo parent{s, "SQC_T_DPARENT", ObjectType::Table, {}};

    ObjectDetail d = LoadObjectDetail(*c, parent, DetailTab::Constraints, 100);
    CHECK(d.error.empty());
    CHECK(HasRow(d, {"SQC_T_DPARENT_UK", "Unique", "CODE"}));
    CHECK(HasRow(d, {"SQC_T_DPARENT_CK", "Check", "qty >= 0"}));
    d = LoadObjectDetail(*c, parent, DetailTab::Referential, 100);
    CHECK(HasRow(d, {"Referenced by", "SQC_T_DCHILD_FK", "SQC_T_DCHILD", "PARENT_ID", "CASCADE"}));
    CHECK(HasRow(LoadObjectDetail(*c, parent, DetailTab::Triggers, 100), {"SQC_T_DTRG"}));
    d = LoadObjectDetail(*c, parent, DetailTab::UsedBy, 100);
    CHECK(HasRow(d, {"SQC_T_DV", "VIEW"}));
    CHECK(HasRow(d, {"SQC_T_DPROC", "PROCEDURE"}));
    CHECK_EQ(LoadObjectDetail(*c, parent, DetailTab::Data, 100).rows.size(), 1u);
    d = LoadObjectDetail(*c, parent, DetailTab::Statistics, 100);
    bool created = false;
    for (const Row& r : d.rows) created = created || (r[0].text == "Created" && !r[1].null);
    CHECK(created);

    const ObjectInfo proc{s, "SQC_T_DPROC", ObjectType::Procedure, {}};
    CHECK(HasRow(LoadObjectDetail(*c, proc, DetailTab::Arguments, 100), {"P_ID", "IN"}));
    CHECK(HasRow(LoadObjectDetail(*c, proc, DetailTab::Uses, 100), {"SQC_T_DPARENT", "TABLE"}));
    const ObjectInfo pkg{s, "SQC_T_DPKG", ObjectType::Package, {}};
    CHECK(LoadObjectDetail(*c, pkg, DetailTab::Body, 1).text.find("PACKAGE BODY") != std::string::npos);
    CHECK(HasRow(LoadObjectDetail(*c, pkg, DetailTab::Arguments, 100), {"TWICE", "X"}));
    const ObjectInfo obj{s, "SQC_T_DOBJ", ObjectType::Type, {}};
    CHECK(HasRow(LoadObjectDetail(*c, obj, DetailTab::Attributes, 100), {"LABEL", "VARCHAR2(20)"}));
    CHECK(HasRow(LoadObjectDetail(*c, obj, DetailTab::Methods, 100), {"SHOW"}));
    d = LoadObjectDetail(*c, {s, "SQC_T_DSEQ", ObjectType::Sequence, {}}, DetailTab::Properties, 100);
    if (!HasRow(d, {"Increment", "5"})) {
        std::string got = d.error;
        for (const Row& r : d.rows) got += " | " + r[0].text + "=" + r[1].text;
        SQC_FAIL("sequence properties: " + got);
    }
    CHECK(HasRow(LoadObjectDetail(*c, {s, "SQC_T_DCHILD_IX", ObjectType::Index, {}}, DetailTab::Columns, 100), {"PARENT_ID"}));

    for (const ObjectInfo& o : {parent, ObjectInfo{s, "SQC_T_DV", ObjectType::View, {}}, proc, pkg, obj,
                                ObjectInfo{s, "SQC_T_DTRG", ObjectType::Trigger, {}},
                                ObjectInfo{s, "SQC_T_DCHILD_IX", ObjectType::Index, {}},
                                ObjectInfo{s, "SQC_T_DSEQ", ObjectType::Sequence, {}}})
        EveryTabLoads(*c, o);

    for (const char* drop : {"DROP VIEW sqc_t_dv", "DROP TABLE sqc_t_dchild PURGE", "DROP TABLE sqc_t_dparent PURGE",
                             "DROP PACKAGE sqc_t_dpkg", "DROP PROCEDURE sqc_t_dproc", "DROP SEQUENCE sqc_t_dseq",
                             "DROP TYPE sqc_t_dobj FORCE"})
        DropQuietly(*c, drop);
}
// Issue #49: the debugger end to end - compile with debug, stop at a breakpoint, read a
// variable and the stack, run to the end, roll back. Needs DEBUG CONNECT SESSION, which a
// test user may well not have: that skips (naming the grant), it does not fail.
TEST(OracleDebuggerStopsAtABreakpoint) {
    const ConnectionProfile profile = OracleOrSkip();
    auto c = OpenConnection(profile);
    if (const std::string missing = OracleDebugger::MissingPrerequisites(*c); !missing.empty()) SKIP(missing);
    c->Execute("CREATE OR REPLACE PROCEDURE sqc_t_dbg(p_n IN NUMBER, p_out OUT NUMBER) AS\n"  // 1
               "  v_total NUMBER := 0;\n"                                                  // 2
               "BEGIN\n"                                                                   // 3
               "  FOR i IN 1 .. p_n LOOP\n"                                                // 4
               "    v_total := v_total + i;\n"                                             // 5
               "  END LOOP;\n"                                                             // 6
               "  p_out := v_total;\n"                                                     // 7
               "END;");
    ObjectInfo proc{c->CurrentSchema(), "SQC_T_DBG", ObjectType::Procedure, ""};
    c->Execute(debug::CompileDebugStatement(proc, false));
    {
        ExecResult r = c->Execute(debug::DebugInfoQuery(proc.schema, proc.name, "PROCEDURE"));
        Row row;
        CHECK(r.cursor && r.cursor->Fetch(row) && row[0].text == "Y");
    }
    {
        OracleDebugger d(profile);
        CHECK(d.MissingPrerequisites().empty());
        debug::ObjectBreakpoints compiled{L"", proc.schema, proc.name, ObjectType::Procedure, false, {7}};
        debug::ObjectBreakpoints missing{L"", proc.schema, "SQC_T_NOT_THERE", ObjectType::Procedure, false, {1}};
        const auto without = d.WithoutDebugInfo({compiled, missing});
        CHECK(without.size() == 1 && without[0].name == "SQC_T_NOT_THERE");
        debug::Stop s = d.Start("DECLARE o NUMBER; BEGIN sqc_t_dbg(4, o); END;");
        CHECK(!s.Ended());
        debug::Location at;
        at.owner = proc.schema;
        at.name = proc.name;
        at.type = ObjectType::Procedure;
        at.line = 7;
        CHECK(d.SetBreakpoint(at) > 0);
        s = d.Continue(debug::Step::Run);
        CHECK_EQ(s.reason, std::string("breakpoint"));
        CHECK_EQ(s.unitType, std::string("PROCEDURE"));
        CHECK(!s.body);
        CHECK_EQ(s.name, std::string("SQC_T_DBG"));
        CHECK_EQ(s.line, 7);
        CHECK_EQ(d.Value("v_total"), std::string("10"));
        CHECK_EQ(d.Value("p_n"), std::string("4"));
        CHECK(d.Value("no_such").rfind("(", 0) == 0);
        const auto stack = d.Stack();
        CHECK(stack.size() >= 2);
        CHECK(!stack.empty() && stack[0].name == "SQC_T_DBG" && stack[0].line == 7);
        s = d.Continue(debug::Step::Over);  // line 8, END
        CHECK(!s.Ended() && s.line == 8);
        s = d.Continue(debug::Step::Run);
        CHECK(s.Ended());
        CHECK(!d.TargetHasTransaction());  // it changed nothing: no Commit / Roll back to ask
        d.Finish(false);
        CHECK(d.TargetError().empty());
    }
    {
        // Stopped and abandoned: Finish aborts the run rather than waiting for it, and the call
        // in the target fails rather than finishing its work unseen.
        OracleDebugger d(profile);
        d.Start("DECLARE o NUMBER; BEGIN sqc_t_dbg(4, o); END;");
        debug::Location at{proc.schema, proc.name, ObjectType::Procedure, false, 5};
        CHECK(d.SetBreakpoint(at) > 0);
        const debug::Stop s = d.Continue(debug::Step::Run);
        CHECK(s.line == 5 && d.Value("i") == "1");
        d.Finish(false);
        CHECK(!d.Running());
    }
    {
        // Issue #77: a condition, a hit count, both, and a condition that cannot be evaluated.
        OracleDebugger d(profile);
        d.Start("DECLARE o NUMBER; BEGIN sqc_t_dbg(6, o); END;");
        const int n = d.SetBreakpoint({proc.schema, proc.name, ObjectType::Procedure, false, 5});
        CHECK(n > 0);
        std::map<int, debug::BreakpointOptions> options;
        options[n].condition = L"i = 3 OR v_total > 9";  // i = 3, then v_total 10 at i = 5
        std::map<int, int> hits;
        std::string note;
        debug::Stop s = d.ContinueWith(debug::Step::Run, options, hits, note);
        CHECK(!s.Ended() && s.line == 5 && d.Value("i") == "3" && note.empty());
        options[n] = {L"MOD(i, 2) = 0", 2};  // the second even pass after this: i = 6 (4 counts)
        hits.clear();  // the stop at i = 3 counted; new options count afresh, as the UI does
        s = d.ContinueWith(debug::Step::Run, options, hits, note);
        CHECK(!s.Ended() && d.Value("i") == "6");
        CHECK_EQ(hits[n], 2);
        d.Finish(false);
    }
    {
        OracleDebugger d(profile);
        d.Start("DECLARE o NUMBER; BEGIN sqc_t_dbg(3, o); END;");
        const int n = d.SetBreakpoint({proc.schema, proc.name, ObjectType::Procedure, false, 5});
        std::map<int, debug::BreakpointOptions> options;
        options[n].hitCount = 3;
        std::map<int, int> hits;
        std::string note;
        debug::Stop s = d.ContinueWith(debug::Step::Run, options, hits, note);
        CHECK(!s.Ended() && d.Value("i") == "3");
        s = d.ContinueWith(debug::Step::Run, options, hits, note);  // the loop is over
        CHECK(s.Ended() && note.empty());
        d.Finish(false);
    }
    {
        OracleDebugger d(profile);
        d.Start("DECLARE o NUMBER; BEGIN sqc_t_dbg(3, o); END;");
        const int n = d.SetBreakpoint({proc.schema, proc.name, ObjectType::Procedure, false, 5});
        std::map<int, debug::BreakpointOptions> options;
        options[n].condition = L"i >";  // a typo: it stops, and says why
        std::map<int, int> hits;
        std::string note;
        const debug::Stop s = d.ContinueWith(debug::Step::Run, options, hits, note);
        CHECK(!s.Ended() && s.line == 5 && d.Value("i") == "1");
        CHECK(note.find("could not be evaluated") != std::string::npos);
        d.Finish(false);
    }
    {
        // Without breakpoints the window steps into the block: it must stop on the block's own
        // lines (line 4 is the call), and stepping in reaches the procedure.
        OracleDebugger d(profile);
        d.Start("DECLARE\n  o NUMBER;\nBEGIN\n  sqc_t_dbg(2, o);\nEND;");
        debug::Stop s = d.Continue(debug::Step::Into);  // entering the block, at its line 1
        CHECK(!s.Ended() && s.owner.empty() && s.line == 1);
        // Oracle stops on BEGIN (line 3), then the call; the next step goes into the procedure.
        bool sawCall = false;
        for (int i = 0; i < 4 && !s.Ended() && s.owner.empty(); ++i) {
            s = d.Continue(debug::Step::Into);
            if (s.owner.empty() && s.line == 4) sawCall = true;
        }
        CHECK(sawCall);
        CHECK(!s.Ended() && s.name == "SQC_T_DBG");
        d.Finish(false);
    }
    {
        // A block that fails before it reaches the debugger (it does not compile) must not
        // leave Start waiting out DBMS_DEBUG's timeout.
        OracleDebugger d(profile);
        const auto started = std::chrono::steady_clock::now();
        const debug::Stop s = d.Start("BEGIN sqc_t_no_such_proc; END;");
        CHECK(s.Ended());
        CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(20));
        CHECK(d.TargetError().find("PLS-00201") != std::string::npos);
        d.Finish(false);
    }
    DropQuietly(*c, "DROP PROCEDURE sqc_t_dbg");
}

// Issue #51: the Execute dialog's block, against Oracle - its arguments read from ALL_ARGUMENTS,
// OUT values and the return value as one row, a ref cursor as a result of its own, a defaulted
// argument left out.
TEST(OracleRoutineCallRuns) {
    auto c = OpenConnection(OracleOrSkip());
    c->Execute("CREATE OR REPLACE PACKAGE sqc_t_call AS\n"
               "  FUNCTION f(p_id IN NUMBER, p_when OUT DATE, p_rows OUT SYS_REFCURSOR, p_flag OUT BOOLEAN,\n"
               "             p_name IN VARCHAR2 DEFAULT 'dflt') RETURN NUMBER;\n"
               "  PROCEDURE touch;\n"
               "END;");
    c->Execute("CREATE OR REPLACE PACKAGE BODY sqc_t_call AS\n"
               "  FUNCTION f(p_id IN NUMBER, p_when OUT DATE, p_rows OUT SYS_REFCURSOR, p_flag OUT BOOLEAN,\n"
               "             p_name IN VARCHAR2 DEFAULT 'dflt') RETURN NUMBER IS\n"
               "  BEGIN\n"
               "    p_when := DATE '2024-02-29';\n"
               "    p_flag := p_id > 1;\n"
               "    OPEN p_rows FOR SELECT p_name AS name FROM dual;\n"
               "    RETURN p_id * 2;\n"
               "  END;\n"
               "  PROCEDURE touch IS BEGIN NULL; END;\n"
               "END;");
    const ObjectInfo pkg{c->CurrentSchema(), "SQC_T_CALL", ObjectType::Package, ""};
    auto routinesOf = [&](const std::string& member) {
        std::vector<std::vector<std::string>> rows;
        ExecResult r = c->Execute(call::ArgumentsQuery(pkg, member));
        Row row;
        while (r.cursor && r.cursor->Fetch(row)) {
            std::vector<std::string> cells;
            for (const Cell& cell : row) cells.push_back(cell.null ? std::string() : cell.text);
            rows.push_back(std::move(cells));
        }
        return call::ParseArguments(pkg, rows);
    };
    // The whole package: TOUCH has no ALL_ARGUMENTS row on 18c and later, and is still listed.
    const auto all = routinesOf("");
    CHECK(all.size() == 2 && all[0].name == "F" && all[1].name == "TOUCH" && all[1].args.empty());
    const auto routines = routinesOf("F");
    CHECK_EQ(routines.size(), 1u);
    if (routines.size() != 1) return;
    const call::Routine& f = routines[0];
    CHECK(f.function && f.args.size() == 5 && f.args[4].defaulted);
    using V = call::Value;
    const std::wstring block = call::CallBlock(f, {{V::Use::Given, L"21"}, {}, {}, {}, {V::Use::Default, L""}});
    ExecResult out = c->Execute(Narrow(block));
    Row row;
    CHECK(out.cursor && out.cursor->Fetch(row));
    CHECK(row.size() == 3 && row[0].text == "42" && row[1].text.rfind("2024-02-29", 0) == 0 && row[2].text == "TRUE");
    out.cursor.reset();
    ExecResult cursor;
    CHECK(c->NextResult(cursor) && cursor.cursor && cursor.cursor->Fetch(row) && row[0].text == "dflt");
    cursor.cursor.reset();
    ExecResult none;
    CHECK(!c->NextResult(none));
    DropQuietly(*c, "DROP PACKAGE sqc_t_call");
}

// Issue #52: what the debug panel shows at a stop - locals, a caller's locals, the package's
// variables, DBMS_OUTPUT so far - and a changed value taking effect.
TEST(OracleDebuggerShowsAStop) {
    const ConnectionProfile profile = OracleOrSkip();
    auto c = OpenConnection(profile);
    if (const std::string missing = OracleDebugger::MissingPrerequisites(*c); !missing.empty()) SKIP(missing);
    c->Execute("CREATE OR REPLACE PACKAGE sqc_t_state AS\n"
               "  g_calls NUMBER := 0;\n"
               "  FUNCTION f(p_n IN NUMBER) RETURN NUMBER;\n"
               "END;");
    c->Execute("CREATE OR REPLACE PACKAGE BODY sqc_t_state AS\n"         // 1
               "  g_secret VARCHAR2(10) := 'hidden';\n"                  // 2
               "  FUNCTION f(p_n IN NUMBER) RETURN NUMBER IS\n"          // 3
               "    v_total NUMBER := 0;\n"                              // 4
               "    v_flag BOOLEAN := TRUE;\n"                           // 5
               "  BEGIN\n"                                               // 6
               "    g_calls := g_calls + 1;\n"                           // 7
               "    FOR i IN 1 .. p_n LOOP\n"                            // 8
               "      v_total := v_total + i;\n"                         // 9
               "      DBMS_OUTPUT.PUT_LINE('step ' || i);\n"             // 10
               "    END LOOP;\n"                                         // 11
               "    RETURN v_total;\n"                                   // 12
               "  END;\n"                                                // 13
               "END;");
    ObjectInfo pkg{c->CurrentSchema(), "SQC_T_STATE", ObjectType::Package, ""};
    c->Execute(debug::CompileDebugStatement(pkg, false));
    c->Execute(debug::CompileDebugStatement(pkg, true));
    {
        OracleDebugger d(profile);
        debug::Stop s = d.Start("DECLARE\n  r NUMBER;\nBEGIN\n  DBMS_OUTPUT.PUT_LINE('before');\n  r := sqc_t_state.f(3);\n"
                                "  DBMS_OUTPUT.PUT_LINE('r=' || r);\nEND;");
        debug::Location at{pkg.schema, pkg.name, ObjectType::Package, true, 12};
        CHECK(d.SetBreakpoint(at) > 0);
        s = d.Continue(debug::Step::Run);
        CHECK(s.reason == "breakpoint" && s.line == 12);
        auto find = [](const std::vector<debug::Variable>& v, const char* n) -> const debug::Variable* {
            for (const auto& x : v)
                if (x.name == n) return &x;
            return nullptr;
        };
        const auto locals = d.Locals(0);
        CHECK(find(locals, "V_TOTAL") && find(locals, "V_TOTAL")->value == "6");
        CHECK(find(locals, "P_N") && find(locals, "P_N")->value == "3");
        CHECK(!find(locals, "G_CALLS"));
        const auto caller = d.Locals(1);  // the anonymous block's r, not assigned yet
        CHECK(find(caller, "R") && find(caller, "R")->result == 32);
        const auto packages = d.Packages();
        CHECK(packages.size() == 1);
        if (packages.size() == 1) {
            CHECK(find(packages[0].values, "G_CALLS") && find(packages[0].values, "G_CALLS")->value == "1");
            CHECK(find(packages[0].values, "G_SECRET") && find(packages[0].values, "G_SECRET")->value == "hidden");
        }
        const auto watches = d.Values({"V_TOTAL", "NOT_HERE"});
        CHECK(watches.size() == 2 && watches[0].value == "6" && !watches[1].Readable());
        std::vector<std::string> out;
        try {
            out = d.Output();
        } catch (const DbError& e) {
            std::printf("    output: %s\n", e.what());
        }
        CHECK(out.size() == 4 && out[0] == "before" && out[3] == "step 3");
        CHECK_EQ(d.SetValue(0, "v_total := 100;"), 0);
        CHECK_EQ(d.Value("v_total"), std::string("100"));
        s = d.Continue(debug::Step::Run);
        std::vector<std::string> rest;
        try {
            rest = d.FinalOutput();  // at the end: the block's last line
        } catch (const DbError& e) {
            std::printf("    end output: %s\n", e.what());
        }
        CHECK(s.Ended());
        CHECK(rest.size() == 1 && !rest.empty() && rest[0] == "r=100");  // the 100 set above is what f returned
        d.Finish(false);
        CHECK(d.TargetError().empty());
    }
    DropQuietly(*c, "DROP PACKAGE sqc_t_state");
}


// Issue #78: records and collections in the Debug panel expand into fields and elements -
// declared in the unit, in its package, or in the schema, and a table's %ROWTYPE.
TEST(OracleDebuggerExpandsRecordsAndCollections) {
    const ConnectionProfile profile = OracleOrSkip();
    auto c = OpenConnection(profile);
    if (const std::string missing = OracleDebugger::MissingPrerequisites(*c); !missing.empty()) SKIP(missing);
    c->Execute("BEGIN EXECUTE IMMEDIATE 'DROP TYPE sqc_t_pts'; EXCEPTION WHEN OTHERS THEN NULL; END;");
    c->Execute("BEGIN EXECUTE IMMEDIATE 'DROP PROCEDURE sqc_t_rec'; EXCEPTION WHEN OTHERS THEN NULL; END;");  // an older test's
    c->Execute("CREATE OR REPLACE TYPE sqc_t_pt AS OBJECT (px NUMBER, py NUMBER)");
    c->Execute("CREATE OR REPLACE TYPE sqc_t_pts AS TABLE OF sqc_t_pt");
    c->Execute("CREATE OR REPLACE PACKAGE sqc_t_recs AS\n"
               "  TYPE t_prec IS RECORD (x NUMBER, y VARCHAR2(5) := 'd');\n"
               "  TYPE t_plist IS TABLE OF t_prec INDEX BY PLS_INTEGER;\n"
               "  PROCEDURE p;\n"
               "END;");
    c->Execute("CREATE OR REPLACE PACKAGE BODY sqc_t_recs AS\n"                       // 1
               "  PROCEDURE p IS\n"                                                   // 2
               "    TYPE t_rec IS RECORD (a NUMBER, b VARCHAR2(10));\n"               // 3
               "    TYPE t_tab IS TABLE OF NUMBER INDEX BY PLS_INTEGER;\n"            // 4
               "    TYPE t_nt IS TABLE OF VARCHAR2(10);\n"                            // 5
               "    TYPE t_skeys IS TABLE OF NUMBER INDEX BY VARCHAR2(10);\n"         // 6
               "    r t_rec;\n    t t_tab;\n    n t_nt := t_nt('x', 'y');\n"          // 7-9
               "    e user_objects%ROWTYPE;\n    sk t_skeys;\n    z t_nt;\n"          // 10-12
               "    pr t_prec;\n    pl sqc_t_recs.t_plist;\n"                         // 13-14
               "    ob sqc_t_pt := sqc_t_pt(1, 2);\n    obs sqc_t_pts := sqc_t_pts(sqc_t_pt(3, 4));\n"  // 15-16
               "  BEGIN\n"                                                            // 17
               "    r.a := 1; r.b := 'bee'; t(1) := 10; t(5) := 50; sk('k') := 1;\n"  // 18
               "    SELECT * INTO e FROM user_objects WHERE ROWNUM = 1;\n"            // 19
               "    pr.x := 2; pl(7).x := 3;\n"                                       // 20
               "    NULL;\n"                                                          // 21
               "  END;\n"
               "END;");
    for (bool body : {false, true}) {
        ObjectInfo pkg{c->CurrentSchema(), "SQC_T_RECS", ObjectType::Package, ""};
        c->Execute(debug::CompileDebugStatement(pkg, body));
    }
    {
        OracleDebugger d(profile);
        d.Start("BEGIN sqc_t_recs.p; END;");
        CHECK(d.SetBreakpoint({c->CurrentSchema(), "SQC_T_RECS", ObjectType::Package, true, 21}) > 0);
        const debug::Stop s = d.Continue(debug::Step::Run);
        CHECK(!s.Ended() && s.line == 21);
        using K = debug::Variable::Kind;
        auto find = [](const std::vector<debug::Variable>& vs, const std::string& name) -> const debug::Variable* {
            for (const auto& v : vs)
                if (v.name == name) return &v;
            return nullptr;
        };
        auto is = [&](const std::vector<debug::Variable>& vs, const std::string& name, K kind, const std::string& value) {
            const debug::Variable* v = find(vs, name);
            if (!v) fprintf(stderr, "      missing %s\n", name.c_str());
            else if (v->kind != kind || v->Shown() != value)
                fprintf(stderr, "      %s: kind %d [%s]\n", name.c_str(), static_cast<int>(v->kind), v->Shown().c_str());
            return v && v->kind == kind && v->Shown() == value;
        };
        const auto plain = d.Locals(0);
        CHECK(is(plain, "R", K::Record, "record, 2 fields"));
        CHECK(is(plain, "T", K::Collection, "2 elements"));
        CHECK(is(plain, "N", K::Collection, "2 elements"));
        CHECK(find(plain, "E") && find(plain, "E")->kind == K::Record);
        CHECK(find(plain, "SK") && find(plain, "SK")->Shown().find("string keys") == 0);
        CHECK(is(plain, "Z", K::Collection, "(NULL)"));
        CHECK(is(plain, "PR", K::Record, "record, 2 fields"));
        CHECK(is(plain, "PL", K::Collection, "1 element"));
        CHECK(find(plain, "OB") && find(plain, "OB")->kind == K::Record);
        CHECK(is(plain, "OBS", K::Collection, "1 element"));
        CHECK(!find(plain, "R.A"));

        const auto open = d.Locals(0, {"R", "T", "N", "E", "PR", "PL", "PL(7)", "OB", "OBS", "OBS(1)"});
        CHECK(is(open, "R.A", K::Scalar, "1") && find(open, "R.A")->depth == 1);
        CHECK(is(open, "R.B", K::Scalar, "bee"));
        CHECK(is(open, "T(1)", K::Scalar, "10") && is(open, "T(5)", K::Scalar, "50"));
        CHECK(is(open, "N(1)", K::Scalar, "x") && is(open, "N(2)", K::Scalar, "y"));
        CHECK(find(open, "E.OBJECT_NAME") && find(open, "E.OBJECT_NAME")->Readable());
        CHECK(is(open, "PR.X", K::Scalar, "2") && is(open, "PR.Y", K::Scalar, "d"));
        CHECK(is(open, "PL(7)", K::Record, "record, 2 fields"));
        CHECK(is(open, "PL(7).X", K::Scalar, "3") && find(open, "PL(7).X")->depth == 2);
        CHECK(is(open, "OB.PX", K::Scalar, "1") && is(open, "OB.PY", K::Scalar, "2"));
        CHECK(is(open, "OBS(1).PY", K::Scalar, "4"));
        // In order: each field right after its record.
        size_t at = 0;
        while (at < open.size() && open[at].name != "R") ++at;
        CHECK(at + 2 < open.size() && open[at + 1].name == "R.A" && open[at + 2].name == "R.B");
        d.Finish(false);
    }
    c->Execute("DROP PACKAGE sqc_t_recs");
    c->Execute("DROP TYPE sqc_t_pts");
    c->Execute("DROP TYPE sqc_t_pt");
}

// Issue #98: the app's half - only switched-on connections, capped access, read only - and the
// whole path, helper to pipe to app, on a pipe of the test's own.
TEST(McpHostServesOnlySwitchedOnConnections) {
    TempFile db(L"mcp.db");
    {
        auto c = OpenConnection(SqliteProfile(db.path));
        c->Execute("CREATE TABLE fruit (id INTEGER PRIMARY KEY, name TEXT)");
        c->Execute("INSERT INTO fruit (name) VALUES ('apple'), ('pear')");
    }
    ConnectionProfile on = SqliteProfile(db.path);
    on.id = L"{on}";
    on.name = L"Fruit";
    on.mcp = true;
    on.assistantAccess = static_cast<int>(assistant::Access::Full);  // capped to Schema and data
    ConnectionProfile off = on;
    off.id = L"{off}";
    off.name = L"Hidden";
    off.mcp = false;
    std::vector<McpCallRecord> records;
    std::mutex m;
    McpHost host([&] { return std::vector<ConnectionProfile>{on, off}; },
                 [&](const McpCallRecord& r) {
                     std::lock_guard lock(m);
                     records.push_back(r);
                 });
    auto ask = [&](const std::string& request) { return json::Parse(host.Answer(request)); };
    const json::Value list = ask(R"({"op":"connections"})").Get("connections");
    CHECK(list.Size() == 1);
    CHECK(list.At(0).Get("name").AsString() == "Fruit");
    CHECK(list.At(0).Get("access").AsInt() == static_cast<int>(assistant::Access::SchemaAndData));
    CHECK(ask(R"({"op":"call","connection":"Hidden","tool":"list_schemas","input":{}})").Get("error").AsBool());
    // Checked here whatever the helper says: a write, an unknown tool, a write tool.
    CHECK(ask(R"({"op":"call","connection":"Fruit","tool":"run_read_only_query","input":{"sql":"DELETE FROM fruit"}})").Get("error").AsBool());
    CHECK(ask(R"({"op":"call","connection":"Fruit","tool":"run_statement","input":{"sql":"DELETE FROM fruit"}})").Get("error").AsBool());
    const json::Value rows = ask(R"({"op":"call","connection":"Fruit","tool":"run_read_only_query","input":{"sql":"SELECT name FROM fruit ORDER BY name"}})");
    CHECK(!rows.Get("error").AsBool());
    CHECK(rows.Get("text").AsString().find("pear") != std::string::npos);

    // End to end through a pipe, as the helper does it.
    const std::wstring pipe = McpPipeName() + L"-test-" + std::to_wstring(GetCurrentProcessId());
    host.Start(pipe);
    McpPipeBackend backend(pipe);
    std::string reply;
    for (int i = 0; i < 50; ++i) {  // the server thread may not have made the pipe yet
        reply = mcp::Handle(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"run_read_only_query","arguments":{"connection":"Fruit","sql":"SELECT COUNT(*) AS n FROM fruit"}}})", &backend);
        if (reply.find("isn't running") == std::string::npos) break;
        Sleep(50);
    }
    const json::Value result = json::Parse(reply).Get("result");
    CHECK(!result.Get("isError").AsBool());
    CHECK(result.Get("content").At(0).Get("text").AsString().find('2') != std::string::npos);
    host.Stop();
    McpPipeBackend gone(pipe);
    CHECK(json::Parse(mcp::Handle(R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"list_connections","arguments":{}}})", &gone))
              .Get("result").Get("content").At(0).Get("text").AsString().find("isn't running") != std::string::npos);
    std::lock_guard lock(m);
    // The two refusals on Fruit, the query and the piped one; not the call to Hidden, which
    // names no connection an agent may see.
    CHECK(records.size() == 4);
    CHECK(!records[0].ok && !records[1].ok);
    CHECK(records.back().ok);
    CHECK(records.back().connection == L"Fruit");
}

// Issue #94: SSH settings are kept with the instance, the secret under DPAPI, never as text.
TEST(InstanceSshSettingsRoundTripEncrypted) {
    const std::wstring root = L"Software\\HarborfellSQL-Tests\\ssh-" + std::to_wstring(GetCurrentProcessId());
    {
        ProfileStore store(root);
        InstanceProfile i;
        i.engine = EngineKind::Oracle;
        i.host = L"127.0.0.1";
        i.port = 1521;
        i.service = L"orcl";
        i.ssh.host = L"bastion.example";
        i.ssh.port = 2222;
        i.ssh.user = L"ops";
        i.ssh.auth = SshAuth::Password;
        i.ssh.secret = L"s3cr\u00E9t";
        store.SaveInstance(i);
        const auto back = store.LoadInstances();
        CHECK(back.size() == 1);
        CHECK(back[0].ssh == i.ssh);
        HKEY key = nullptr;
        CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, (root + L"\\Instances\\" + i.id).c_str(), 0, KEY_READ, &key) == ERROR_SUCCESS);
        DWORD type = 0, size = 0;
        CHECK(RegQueryValueExW(key, L"SshSecret", nullptr, &type, nullptr, &size) == ERROR_SUCCESS);
        CHECK(type == REG_BINARY);
        RegCloseKey(key);
        // Switched to the agent: the stored password goes.
        i.ssh.auth = SshAuth::Agent;
        store.SaveInstance(i);
        CHECK(store.LoadInstances()[0].ssh.secret.empty());
        i.ssh = {};
        store.SaveInstance(i);
        CHECK(!store.LoadInstances()[0].ssh.On());
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
}

// Issue #94, against a real SSH server. Needs SQC_TEST_SSH=user:password@host:port, an SSH login
// that may forward ports, and SQC_TEST_ORACLE for the database, whose host the SSH server must
// reach as SQC_TEST_SSH_DBHOST (default 127.0.0.1: the database on the SSH server itself).
// Unset, it skips. Signs in to SSH once with a wrong password on purpose, and to the database
// as a user that doesn't exist - never a real account's password wrong.
TEST(SshTunnelReachesTheDatabaseAndSaysWhichLegFailed) {
    wchar_t buf[512];
    const DWORD n = GetEnvironmentVariableW(L"SQC_TEST_SSH", buf, 512);
    if (n == 0 || n >= 512) SKIP("SQC_TEST_SSH not set (user:password@host:port)");
    if (SshExePath().empty()) SKIP("OpenSSH Client not installed");
    const std::wstring spec(buf, n);
    const size_t at = spec.rfind(L'@'), colon = spec.find(L':');
    if (at == std::wstring::npos || colon == std::wstring::npos || colon > at) SKIP("SQC_TEST_SSH is not user:password@host:port");
    ConnectionProfile p = OracleOrSkip();
    p.ssh.user = spec.substr(0, colon);
    p.ssh.secret = spec.substr(colon + 1, at - colon - 1);
    p.ssh.auth = SshAuth::Password;
    std::wstring host = spec.substr(at + 1);
    if (const size_t pc = host.rfind(L':'); pc != std::wstring::npos) {
        p.ssh.port = _wtoi(host.c_str() + pc + 1);
        host.resize(pc);
    }
    p.ssh.host = host;
    wchar_t db[256];
    const DWORD dn = GetEnvironmentVariableW(L"SQC_TEST_SSH_DBHOST", db, 256);
    p.host = dn && dn < 256 ? std::wstring(db, dn) : L"127.0.0.1";

    {
        auto a = OpenConnection(p);
        auto b = OpenConnection(p);
        CHECK(a->keepAlive && a->keepAlive == b->keepAlive);  // one tunnel for both
        auto r = a->Execute("SELECT 'through ssh' AS x FROM dual");
        Row row;
        CHECK(r.cursor && r.cursor->Fetch(row));
        CHECK(row[0].text == "through ssh");
    }
    const TestResult ok = TestConnection(p);
    CHECK(ok.ok);

    ConnectionProfile noUser = p;
    noUser.user = L"SQC_NO_SUCH_USER";
    const TestResult dbLeg = TestConnection(noUser);
    CHECK(!dbLeg.ok);
    CHECK(dbLeg.message.rfind(L"SSH tunnel open; the database said:", 0) == 0);

    ConnectionProfile wrong = p;
    wrong.ssh.secret = L"not-the-password";
    const TestResult sshLeg = TestConnection(wrong);
    CHECK(!sshLeg.ok);
    CHECK(sshLeg.message.rfind(L"SSH to ", 0) == 0);
}

// Issue #140: finding and reading tnsnames.ora. A temporary TNS_ADMIN, so neither this
// machine's own Oracle configuration nor any real alias is read; no server is needed.
TEST(TnsNamesAreFoundThroughTnsAdmin) {
    const std::wstring folder = TempPath(L"tns");
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder + L"\\shared");
    {
        std::ofstream f(folder + L"\\tnsnames.ora", std::ios::binary);
        f << "# written by the tests\nSQCTEST.WORLD =\n  (DESCRIPTION =\n    (ADDRESS = (PROTOCOL = TCP)(HOST = dbserver)(PORT = 1522))\n"
             "    (CONNECT_DATA = (SERVICE_NAME = orclpdb1)))\nIFILE = shared\\more.ora\nIFILE = missing.ora\n";
        // An include that includes its includer: read once, not forever. With a forward slash: the
    // public check takes a doubled backslash before a name for a network share.
        std::ofstream more(folder + L"\\shared\\more.ora", std::ios::binary);
        more << "SQCMORE = (DESCRIPTION = (ADDRESS = (HOST = elsewhere)) (CONNECT_DATA = (SID = X)))\nIFILE = ../tnsnames.ora\n";
    }
    wchar_t old[4096];
    const DWORD oldN = GetEnvironmentVariableW(L"TNS_ADMIN", old, 4096);
    SetEnvironmentVariableW(L"TNS_ADMIN", folder.c_str());
    struct Restore {
        const wchar_t* value;
        ~Restore() { SetEnvironmentVariableW(L"TNS_ADMIN", value); }
    } restore{oldN > 0 && oldN < 4096 ? old : nullptr};

    const TnsNames tns = LoadTnsNames();
    CHECK(tns.file == folder + L"\\tnsnames.ora");
    CHECK(!tns.looked.empty() && tns.looked[0] == folder);
    CHECK_EQ(tns.entries.size(), 2u);
    CHECK(tns.problems.size() == 1 && tns.problems[0].find(L"missing.ora: couldn't be read") != std::wstring::npos);
    const tns::Entry* e = tns::Find(tns.entries, L"sqctest");  // the .WORLD domain, as a bare name
    CHECK(e && e->host == L"dbserver" && e->port == 1522 && e->service == L"orclpdb1");
    const tns::Entry* m = tns::Find(tns.entries, L"SQCMORE");
    CHECK(m && m->host == L"elsewhere" && m->port == 1521 && m->sid == L"X");
    std::filesystem::remove_all(folder, ec);
}

// Issue #140: connecting through an alias. The Oracle client reads TNS_ADMIN from the environment
// the process started with - setting it from inside the test was ORA-12154 even before the first
// connect, while SQL*Plus with the same file in TNS_ADMIN connected - so the runner sets it:
// SQC_TEST_TNS_ALIAS names an alias for the SQC_TEST_ORACLE database in the tnsnames.ora that
// TNS_ADMIN points at. Unset, it skips.
TEST(OracleConnectsThroughATnsAlias) {
    wchar_t buf[256];
    const DWORD n = GetEnvironmentVariableW(L"SQC_TEST_TNS_ALIAS", buf, 256);
    if (n == 0 || n >= 256) SKIP("SQC_TEST_TNS_ALIAS not set (an alias for the SQC_TEST_ORACLE database, with TNS_ADMIN)");
    ConnectionProfile alias = OracleOrSkip();
    alias.host.clear();
    alias.service.assign(buf, n);
    const TestResult t = TestConnection(alias);
    if (!t.ok) std::printf("    %s\n", Narrow(t.message).c_str());
    CHECK(t.ok);
    CHECK(alias.Describe() == alias.user + L"@" + alias.service);
}
// --- SQL Server engine (issue #115) ------------------------------------------------------------
// Needs SQC_TEST_MSSQL=user/password@host:port/database, a throwaway database the login owns:
// these tests create and drop sqc_t_* objects in its dbo schema. Unset or unreachable, they
// skip (house rule). Needs the ODBC Driver for SQL Server, which the connect itself checks.

namespace {

ConnectionProfile SqlServerOrSkip() {
    wchar_t buf[512];
    const DWORD n = GetEnvironmentVariableW(L"SQC_TEST_MSSQL", buf, 512);
    if (n == 0 || n >= 512) SKIP("SQC_TEST_MSSQL not set (user/password@host:port/database)");
    const std::wstring spec(buf, n);
    const size_t slash = spec.find(L'/');
    const size_t at = slash == std::wstring::npos ? std::wstring::npos : spec.find(L'@', slash);
    if (at == std::wstring::npos) SKIP("SQC_TEST_MSSQL is not user/password@host:port/database");
    ConnectionProfile p;
    p.engine = EngineKind::SqlServer;
    p.ssl = SslMode::Preferred;
    p.user = spec.substr(0, slash);
    p.password = spec.substr(slash + 1, at - slash - 1);
    std::wstring target = spec.substr(at + 1);
    if (const size_t db = target.find(L'/'); db != std::wstring::npos) {
        p.schema = target.substr(db + 1);
        target.resize(db);
    }
    const size_t colon = target.find(L':');
    p.port = colon == std::wstring::npos ? 1433 : _wtoi(target.c_str() + colon + 1);
    p.host = target.substr(0, colon);
    const TestResult t = TestConnection(p);
    if (!t.ok) SKIP("SQL Server unreachable: " + Narrow(t.message));
    return p;
}

std::string FirstCell(Connection& c, const std::string& sql) {
    ExecResult r = c.Execute(sql);
    Row row;
    if (!r.cursor || !r.cursor->Fetch(row) || row.empty()) return "(no row)";
    return row[0].null ? "NULL" : row[0].text;
}

}  // namespace

TEST(SqlServerConnectsAndFormatsValues) {
    auto c = OpenConnection(SqlServerOrSkip());
    CHECK(c->ServerVersion().rfind("SQL Server ", 0) == 0);
    auto r = c->Execute("SELECT 1 AS one, N'caf\xC3\xA9' AS word, NULL AS nothing, CAST(2.5 AS decimal(5,1)) AS amount,"
                        " CAST('2024-02-29' AS date) AS d, CAST(12345678901234567890123 AS decimal(38,0)) AS big,"
                        " 0x0AFF AS bin, CAST(REPLICATE(CAST(0xAB AS varbinary(max)), 100) AS varbinary(max)) AS blob");
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "1");
    CHECK(row[1].text == "caf\xC3\xA9");  // N'...' and UTF-16 all the way
    CHECK(row[2].null);
    CHECK(row[3].text == "2.5");
    CHECK(row[4].text == "2024-02-29");
    CHECK(row[5].text == "12345678901234567890123");  // exact: never through a double
    CHECK(row[6].binary && row[6].text == "0x0AFF" && row[6].size == 2 && !row[6].truncated);
    CHECK(row[7].binary && row[7].size == 100 && row[7].truncated);  // a preview of the first 64 bytes
    CHECK_EQ(row[7].text.size(), 2u + 128u);
    CHECK(r.cursor->Columns()[0].numeric && !r.cursor->Columns()[1].numeric);
    CHECK(r.cursor->Columns()[1].name == "word");
    CHECK(!r.cursor->Fetch(row));
}

TEST(SqlServerRunsBatchesTransactionsBindsAndPrint) {
    auto c = OpenConnection(SqlServerOrSkip());
    c->Execute("DROP TABLE IF EXISTS dbo.sqc_t_items");
    c->Execute("CREATE TABLE dbo.sqc_t_items (id int NOT NULL CONSTRAINT pk_sqc_t_items PRIMARY KEY,"
               " name nvarchar(40) NULL DEFAULT (N'none'), qty decimal(9,2) NULL, notes nvarchar(max) NULL)");
    CHECK_EQ(c->Execute("INSERT INTO dbo.sqc_t_items (id, name) VALUES (1, N'one')").affectedRows, 1);

    // A batch answers once per statement: the row count, then the result set.
    ExecResult r = c->Execute("INSERT INTO dbo.sqc_t_items (id) VALUES (2); SELECT COUNT(*) FROM dbo.sqc_t_items");
    CHECK_EQ(r.affectedRows, 1);
    CHECK(c->NextResult(r));
    Row row;
    CHECK(r.cursor && r.cursor->Fetch(row) && row[0].text == "2");
    r.cursor.reset();
    CHECK(!c->NextResult(r));

    // PRINT is the server output.
    c->Execute("PRINT 'hello from T-SQL'");
    bool more = true;
    const auto out = c->TakeServerOutput(more);
    CHECK(out.size() == 1 && out[0] == "hello from T-SQL" && !more);

    // Autocommit off: pending until rolled back.
    c->SetAutocommit(false);
    c->Execute("INSERT INTO dbo.sqc_t_items (id) VALUES (3)");
    CHECK(c->InTransaction());
    c->Rollback();
    CHECK(!c->InTransaction());
    c->SetAutocommit(true);
    CHECK(FirstCell(*c, "SELECT COUNT(*) FROM dbo.sqc_t_items") == "2");
    // A BEGIN TRANSACTION typed with autocommit on is still ended by Rollback.
    c->Execute("BEGIN TRANSACTION");
    c->Execute("DELETE FROM dbo.sqc_t_items");
    CHECK(c->InTransaction());
    c->Rollback();
    CHECK(FirstCell(*c, "SELECT COUNT(*) FROM dbo.sqc_t_items") == "2");

    // Binds by position, typed: a number adds.
    std::vector<BindValue> binds(2);
    binds[0].type = BindValue::Type::Number;
    binds[0].text = "41.5";
    binds[1].text = "caf\xC3\xA9";
    r = c->Execute("SELECT ? + 1, ?", binds);
    CHECK(r.cursor && r.cursor->Fetch(row));
    CHECK(row[0].text == "42.5");
    CHECK(row[1].text == "caf\xC3\xA9");
    r.cursor.reset();

    // Errors read as SQL Server's message, without the driver's [Microsoft][ODBC...] prefixes.
    bool threw = false;
    try {
        c->Execute("SELECT * FROM dbo.sqc_t_no_such_table");
    } catch (const DbError& e) {
        threw = true;
        CHECK(std::string(e.what()).find("Invalid object name") != std::string::npos);
        CHECK(std::string(e.what()).find("[Microsoft]") == std::string::npos);
        CHECK_EQ(e.code, 208);
    }
    CHECK(threw);

    // Catalog.
    const auto schemas = c->Schemas();
    CHECK(std::find(schemas.begin(), schemas.end(), "dbo") != schemas.end());
    CHECK(std::find(schemas.begin(), schemas.end(), "db_owner") == schemas.end());
    CHECK(c->CurrentSchema() == "dbo");
    bool listed = false;
    for (const auto& o : c->Objects("dbo")) listed = listed || (o.name == "sqc_t_items" && o.type == ObjectType::Table);
    CHECK(listed);
    const auto cols = c->TableColumns("dbo", "sqc_t_items");
    CHECK_EQ(cols.size(), 4u);
    CHECK(cols[0].name == "id" && cols[0].key == "PRI" && !cols[0].nullable && cols[0].type == "int");
    CHECK(cols[1].type == "nvarchar(40)" && cols[1].defaultValue == "N'none'");
    CHECK(cols[2].type == "decimal(9,2)" && cols[3].type == "nvarchar(max)");
    const auto idx = c->TableIndexes("dbo", "sqc_t_items");
    CHECK(idx.size() == 1 && idx[0].primary && idx[0].columns == "[id]");
    const std::string ddl = c->Ddl({"dbo", "sqc_t_items", ObjectType::Table, {}});
    CHECK(ddl.find("CREATE TABLE [dbo].[sqc_t_items]") == 0);
    CHECK(ddl.find("CONSTRAINT [pk_sqc_t_items] PRIMARY KEY CLUSTERED ([id])") != std::string::npos);
    CHECK(ddl.find("[name] nvarchar(40) NULL DEFAULT N'none'") != std::string::npos);
    bool found = false;
    for (const auto& o : c->Search("sqc_t_ite", 20)) found = found || o.name == "sqc_t_items";
    CHECK(found);
    c->Execute("DROP TABLE dbo.sqc_t_items");
}

TEST(SqlServerKeepsCodeAndStopsWhenAsked) {
    auto c = OpenConnection(SqlServerOrSkip());
    c->Execute("DROP PROCEDURE IF EXISTS dbo.sqc_t_proc");
    // A batch the splitter sends whole (up to GO): the procedure's ";" are its own.
    const std::wstring script = L"CREATE PROCEDURE dbo.sqc_t_proc AS\nBEGIN\n  SET NOCOUNT ON;\n  SELECT 1 AS a;\nEND\nGO\n";
    const auto parts = SplitStatements(script, Dialect::SqlServer);
    CHECK_EQ(parts.size(), 1u);
    c->Execute(Narrow(script.substr(parts[0].begin, parts[0].end - parts[0].begin)));
    const std::string source = c->Source({"dbo", "sqc_t_proc", ObjectType::Procedure, {}}, false);
    CHECK(source.rfind("CREATE PROCEDURE dbo.sqc_t_proc", 0) == 0);
    CHECK(FirstCell(*c, "EXEC dbo.sqc_t_proc") == "1");
    c->Execute("DROP PROCEDURE dbo.sqc_t_proc");

    // Cancel from another thread stops a running statement.
    const auto start = std::chrono::steady_clock::now();
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
        c->Cancel();
    });
    bool threw = false;
    try {
        c->Execute("WAITFOR DELAY '00:00:20'");
    } catch (const DbError&) {
        threw = true;
    }
    canceller.join();
    CHECK(threw);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));

    // A big result abandoned at the fetch limit: the connection is usable straight away.
    ExecResult r = c->Execute("SELECT TOP (200000) a.object_id FROM sys.all_objects a CROSS JOIN sys.all_objects b");
    Row row;
    for (int i = 0; i < 10; ++i) CHECK(r.cursor->Fetch(row));
    r.cursor->Abandon();
    r.cursor.reset();
    CHECK(!c->NextResult(r));
    CHECK(FirstCell(*c, "SELECT 7") == "7");
}


// The assistant's read-only queries on SQL Server, which has no read-only transaction: the Core
// check refuses what isn't a read, and what it lets through runs in a transaction that is always
// rolled back - T-SQL's SELECT ... INTO, which makes a table, is the case that matters.
TEST(SqlServerAssistantQueriesAreReadOnly) {
    auto c = OpenConnection(SqlServerOrSkip());
    c->Execute("DROP TABLE IF EXISTS dbo.sqc_t_ro; DROP TABLE IF EXISTS dbo.sqc_t_ro_copy");
    c->Execute("CREATE TABLE dbo.sqc_t_ro (n int)");
    c->Execute("INSERT INTO dbo.sqc_t_ro VALUES (1), (2), (3)");
    const auto data = assistant::Access::SchemaAndData;

    ToolOutcome r = RunAssistantTool(*c, Call("run_read_only_query", R"({"sql":"SELECT n FROM dbo.sqc_t_ro ORDER BY n"})"), data,
                                     Dialect::SqlServer);
    CHECK(!r.error);
    CHECK(r.content.find("\n3\n") != std::string::npos || r.content.find("\n3") != std::string::npos);
    for (const char* sql : {"DELETE FROM dbo.sqc_t_ro", "SELECT 1; DELETE FROM dbo.sqc_t_ro", "DROP TABLE dbo.sqc_t_ro",
                            "SELECT n INTO dbo.sqc_t_ro_copy FROM dbo.sqc_t_ro", "EXEC('DELETE FROM dbo.sqc_t_ro')",
                            "UPDATE dbo.sqc_t_ro SET n = 0", "TRUNCATE TABLE dbo.sqc_t_ro"}) {
        r = RunAssistantTool(*c, Call("run_read_only_query", std::string(R"({"sql":)") + json::Quote(sql) + "}"), data,
                             Dialect::SqlServer);
        CHECK(r.error);
    }
    CHECK(FirstCell(*c, "SELECT COUNT(*) FROM dbo.sqc_t_ro WHERE n > 0") == "3");
    CHECK(FirstCell(*c, "SELECT CASE WHEN OBJECT_ID(N'dbo.sqc_t_ro_copy') IS NULL THEN 'gone' ELSE 'there' END") == "gone");
    // Autocommit is back as it was, and nothing is left open: the user's own writes still stick.
    CHECK(c->Autocommit());
    CHECK(!c->InTransaction());
    c->Execute("INSERT INTO dbo.sqc_t_ro VALUES (4)");
    auto other = OpenConnection(SqlServerOrSkip());
    CHECK(FirstCell(*other, "SELECT COUNT(*) FROM dbo.sqc_t_ro") == "4");
    c->Execute("DROP TABLE dbo.sqc_t_ro");
}

// Issue #117: the database a SQL Server session is in, the ones it can open, and moving both of
// its connections - by the picker (UseDatabase) and by a USE run in the editor.
TEST(SqlServerSessionsShowAndSwitchTheirDatabase) {
    const ConnectionProfile profile = SqlServerOrSkip();
    auto c = OpenConnection(profile);
    CHECK(c->CurrentDatabase() == Narrow(profile.schema));
    const auto names = c->Databases();
    CHECK(std::find(names.begin(), names.end(), "master") != names.end());
    CHECK(std::find(names.begin(), names.end(), Narrow(profile.schema)) != names.end());
    c->UseDatabase("master");
    CHECK(c->CurrentDatabase() == "master");
    c->UseDatabase(Narrow(profile.schema));

    SessionProbe probe(profile);
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    CHECK(probe.Last(SessionEvent::Type::Connected)->database == Narrow(profile.schema));
    probe.session.UseDatabase("master");
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Databases); }));
    CHECK(probe.Last(SessionEvent::Type::Databases)->database == "master");
    CHECK(!probe.Last(SessionEvent::Type::Databases)->names.empty());
    probe.session.Run({"SELECT DB_NAME()"}, {});  // the query connection moved too
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    CHECK(probe.Last(SessionEvent::Type::RunFinished)->database == "master");
    probe.events.clear();
    probe.session.Run({"USE " + Narrow(profile.schema)}, {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    CHECK(probe.Last(SessionEvent::Type::RunFinished)->database == Narrow(profile.schema));
}

// Issue #121: an actual plan through the session as the editor runs it - a small fetch limit,
// read past it (drainPastLimit), so the profile after the last row still arrives, and counts
// every row rather than the ones kept.
TEST(SqlServerPlanWithStatistics) {
    const ConnectionProfile profile = SqlServerOrSkip();
    SessionProbe probe(profile);
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    const plan::Server s = plan::ParseServer(Dialect::SqlServer, probe.Last(SessionEvent::Type::Connected)->message);
    const std::wstring sql = L"SELECT TOP (2000) a.object_id, b.name FROM sys.all_objects a CROSS JOIN sys.all_objects b";
    for (bool actual : {false, true}) {
        probe.events.clear();
        const plan::Request request = plan::Statements(sql, s, actual, 1);
        CHECK(request.error.empty());
        std::vector<std::string> statements;
        for (const auto& st : request.statements) statements.push_back(Narrow(st));
        RunOptions options;
        options.fetchLimit = 5;
        options.drainPastLimit = actual;
        options.stopOnError = false;
        probe.session.Run(statements, options);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }, 60));
        // Each result set's rows, the plan's the one with NodeId.
        std::vector<ResultData> results;
        for (const auto& ev : probe.events) {
            if (ev.type == SessionEvent::Type::ResultStarted) results.push_back({ev.columns, {}});
            else if (ev.type == SessionEvent::Type::Rows && !results.empty())
                results.back().rows.insert(results.back().rows.end(), ev.rows.begin(), ev.rows.end());
        }
        const ResultData* planRows = nullptr;
        for (const auto& r : results)
            for (const auto& col : r.columns)
                if (col.name == "NodeId") planRows = &r;
        CHECK(planRows != nullptr);
        if (!planRows) continue;
        const plan::Plan p = plan::Parse(*planRows, Dialect::SqlServer);
        CHECK(p.nodes.size() >= 3 && p.actual == actual && p.costs);
        if (actual) {
            CHECK(results.size() == 2 && results[0].rows.size() == 5);  // the query's rows, as many as kept
            CHECK(p.nodes[0].actualRows == 2000);                       // but all of them counted
            for (const auto& n : p.nodes)
                std::printf("  %*s%s %s rows=%g actual=%g starts=%g\n", n.depth * 2, "", n.operation.c_str(), n.object.c_str(), n.rows, n.actualRows, n.starts);
        }
    }
    // The connection is not left profiling: a plain query answers with its rows alone.
    probe.events.clear();
    probe.session.Run({"SELECT 1 AS one"}, {});
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    CHECK(probe.Count(SessionEvent::Type::ResultStarted) == 1);
}

// Issue #122: the Execute dialog's batch against SQL Server - a procedure's own result first,
// then its return code and OUTPUT value; a default left out; a table-valued parameter passed
// empty; a scalar function with DEFAULT, and a table-valued one.
TEST(SqlServerRoutineCallRuns) {
    auto c = OpenConnection(SqlServerOrSkip());
    auto clean = [&] {
        for (const char* s : {"DROP PROCEDURE IF EXISTS sqc_call.p", "DROP FUNCTION IF EXISTS sqc_call.f", "DROP FUNCTION IF EXISTS sqc_call.t",
                              "DROP TYPE IF EXISTS sqc_call.ids", "DROP SCHEMA IF EXISTS sqc_call"})
            DropQuietly(*c, s);
    };
    clean();
    c->Execute("CREATE SCHEMA sqc_call");
    c->Execute("CREATE TYPE sqc_call.ids AS TABLE (id int)");
    c->Execute("CREATE PROCEDURE sqc_call.p\n  @id int,\n  @name nvarchar(20) = N'dflt',\n  @rows sqc_call.ids READONLY,\n"
               "  @doubled int OUTPUT\nAS\nBEGIN\n  SET NOCOUNT ON;\n  SELECT @name AS name, (SELECT COUNT(*) FROM @rows) AS n;\n"
               "  SET @doubled = @id * 2;\n  RETURN 5;\nEND");
    c->Execute("CREATE FUNCTION sqc_call.f(@a int, @b int = 10) RETURNS int AS BEGIN RETURN @a + @b; END");
    c->Execute("CREATE FUNCTION sqc_call.t(@n int) RETURNS TABLE AS RETURN SELECT TOP (@n) object_id FROM sys.all_objects");
    auto routine = [&](const char* name, ObjectType type) {
        const ObjectInfo o{"sqc_call", name, type, ""};
        std::vector<std::vector<std::string>> rows;
        ExecResult r = c->Execute(call::ArgumentsQuery(o, "", Dialect::SqlServer));
        Row row;
        while (r.cursor && r.cursor->Fetch(row)) {
            std::vector<std::string> cells;
            for (const Cell& cell : row) cells.push_back(cell.null ? std::string() : cell.text);
            rows.push_back(std::move(cells));
        }
        const auto all = call::ParseArguments(o, rows, Dialect::SqlServer);
        CHECK_EQ(all.size(), 1u);
        return all.empty() ? call::Routine{} : all[0];
    };
    using V = call::Value;
    auto rowsOf = [&](const std::wstring& block) {  // every result set's rows, in order
        std::vector<std::vector<Row>> sets;
        ExecResult r = c->Execute(Narrow(block));
        do {
            std::vector<Row> rows;
            Row row;
            while (r.cursor && r.cursor->Fetch(row)) rows.push_back(row);
            if (r.cursor) sets.push_back(std::move(rows));
            r = {};
        } while (c->NextResult(r));
        return sets;
    };

    const call::Routine p = routine("p", ObjectType::Procedure);
    CHECK(!p.function && p.args.size() == 4);
    if (p.args.size() != 4) return clean();
    CHECK(!p.args[0].defaulted && p.args[1].defaulted && p.args[2].kind == call::Kind::Complex && p.args[3].Out());
    CHECK(p.args[1].declared == "nvarchar(20)");
    const auto sets = rowsOf(call::CallBlock(p, {{V::Use::Given, L"21"}, {V::Use::Default, L""}, {V::Use::Default, L""}, {}}));
    CHECK(sets.size() == 2);
    if (sets.size() == 2) {
        CHECK(sets[0].size() == 1 && sets[0][0][0].text == "dflt" && sets[0][0][1].text == "0");
        CHECK(sets[1].size() == 1 && sets[1][0][0].text == "5" && sets[1][0][1].text == "42");
    }
    const auto named = rowsOf(call::CallBlock(p, {{V::Use::Given, L"1"}, {V::Use::Given, L"O'Neil"}, {V::Use::Given, L""}, {}}));
    CHECK(!named.empty() && !named[0].empty() && named[0][0][0].text == "O'Neil");

    const call::Routine f = routine("f", ObjectType::Function);
    CHECK(f.function && !f.table && f.args.size() == 2 && f.args[1].defaulted && f.result.declared == "int");
    const auto sum = rowsOf(call::CallBlock(f, {{V::Use::Given, L"5"}, {V::Use::Default, L""}}));
    CHECK(sum.size() == 1 && sum[0][0][0].text == "15");

    const call::Routine t = routine("t", ObjectType::Function);
    CHECK(t.function && t.table && t.args.size() == 1);
    const auto top = rowsOf(call::CallBlock(t, {{V::Use::Given, L"3"}}));
    CHECK(top.size() == 1 && top[0].size() == 3);
    clean();
}

// Issue #124: a change request as run_step runs it on SQL Server - steps the app wrote, read as
// sqlcmd reads them, their :r include followed from the instance root, each batch sent whole
// through the session. The procedure keeps QUOTED_IDENTIFIER ON from the step's preamble, and
// a failing DML step leaves its transaction to roll back, nothing half-done.
TEST(SqlServerChangeRequestRuns) {
    const ConnectionProfile profile = SqlServerOrSkip();
    auto c = OpenConnection(profile);
    auto clean = [&] {
        for (const char* s : {"DROP PROCEDURE IF EXISTS sqc_cr.p", "DROP TABLE IF EXISTS sqc_cr.t", "DROP SCHEMA IF EXISTS sqc_cr"})
            DropQuietly(*c, s);
    };
    clean();
    c->Execute("CREATE SCHEMA sqc_cr");
    using namespace sqc::scripts;
    const std::wstring folder = L"_Scripts\\2026\\7";
    std::map<std::wstring, std::wstring> files;
    files[L"sqc_cr\\procedure\\p.sql"] =
        ObjectFileText(L"CREATE OR ALTER PROCEDURE sqc_cr.p AS SELECT COUNT(*) AS n FROM sqc_cr.t WHERE \"id\" > 0", code::Kind::Procedure,
                       Dialect::SqlServer);
    files[folder + L"\\01_sqc_cr_DDL.sql"] = SqlServerStep(
        L"CREATE TABLE sqc_cr.t (id int NOT NULL PRIMARY KEY);\nGO\n" + IncludeLine(L"sqc_cr\\procedure\\p.sql", Dialect::SqlServer),
        StepKind::Ddl, false);
    files[folder + L"\\02_sqc_cr_DML.sql"] = SqlServerStep(L"INSERT INTO sqc_cr.t VALUES (1), (2);", StepKind::Dml, false);
    files[folder + L"\\03_sqc_cr_DML.sql"] =
        SqlServerStep(L"INSERT INTO sqc_cr.t VALUES (3);\nGO\nINSERT INTO sqc_cr.t VALUES (1);", StepKind::Dml, false);
    const Reader read = [&](const std::wstring& rel, std::wstring& text, std::string& error) {
        const auto it = files.find(rel);
        if (it == files.end()) {
            error = "missing";
            return false;
        }
        text = it->second;
        return true;
    };
    SessionProbe probe(profile);
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    auto runStep = [&](const std::wstring& name) {  // the number of statements that failed
        std::vector<ExpandedStatement> out;
        std::vector<std::wstring> read2;
        std::string e;
        CHECK(ExpandScript(folder + L"\\" + name, read, out, read2, e, Dialect::SqlServer));
        std::vector<std::string> sql;
        for (const auto& s : out) sql.push_back(Narrow(s.sql));
        probe.events.clear();
        RunOptions options;
        options.stopOnError = true;
        probe.session.Run(sql, options);
        CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }, 60));
        int failed = 0;
        for (const auto& ev : probe.events) failed += ev.type == SessionEvent::Type::StatementFinished && ev.error;
        return failed;
    };
    auto scalar = [&](const std::string& sql) {
        ExecResult r = c->Execute(sql);
        Row row;
        return r.cursor && r.cursor->Fetch(row) && !row.empty() ? row[0].text : std::string();
    };
    CHECK(runStep(L"01_sqc_cr_DDL.sql") == 0);
    CHECK(scalar("SELECT OBJECTPROPERTY(OBJECT_ID(N'sqc_cr.p'), 'ExecIsQuotedIdentOn')") == "1");
    CHECK(runStep(L"02_sqc_cr_DML.sql") == 0);
    CHECK(scalar("SELECT COUNT(*) FROM sqc_cr.t") == "2");
    CHECK(runStep(L"03_sqc_cr_DML.sql") == 1);  // a duplicate key: the step stops there
    probe.events.clear();
    probe.session.Run({"IF @@TRANCOUNT > 0 ROLLBACK"}, {});  // as sqlcmd -b ending the session would
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::RunFinished); }));
    CHECK(scalar("SELECT COUNT(*) FROM sqc_cr.t") == "2");  // the 3 went with it
    clean();
}

// Issue #118: the ER diagram's read of a SQL Server schema - the sales test schema on the test server
// (customer, orders, order_line...) - with its foreign keys, a cascade among them, and checks.
TEST(SqlServerDesignsCarryForeignKeysAndChecks) {
    const ConnectionProfile profile = SqlServerOrSkip();
    {
        auto c = OpenConnection(profile);
        if (c->Objects("sales").empty()) SKIP("no sales schema in the test database");
    }
    SessionProbe probe(profile);
    probe.session.Connect(true);
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Connected); }));
    probe.session.LoadDesigns(7, "sales");
    CHECK(probe.WaitFor([&] { return probe.Has(SessionEvent::Type::Designs); }, 60));
    const SessionEvent& e = *probe.Last(SessionEvent::Type::Designs);
    CHECK(!e.error);
    auto table = [&](const char* name) -> const design::Table* {
        for (const auto& t : e.designs)
            if (t.name == name) return &t;
        return nullptr;
    };
    const design::Table* line = table("order_line");
    CHECK(line != nullptr);
    if (!line) return;
    CHECK_EQ(line->foreignKeys.size(), 2u);
    bool cascade = false;
    for (const auto& f : line->foreignKeys)
        if (f.refTable == "orders") cascade = f.columns == "order_id" && f.refColumns == "order_id" && f.onDelete == "CASCADE";
    CHECK(cascade);
    const design::Table* customer = table("customer");
    CHECK(customer && customer->foreignKeys.size() == 1 && customer->foreignKeys[0].refTable == "region");
    CHECK(customer && customer->checks.size() == 1 && customer->checks[0].expression.find("credit_limit") != std::string::npos);
    CHECK(customer && customer->columns.size() > 0 && customer->columns[0].key);
}

// Issue #119: the table designer on SQL Server, against a real table - the cases SQL Server
// makes awkward: a type change on a column whose default (system-named) is in the way, a
// default changed under the name it had, a dropped column with a default, a UNIQUE constraint
// dropped as a constraint, renames by sp_rename, comments as MS_Description.
TEST(SqlServerTableDesign) {
    auto c = OpenConnection(SqlServerOrSkip());
    DropQuietly(*c, "DROP TABLE IF EXISTS dbo.sqc_t_design_child");
    DropQuietly(*c, "DROP TABLE IF EXISTS dbo.sqc_t_design2");
    DropQuietly(*c, "DROP TABLE IF EXISTS dbo.sqc_t_design");
    auto rows = [&](const std::string& sql) {
        std::vector<Row> out;
        auto r = c->Execute(sql);
        Row row;
        if (r.cursor)
            while (r.cursor->Fetch(row)) out.push_back(row);
        return out;
    };
    auto cell = [&](const std::string& sql) {
        const auto r = rows(sql);
        return r.empty() || r[0].empty() || r[0][0].null ? std::string("(null)") : r[0][0].text;
    };
    using namespace sqc::design;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    const Dialect d = Dialect::SqlServer;

    // Made by the designer: an IDENTITY key, a comment, an unnamed (system-named) default.
    Table t;
    t.schema = "dbo";
    t.name = "sqc_t_design";
    Column id, name, qty, note, gone;
    id.name = "id";
    id.type = "int";
    id.nullable = false;
    id.key = true;
    id.extra = "IDENTITY(1,1)";
    name.name = "name";
    name.type = "nvarchar(40)";
    name.nullable = false;
    name.defaultValue = "N'nobody'";
    name.comment = "who";
    qty.name = "qty";
    qty.type = "int";
    note.name = "note";
    note.type = "nvarchar(100)";
    gone.name = "gone";
    gone.type = "int";
    gone.defaultValue = "7";
    t.columns = {id, name, qty, note, gone};
    t.comment = "designed";
    const Script made = Create(t, d);
    CHECK(made.error.empty());
    for (const auto& sql : made.statements) c->Execute(sql);
    c->Execute("ALTER TABLE dbo.sqc_t_design ADD CONSTRAINT sqc_df_qty DEFAULT 1 FOR qty");
    c->Execute("ALTER TABLE dbo.sqc_t_design ADD CONSTRAINT sqc_uq_note UNIQUE (note)");
    c->Execute("INSERT INTO dbo.sqc_t_design (note) VALUES (N'first')");
    CHECK(cell("SELECT CAST(value AS nvarchar(100)) FROM sys.fn_listextendedproperty(N'MS_Description', N'SCHEMA', N'dbo', N'TABLE',"
               " N'sqc_t_design', NULL, NULL)") == "designed");

    auto load = [&](const char* table) {
        const ObjectInfo o{"dbo", table, ObjectType::Table, {}};
        Table x = FromCatalog(o, c->TableColumns("dbo", table), c->TableIndexes("dbo", table), d);
        ReadForeignKeys(x, rows(ForeignKeysQuery("dbo", table, d)), d);
        ReadChecks(x, rows(ChecksQuery("dbo", table, d)), d);
        ReadTableComment(x, rows(TableCommentQuery("dbo", table, d)));
        return x;
    };
    Table before = load("sqc_t_design");
    CHECK_EQ(before.columns.size(), 5u);
    CHECK(before.columns[0].key && before.columns[0].extra == "IDENTITY(1,1)" && !before.keyName.empty());
    CHECK(before.columns[1].defaultValue == "N'nobody'" && before.columns[1].comment == "who");
    CHECK(before.columns[2].defaultValue == "1");
    CHECK(before.indexes.size() == 1 && before.indexes[0].constraint && before.indexes[0].name == "sqc_uq_note");
    CHECK(before.comment == "designed");  // issue #127
    // Loaded and left alone: nothing to do.
    CHECK(Alter(before, before, d).error == "Nothing has changed.");

    Table after = before;
    after.name = "sqc_t_design2";
    after.columns[1].type = "nvarchar(80)";     // its default is in the way
    after.columns[1].comment = "who, in full";
    after.columns[2].defaultValue = "2";        // keeps the name sqc_df_qty
    after.columns[3].name = "remark";           // sp_rename, inside the unique constraint too
    after.columns.erase(after.columns.begin() + 4);  // gone, default and all
    Column added;
    added.name = "added";
    added.type = "datetime2(0)";
    added.nullable = false;
    added.defaultValue = "SYSDATETIME()";
    after.columns.push_back(added);
    after.indexes.clear();                      // the UNIQUE constraint, dropped as one
    after.indexes.push_back({"sqc_ix_name", "name, added DESC", false, false, ""});
    after.checks.push_back({"sqc_ck_qty", "qty >= 0", "", false});
    after.comment = "redesigned";  // replaces "designed"
    const Script changed = Alter(before, after, d);
    CHECK(changed.error.empty());
    for (const auto& sql : changed.statements) {
        std::printf("  -- %s\n", sql.substr(0, sql.find('\n')).c_str());
        c->Execute(sql);
    }
    const Table now = load("sqc_t_design2");
    CHECK_EQ(now.columns.size(), 5u);
    CHECK(now.columns[1].type == "nvarchar(80)" && !now.columns[1].nullable && now.columns[1].defaultValue == "N'nobody'");
    CHECK(now.columns[1].comment == "who, in full");
    CHECK(now.columns[2].defaultValue == "2");
    CHECK(cell("SELECT COUNT(*) FROM sys.default_constraints WHERE name = 'sqc_df_qty'") == "1");
    CHECK(now.columns[3].name == "remark" && now.columns[4].name == "added" && !now.columns[4].nullable);
    CHECK(now.indexes.size() == 1 && now.indexes[0].name == "sqc_ix_name" && !now.indexes[0].unique);
    CHECK(now.checks.size() == 1 && now.checks[0].name == "sqc_ck_qty");
    CHECK(cell("SELECT CAST(value AS nvarchar(100)) FROM sys.fn_listextendedproperty(N'MS_Description', N'SCHEMA', N'dbo', N'TABLE',"
               " N'sqc_t_design2', NULL, NULL)") == "redesigned");
    CHECK(now.comment == "redesigned");
    CHECK(cell("SELECT COUNT(*) FROM dbo.sqc_t_design2") == "1");  // the row survived it all
    // Issue #127: a comment the designer loaded can be taken away.
    {
        Table bare = now;
        bare.comment.clear();
        const Script s = Alter(now, bare, d);
        CHECK(s.error.empty());
        for (const auto& sql : s.statements) c->Execute(sql);
        CHECK(load("sqc_t_design2").comment.empty());
    }

    // The key moved to another column and back is a drop and an add under the old name.
    Table rekey = now;
    rekey.columns[0].key = false;
    rekey.columns[1].key = true;
    const Script k = Alter(now, rekey, d);
    CHECK(k.error.empty());
    for (const auto& sql : k.statements) c->Execute(sql);
    const Table keyed = load("sqc_t_design2");
    CHECK(keyed.columns[1].key && !keyed.columns[0].key && keyed.keyName == now.keyName);
    // IDENTITY cannot be taken off in place: said, not attempted.
    Table noIdentity = keyed;
    noIdentity.columns[0].extra.clear();
    CHECK(Alter(keyed, noIdentity, d).error.find("IDENTITY") != std::string::npos);

    // A foreign key added in the designer, read back.
    c->Execute("CREATE TABLE dbo.sqc_t_design_child (id int PRIMARY KEY, design_name nvarchar(80))");
    Table child = load("sqc_t_design_child");
    Table child2 = child;
    child2.foreignKeys.push_back({"sqc_fk_design", "design_name", "sqc_t_design2", "name", "CASCADE", ""});
    for (const auto& sql : Alter(child, child2, d).statements) c->Execute(sql);
    const Table childNow = load("sqc_t_design_child");
    CHECK(childNow.foreignKeys.size() == 1 && childNow.foreignKeys[0].refTable == "sqc_t_design2" && childNow.foreignKeys[0].onDelete == "CASCADE");
    c->Execute("DROP TABLE dbo.sqc_t_design_child");
    c->Execute("DROP TABLE dbo.sqc_t_design2");
}

// Issue #120: schema compare on SQL Server - two schemas of the test database that differ in
// every way the script has to handle. The script is run the way the editor runs it (split by
// SplitStatements, GO between batches), and a second compare then finds them the same.
TEST(SqlServerSchemaCompareScriptMakesThemMatch) {
    auto c = OpenConnection(SqlServerOrSkip());
    auto clean = [&] {
        for (const char* s : {"sqc_cmp_src", "sqc_cmp_tgt"}) {
            for (const char* t : {"child", "only_here", "parent"}) DropQuietly(*c, std::string("DROP TABLE IF EXISTS ") + s + "." + t);
            DropQuietly(*c, std::string("DROP SCHEMA IF EXISTS ") + s);
        }
    };
    clean();
    c->Execute("CREATE SCHEMA sqc_cmp_src");
    c->Execute("CREATE SCHEMA sqc_cmp_tgt");
    c->Execute("CREATE TABLE sqc_cmp_src.parent (id int NOT NULL PRIMARY KEY, code nvarchar(10) NOT NULL UNIQUE)");
    c->Execute("CREATE TABLE sqc_cmp_src.child (id int IDENTITY(1,1) NOT NULL PRIMARY KEY,"
               " parent_id int NOT NULL CONSTRAINT fk_child_parent REFERENCES sqc_cmp_src.parent (id) ON DELETE CASCADE,"
               " qty int NOT NULL CONSTRAINT df_child_qty DEFAULT 1 CONSTRAINT ck_child_qty CHECK (qty >= 0),"
               " note nvarchar(50) NULL)");
    c->Execute("CREATE INDEX ix_child_parent ON sqc_cmp_src.child (parent_id)");
    c->Execute("CREATE TABLE sqc_cmp_src.only_here (k int NOT NULL PRIMARY KEY)");
    c->Execute("CREATE TABLE sqc_cmp_tgt.parent (id int NOT NULL PRIMARY KEY, code nvarchar(10) NOT NULL UNIQUE)");
    c->Execute("CREATE TABLE sqc_cmp_tgt.child (id int IDENTITY(1,1) NOT NULL PRIMARY KEY, parent_id int NOT NULL,"
               " qty int NOT NULL DEFAULT 5, extra_col int NULL)");
    c->Execute("INSERT INTO sqc_cmp_tgt.parent VALUES (1, N'a')");
    c->Execute("INSERT INTO sqc_cmp_tgt.child (parent_id) VALUES (1)");

    auto rows = [&](const std::string& sql) {
        std::vector<Row> out;
        auto r = c->Execute(sql);
        Row row;
        if (r.cursor)
            while (r.cursor->Fetch(row)) out.push_back(row);
        return out;
    };
    const Dialect d = Dialect::SqlServer;
    auto load = [&](const std::string& schema) {
        std::vector<design::Table> out;
        for (const auto& o : c->Objects(schema)) {
            if (o.type != ObjectType::Table) continue;
            design::Table t = design::FromCatalog(o, c->TableColumns(schema, o.name), c->TableIndexes(schema, o.name), d);
            design::ReadForeignKeys(t, rows(design::ForeignKeysQuery(schema, o.name, d)), d);
            design::ReadChecks(t, rows(design::ChecksQuery(schema, o.name, d)), d);
            out.push_back(std::move(t));
        }
        return out;
    };
    auto entries = compare::Compare(load("sqc_cmp_src"), load("sqc_cmp_tgt"), "sqc_cmp_tgt", d);
    auto status = [&](const char* name) {
        for (const auto& e : entries)
            if (e.name == name) return e.status;
        return compare::Status::Same;
    };
    CHECK(status("parent") == compare::Status::Same);  // system-named PK and UNIQUE on each side: still the same
    CHECK(status("child") == compare::Status::Differs);
    CHECK(status("only_here") == compare::Status::OnlySource);
    for (const auto& e : entries)
        for (const auto& diff : e.differences) std::printf("  %s: %s\n", e.name.c_str(), diff.c_str());

    const std::string script = compare::Script(entries, "sqc_cmp_src", "sqc_cmp_tgt", d);
    const std::wstring text = Widen(script);
    for (const auto& st : SplitStatements(text, d)) {
        const std::string sql = Narrow(text.substr(st.begin, st.end - st.begin));
        // The commented-out DROP lines come as a statement of comments only.
        bool comment = true;
        size_t at = 0;
        while (at < sql.size()) {
            size_t end = sql.find('\n', at);
            if (end == std::string::npos) end = sql.size();
            const size_t first = sql.find_first_not_of(" \t\r", at);
            if (first < end && sql.compare(first, 2, "--") != 0) comment = false;
            at = end + 1;
        }
        if (!comment) c->Execute(sql);
    }
    entries = compare::Compare(load("sqc_cmp_src"), load("sqc_cmp_tgt"), "sqc_cmp_tgt", d);
    for (const auto& e : entries) {
        CHECK(e.status == compare::Status::Same);
        for (const auto& diff : e.differences) std::printf("  after: %s: %s\n", e.name.c_str(), diff.c_str());
    }
    CHECK(rows("SELECT qty FROM sqc_cmp_tgt.child").size() == 1);  // its row survived
    clean();
}

// Issue #105: a Copilot tool call reaches the app over the chat pipe, waits for its answer, and
// gets it back - here with no Copilot and no window, the test standing in for both.
TEST(ChatToolPipeCarriesACallAndItsAnswer) {
    std::mutex m;
    std::condition_variable cv;
    bool woken = false;
    ChatToolPipe pipe([&] {
        std::lock_guard<std::mutex> lock(m);
        woken = true;
        cv.notify_all();
    });
    CHECK(pipe.Name().rfind(L"\\\\.\\pipe\\HarborfellSQL-chat-", 0) == 0);
    std::string reply, error;
    bool sent = false;
    std::thread client([&] {
        Sleep(100);  // the accept thread has made the pipe by then
        sent = McpPipeRequest(pipe.Name(), R"({"token":"t1","tool":"list_objects","input":{"schema":"shop"}})", reply, error);
    });
    {
        std::unique_lock<std::mutex> lock(m);
        cv.wait_for(lock, std::chrono::seconds(10), [&] { return woken; });
    }
    std::vector<ChatToolPipe::Call> calls;
    pipe.Take(calls);
    CHECK_EQ(calls.size(), static_cast<size_t>(1));
    if (!calls.empty()) {
        CHECK_EQ(calls[0].token, std::string("t1"));
        CHECK_EQ(calls[0].tool, std::string("list_objects"));
        CHECK_EQ(calls[0].input.Get("schema").AsString(), std::string("shop"));
        pipe.Answer(calls[0].id, "3 tables", false);
    }
    client.join();
    CHECK(sent);
    const json::Value r = json::Parse(reply.empty() ? std::string("{}") : reply);
    CHECK_EQ(r.Get("text").AsString(), std::string("3 tables"));
    CHECK(!r.Get("error").AsBool());
    CHECK_EQ(NewChatToken().size(), static_cast<size_t>(32));
    CHECK(NewChatToken() != NewChatToken());
}