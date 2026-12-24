// Database instances (issue #23): which connections are the same server, and moving the
// connections saved before instances existed onto them.

#include <string>

#include "Instances.h"
#include "TestFramework.h"

using namespace sqc;

namespace {

ConnectionProfile Oracle(const wchar_t* name, const wchar_t* host, const wchar_t* service, const wchar_t* git = L"") {
    ConnectionProfile p;
    p.name = name;
    p.engine = EngineKind::Oracle;
    p.host = host;
    p.port = 1521;
    p.service = service;
    p.gitFolder = git;
    return p;
}

}  // namespace

TEST(InstanceKeyIgnoresCaseAndSpaces) {
    CHECK(InstanceKey(Oracle(L"a", L"dbserver.example.com", L"DBSERVER")) == InstanceKey(Oracle(L"b", L" DBSERVER.example.com ", L"dbserver")));
    CHECK(InstanceKey(Oracle(L"a", L"dbserver", L"DBSERVER")) != InstanceKey(Oracle(L"a", L"dbserver", L"OTHER")));
    ConnectionProfile other = Oracle(L"a", L"dbserver", L"DBSERVER");
    other.port = 1522;
    CHECK(InstanceKey(other) != InstanceKey(Oracle(L"a", L"dbserver", L"DBSERVER")));
    // MySQL ignores a service; SQLite is only its file.
    ConnectionProfile m1, m2;
    m1.host = m2.host = L"anvil";
    m2.service = L"ignored";
    CHECK(InstanceKey(m1) == InstanceKey(m2));
    ConnectionProfile s1, s2;
    s1.engine = s2.engine = EngineKind::Sqlite;
    s1.file = L"C:\\Data\\App.db";
    s2.file = L"c:\\data\\app.db";
    s2.host = L"irrelevant";
    CHECK(InstanceKey(s1) == InstanceKey(s2));
}

// Issue #116: host | engine | port, Oracle's service after them, so databases on one server
// - another port, another service - get different names.
TEST(InstanceNamesDefaultToHostEngineAndPort) {
    CHECK(DefaultInstanceName(InstanceFromConnection(Oracle(L"x", L"dbserver.example.com", L"DBSERVER"))) ==
          L"dbserver | Oracle | 1521 | DBSERVER");
    CHECK(DefaultInstanceName(InstanceFromConnection(Oracle(L"x", L"", L"PRODALIAS"))) == L"PRODALIAS | Oracle");
    ConnectionProfile m;
    m.host = L"anvil.example.com";
    CHECK(DefaultInstanceName(InstanceFromConnection(m)) == L"anvil | MySQL | 3306");
    m.port = 3307;
    CHECK(DefaultInstanceName(InstanceFromConnection(m)) == L"anvil | MySQL | 3307");
    m.host = L"192.0.2.5";  // a documentation address (RFC 5737)
    CHECK(DefaultInstanceName(InstanceFromConnection(m)) == L"192.0.2.5 | MySQL | 3307");
    ConnectionProfile q;
    q.engine = EngineKind::SqlServer;
    q.host = L"dbserver.example.com\\SQLEXPRESS";
    q.port = 1433;
    CHECK(DefaultInstanceName(InstanceFromConnection(q)) == L"dbserver\\SQLEXPRESS | SQL Server | 1433");
    ConnectionProfile s;
    s.engine = EngineKind::Sqlite;
    s.file = L"C:\\data\\accounts.db";
    CHECK(DefaultInstanceName(InstanceFromConnection(s)) == L"accounts.db | SQLite");
}

TEST(InstancesNamedByTheOldRuleAreRenamed) {
    std::vector<InstanceProfile> instances(4);
    instances[0] = InstanceFromConnection(Oracle(L"x", L"dbserver.example.com", L"DBSERVER"));
    instances[0].id = L"a";
    instances[0].name = L"DBSERVER";  // the old rule's name for it
    instances[1].id = L"b";
    instances[1].engine = EngineKind::SqlServer;
    instances[1].host = L"dbserver.example.com";
    instances[1].port = 1433;
    instances[1].name = L"dbserver.example.com";  // ditto
    instances[2].id = L"c";
    instances[2].host = L"anvil.example.com";
    instances[2].port = 3306;
    instances[2].name = L"Accounts";  // typed: kept
    instances[3] = instances[1];  // a second SQL Server with the same automatic name
    instances[3].id = L"d";
    const auto renamed = RenameOldDefaultInstanceNames(instances);
    CHECK_EQ(renamed.size(), 3u);
    CHECK(instances[0].name == L"dbserver | Oracle | 1521 | DBSERVER");
    CHECK(instances[1].name == L"dbserver | SQL Server | 1433");
    CHECK(instances[2].name == L"Accounts");
    CHECK(instances[3].name == L"dbserver | SQL Server | 1433 (2)");
    CHECK(RenameOldDefaultInstanceNames(instances).empty());  // once only
}

