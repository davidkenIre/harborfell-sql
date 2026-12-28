// The VS Code extension's server (issue #142), driven through its protocol on SQLite: no
// process, no pipe, no database server.

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>

#include "Json.h"
#include "Server.h"
#include "TestFramework.h"
#include "Text.h"

using sqc::json::Value;
namespace server = sqc::server;

namespace {

class Client {
public:
    Client() : server_([this](const std::string& line) {
        std::lock_guard l(lock_);
        messages_.push_back(sqc::json::Parse(line));
        arrived_.notify_all();
    }) {}

    // Sends a request and waits for its answer, which may come from another thread.
    Value Call(const std::string& method, Value params = Value::MakeObject()) {
        const int id = ++next_;
        Value m = Value::MakeObject();
        m["jsonrpc"] = "2.0";
        m["id"] = id;
        m["method"] = method;
        m["params"] = std::move(params);
        server_.Handle(sqc::json::Dump(m));
        return Wait([&](const Value& v) { return v.Get("id").IsNumber() && v.Get("id").AsInt() == id; });
    }
    Value WaitEvent(int64_t run, const std::string& event) {
        return Wait([&](const Value& v) {
            const Value& p = v.Get("params");
            return v.Get("method").AsString() == "run/event" && p.Get("run").AsInt() == run && p.Get("event").AsString() == event;
        }).Get("params");
    }
    // Where a message is in the order sent; -1 if it never was.
    template <typename F>
    int IndexOf(F match) {
        std::lock_guard l(lock_);
        for (size_t i = 0; i < messages_.size(); ++i)
            if (match(messages_[i])) return static_cast<int>(i);
        return -1;
    }
    std::vector<Value> Messages() {
        std::lock_guard l(lock_);
        return messages_;
    }
    void Raw(const std::string& line) { server_.Handle(line); }

private:
    template <typename F>
    Value Wait(F match) {
        std::unique_lock l(lock_);
        Value found;
        const bool ok = arrived_.wait_for(l, std::chrono::seconds(20), [&] {
            for (const auto& m : messages_)
                if (match(m)) {
                    found = m;
                    return true;
                }
            return false;
        });
        if (!ok) SQC_FAIL("no answer within 20 s");
        return found;
    }
    std::mutex lock_;
    std::condition_variable arrived_;
    std::vector<Value> messages_;
    int next_ = 0;
    server::Server server_;  // last: destroyed first, while the rest can still take messages
};

Value Profile(const char* environment = "none") {
    Value p = Value::MakeObject();
    p["name"] = "test";
    p["engine"] = "sqlite";
    p["file"] = ":memory:";
    p["environment"] = environment;
    return p;
}

std::string Open(Client& c, Value profile, bool autocommit = false) {
    Value params = Value::MakeObject();
    params["profile"] = std::move(profile);
    params["autocommit"] = autocommit;
    const Value r = c.Call("connection/open", std::move(params));
    if (!r.Get("error").IsNull()) SQC_FAIL(r.Get("error").Get("message").AsString());
    return r.Get("result").Get("session").AsString();
}

Value On(const std::string& session) {
    Value p = Value::MakeObject();
    p["session"] = session;
    return p;
}

Value Text(const std::string& session, const std::string& sql) {
    Value p = On(session);
    p["text"] = sql;
    return p;
}

// Runs to the end; the run's number.
int64_t RunAll(Client& c, Value params) {
    const Value r = c.Call("run", std::move(params));
    if (!r.Get("error").IsNull()) SQC_FAIL(r.Get("error").Get("message").AsString());
    const int64_t run = r.Get("result").Get("run").AsInt();
    if (!run) SQC_FAIL("not run: " + sqc::json::Dump(r));
    c.WaitEvent(run, "runFinished");
    // A failed statement still finishes its run; a test must not carry on as if it had worked.
    for (const auto& m : c.Messages()) {
        const Value& p = m.Get("params");
        if (p.Get("run").AsInt() == run && p.Get("error").AsBool()) SQC_FAIL(p.Get("message").AsString());
    }
    return run;
}

// A file of its own per test: the metadata connection is a second one, and ":memory:" would
// give it a different, empty database.
struct TempDb {
    std::filesystem::path path;
    explicit TempDb(const char* name) : path(std::filesystem::temp_directory_path() / (std::string("sqc_server_") + name + ".db")) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    ~TempDb() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    Value ToProfile(const char* environment = "none") const {
        Value p = Profile(environment);
        p["file"] = sqc::Narrow(path.wstring());
        p["createIfMissing"] = true;
        return p;
    }
};

}  // namespace

TEST(ServerAnswersBadMessages) {
    Client c;
    c.Raw("{nonsense");
    CHECK_EQ(c.Messages().at(0).Get("error").Get("code").AsInt(), server::kParseError);
    CHECK_EQ(c.Call("no/such").Get("error").Get("code").AsInt(), server::kUnknownMethod);
    CHECK_EQ(c.Call("run", Text("99", "select 1")).Get("error").Get("message").AsString(), std::string("This connection is closed."));
    Value p = Value::MakeObject();
    Value profile = Value::MakeObject();
    profile["engine"] = "dbase";
    p["profile"] = profile;
    CHECK_EQ(c.Call("connection/open", p).Get("error").Get("code").AsInt(), server::kInvalidParams);
}