TEST(InstanceNamesAreUnique) {
    std::vector<InstanceProfile> instances(2);
    instances[0].id = L"a";
    instances[0].name = L"dbserver | Oracle | 1521 | DBSERVER";
    instances[1].id = L"b";
    instances[1].name = L"Accounts";
    CHECK(InstanceNameTaken(L" accounts ", instances, L""));  // case and spaces don't make it another name
    CHECK(!InstanceNameTaken(L"Accounts", instances, L"b"));  // its own name, kept on a save
    CHECK(UniqueInstanceName(L"Accounts", instances, L"") == L"Accounts (2)");
    instances.push_back(instances[1]);
    instances[2].id = L"c";
    instances[2].name = L"Accounts (2)";
    CHECK(UniqueInstanceName(L"Accounts", instances, L"") == L"Accounts (3)");
    CHECK(UniqueInstanceName(L"Payroll", instances, L"") == L"Payroll");
}

TEST(ConnectionsToOneServerShareAnInstanceAndItsGitFolder) {
    // As saved before instances: two logins to dbserver (only the second had a git folder) and
    // one to anvil.
    std::vector<ConnectionProfile> conns = {Oracle(L"ACME@DBSERVER", L"dbserver.example.com", L"DBSERVER"),
                                            Oracle(L"SYSTEM@DBSERVER", L"DBSERVER.example.com", L"dbserver", L"C:\\repos\\dbserver"),
                                            Oracle(L"X@ANVIL", L"anvil", L"ORCL", L"C:\\repos\\anvil")};
    std::vector<InstanceProfile> instances;
    int ids = 0;
    const auto changed = AssignInstances(conns, instances, [&ids] { return L"id" + std::to_wstring(++ids); });
    CHECK_EQ(instances.size(), 2u);
    CHECK_EQ(changed.changedConnections.size(), 3u);
    CHECK_EQ(changed.changedInstances.size(), 2u);
    CHECK(conns[0].instanceId == conns[1].instanceId);
    CHECK(conns[0].instanceId != conns[2].instanceId);
    CHECK(instances[0].name == L"dbserver | Oracle | 1521 | DBSERVER");
    CHECK(instances[0].gitFolder == L"C:\\repos\\dbserver");  // taken from the login that had one
    CHECK(instances[1].gitFolder == L"C:\\repos\\anvil");

    // Applying the instance gives every login to it the shared folder.
    ApplyInstance(conns[0], instances[0]);
    CHECK(conns[0].gitFolder == L"C:\\repos\\dbserver");

    // A second pass changes nothing: every connection already names a known instance.
    const auto again = AssignInstances(conns, instances, [&ids] { return L"id" + std::to_wstring(++ids); });
    CHECK(again.changedConnections.empty());
    CHECK(again.changedInstances.empty());
    CHECK_EQ(instances.size(), 2u);
}

TEST(AConnectionWhoseInstanceWasDeletedFindsOrMakesAnother) {
    std::vector<InstanceProfile> instances(1);
    instances[0].id = L"kept";
    instances[0].engine = EngineKind::Oracle;
    instances[0].host = L"dbserver";
    instances[0].port = 1521;
    instances[0].service = L"DBSERVER";
    std::vector<ConnectionProfile> conns = {Oracle(L"a", L"dbserver", L"DBSERVER"), Oracle(L"b", L"elsewhere", L"X")};
    conns[0].instanceId = L"gone";
    conns[1].instanceId = L"gone";
    AssignInstances(conns, instances, [] { return std::wstring(L"made"); });
    CHECK(conns[0].instanceId == L"kept");
    CHECK(conns[1].instanceId == L"made");
    CHECK_EQ(instances.size(), 2u);
}