TEST(ServerRunsAndStreamsInOrder) {
    Client c;
    const std::string s = Open(c, Profile());
    const int64_t run = RunAll(c, Text(s, "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 3000) SELECT i, NULL AS b FROM n;"));
    // The reply with the run's number comes before anything about the run, and the rows in order.
    const int reply = c.IndexOf([&](const Value& m) { return m.Get("result").Get("run").AsInt() == run; });
    const int first = c.IndexOf([&](const Value& m) { return m.Get("params").Get("run").AsInt() == run; });
    CHECK(reply >= 0 && reply < first);
    int64_t expect = 1;
    for (const auto& m : c.Messages()) {
        const Value& p = m.Get("params");
        if (p.Get("event").AsString() != "rows") continue;
        for (const auto& row : p.Get("rows").Items()) {
            CHECK_EQ(row.At(0).AsString(), std::to_string(expect++));
            CHECK(row.At(1).IsNull());
        }
    }
    CHECK_EQ(expect, 3001);
}

TEST(ServerStopsAtTheFetchLimit) {
    Client c;
    Value p = Text(Open(c, Profile()), "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 50) SELECT i FROM n");
    p["fetchLimit"] = 10;
    const Value done = c.WaitEvent(RunAll(c, p), "resultFinished");
    CHECK_EQ(done.Get("count").AsInt(), 10);
    CHECK(done.Get("limited").AsBool());
}

TEST(ServerRunsTheStatementAtTheCaret) {
    Client c;
    Value p = Text(Open(c, Profile()), "select 1;\nselect 2;\nselect 3;");
    p["caret"] = 14;
    const Value r = c.Call("run", p);
    CHECK_EQ(r.Get("result").Get("statements").Size(), size_t{1});
    CHECK_EQ(r.Get("result").Get("statements").At(0).AsString(), std::string("select 2"));
    c.WaitEvent(r.Get("result").Get("run").AsInt(), "runFinished");
}

TEST(ServerAsksBeforeChangingProduction) {
    TempDb db("production");
    Client c;
    const std::string s = Open(c, db.ToProfile("production"));
    RunAll(c, Text(s, "select 1"));  // reading never asks

    Value p = Text(s, "select 1; create table t(a); insert into t values (1)");
    Value r = c.Call("run", p).Get("result");
    CHECK(r.Get("run").IsNull());
    CHECK_EQ(r.Get("needsConfirmation").Get("count").AsInt(), 2);
    CHECK_EQ(r.Get("needsConfirmation").Get("first").AsString(), std::string("create table t(a)"));
    p["confirmed"] = true;
    RunAll(c, p);

    CHECK(server::AsksOnProduction(L"IF EXISTS (SELECT 1 FROM t) DELETE FROM t"));
    CHECK(server::AsksOnProduction(L"sp_rename 'a', 'b'"));
    CHECK(server::AsksOnProduction(L"BEGIN pay_everyone; END;"));
    CHECK(!server::AsksOnProduction(L"SELECT 1"));
    CHECK(!server::AsksOnProduction(L"COMMIT"));
}

TEST(ServerAsksForVariables) {
    Client c;
    Value p = Text(Open(c, Profile()), "select :a + :b, :a");
    const Value r = c.Call("run", p).Get("result");
    CHECK(r.Get("run").IsNull());
    CHECK_EQ(r.Get("needsVariables").Size(), size_t{2});
    Value values = Value::MakeObject();
    for (const char* k : {":a", ":b"}) {
        Value v = Value::MakeObject();
        v["type"] = "number";
        v["text"] = " 21 ";
        values[k] = v;
    }
    p["variables"] = values;
    const Value rows = c.WaitEvent(RunAll(c, p), "rows");
    CHECK_EQ(rows.Get("rows").At(0).At(0).AsString(), std::string("42"));
    values[":b"]["text"] = "many";
    p["variables"] = values;
    CHECK(!c.Call("run", p).Get("error").IsNull());
}

TEST(ServerCommitsAndRollsBack) {
    TempDb db("transaction");
    Client c;
    const std::string s = Open(c, db.ToProfile());
    RunAll(c, Text(s, "create table t(a)"));
    c.Call("commit", On(s));
    CHECK(c.WaitEvent(RunAll(c, Text(s, "insert into t values (1)")), "runFinished").Get("pendingChanges").AsBool());
    const Value r = c.Call("rollback", On(s));
    CHECK(!r.Get("result").Get("pendingChanges").AsBool());
    const Value rows = c.WaitEvent(RunAll(c, Text(s, "select count(*) from t")), "rows");
    CHECK_EQ(rows.Get("rows").At(0).At(0).AsString(), std::string("0"));
}

TEST(ServerClosingRollsBack) {
    TempDb db("closing");
    {
        Client c;
        const std::string s = Open(c, db.ToProfile());
        RunAll(c, Text(s, "create table t(a)"));
        c.Call("commit", On(s));
        RunAll(c, Text(s, "insert into t values (1)"));
        // No commit: the server goes, as when VS Code closes.
    }
    Client c;
    const Value rows = c.WaitEvent(RunAll(c, Text(Open(c, db.ToProfile()), "select count(*) from t")), "rows");
    CHECK_EQ(rows.Get("rows").At(0).At(0).AsString(), std::string("0"));
}

TEST(ServerCancels) {
    Client c;
    const std::string s = Open(c, Profile());
    const Value r = c.Call("run", Text(s, "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n) SELECT count(*) FROM n"));
    const int64_t run = r.Get("result").Get("run").AsInt();
    c.WaitEvent(run, "statementStarted");
    // Busy: a second run and a commit are refused, not queued.
    CHECK(!c.Call("run", Text(s, "select 1")).Get("error").IsNull());
    CHECK(!c.Call("commit", On(s)).Get("error").IsNull());
    c.Call("cancel", On(s));
    CHECK(c.WaitEvent(run, "runFinished").Get("cancelled").AsBool());
    RunAll(c, Text(s, "select 1"));  // and the connection still works
}

TEST(ServerReadsTheCatalogue) {
    TempDb db("catalogue");
    Client c;
    const std::string s = Open(c, db.ToProfile());
    RunAll(c, Text(s, "create table people(id integer primary key, \"full name\" text not null); create view v as select id from people"));
    c.Call("commit", On(s));
    CHECK_EQ(c.Call("catalog/schemas", On(s)).Get("result").At(0).AsString(), std::string("main"));

    Value p = On(s);
    p["schema"] = "main";
    const Value objects = c.Call("catalog/objects", p).Get("result");
    CHECK_EQ(objects.Size(), size_t{2});

    Value o = Value::MakeObject();
    o["schema"] = "main";
    o["name"] = "people";
    o["type"] = "table";
    p = On(s);
    p["object"] = o;
    const Value columns = c.Call("catalog/columns", p).Get("result");
    CHECK_EQ(columns.Size(), size_t{2});
    CHECK_EQ(columns.At(1).Get("insert").AsString(), std::string("\"full name\""));
    CHECK(c.Call("catalog/ddl", p).Get("result").AsString().find("CREATE TABLE people") != std::string::npos);
    const std::string top = c.Call("catalog/topRows", p).Get("result").Get("sql").AsString();
    RunAll(c, Text(s, top));

    // A failure answers its own request, and the one after it still gets its own answer.
    o["name"] = "missing";
    p["object"] = o;
    c.Call("catalog/ddl", p);
    CHECK_EQ(c.Call("catalog/schemas", On(s)).Get("result").At(0).AsString(), std::string("main"));
}

TEST(ServerAnalyzesAndFormats) {
    Client c;
    Value p = Value::MakeObject();
    p["engine"] = "oracle";
    p["text"] = "select 1 from dual;\nselect e. from emp e";
    p["caret"] = 29;
    const Value a = c.Call("language/analyze", p).Get("result");
    CHECK_EQ(a.Get("kind").AsString(), std::string("member"));
    CHECK_EQ(a.Get("wordBegin").AsInt(), 29);
    CHECK_EQ(a.Get("resolved").Get("name").AsString(), std::string("emp"));
    CHECK_EQ(a.Get("tables").Size(), size_t{1});  // not the first statement's
    p["text"] = "select a from b";
    CHECK(c.Call("language/format", p).Get("result").Get("text").AsString().find("SELECT") != std::string::npos);
    CHECK(c.Call("language/keywords").Get("result").Get("keywords").Size() > 50);
}

TEST(ServerProfileRoundTrips) {
    Value p = Profile("test");
    p["engine"] = "oracle";
    p["host"] = "dbserver";
    p["port"] = 1522;
    p["service"] = "ORCL";
    p["user"] = "acme";
    p["password"] = "p\"\\w";
    p["ssl"] = "required";
    Value ssh = Value::MakeObject();
    ssh["host"] = "jump";
    ssh["port"] = 2222;
    ssh["auth"] = "key";
    p["ssh"] = ssh;
    const Value back = server::ProfileToJson(server::ProfileFromJson(p));
    for (const auto& k : p.Keys())
        if (k != "ssh") CHECK(back.Get(k) == p.Get(k));
    CHECK_EQ(back.Get("ssh").Get("port").AsInt(), 2222);
    CHECK_EQ(back.Get("ssh").Get("auth").AsString(), std::string("key"));
}

TEST(ServerReportsAFailedConnection) {
    Client c;
    Value p = Profile();
    p["file"] = "Z:\\no\\such\\folder\\x.db";
    Value params = Value::MakeObject();
    params["profile"] = p;
    CHECK(!c.Call("connection/open", params).Get("error").Get("message").AsString().empty());
    const Value t = c.Call("connection/test", params).Get("result");
    CHECK(!t.Get("ok").AsBool());
}
