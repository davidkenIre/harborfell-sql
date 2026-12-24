// Change-request scripts (issue #71): names and paths, reading a step as SQL*Plus does, and
// following its @@ includes. All pure: the files are a map, not a disk.

#include <map>
#include <string>

#include "Assistant.h"
#include "ChangeScripts.h"
#include "Json.h"
#include "TestFramework.h"
#include "Text.h"

using namespace sqc;
using namespace sqc::scripts;

namespace {

std::vector<Item> Parse(const std::wstring& script, std::string* error = nullptr) {
    std::vector<Item> items;
    std::string e;
    if (!ParseSqlPlus(script, items, e)) items.clear();
    if (error) *error = e;
    return items;
}

bool Refused(const std::wstring& script) {
    std::vector<Item> items;
    std::string e;
    return !ParseSqlPlus(script, items, e) && !e.empty();
}

}  // namespace

TEST(ChangeRequestNamesAndPaths) {
    std::string error;
    CHECK(CheckChangeRequestId(L"CR-1234_a", error));
    CHECK(!CheckChangeRequestId(L"", error));
    CHECK(!CheckChangeRequestId(L"..", error));
    CHECK(!CheckChangeRequestId(L"a\\b", error));
    CHECK(!CheckChangeRequestId(L"-x", error));
    CHECK(!CheckChangeRequestId(std::wstring(41, L'a'), error));

    CHECK(StepFileName(1, L"ACME", StepKind::Ddl) == L"01_ACME_DDL.sql");
    CHECK(StepFileName(12, L"APP_OWNER", StepKind::Dml) == L"12_APP_OWNER_DML.sql");
    int n = 0;
    std::wstring schema;
    StepKind kind{};
    CHECK(ParseStepFileName(L"12_APP_OWNER_DML.sql", n, schema, kind));
    CHECK(n == 12 && schema == L"APP_OWNER" && kind == StepKind::Dml);
    CHECK(ParseStepFileName(L"03_acme_ddl.SQL", n, schema, kind) && kind == StepKind::Ddl);
    CHECK(!ParseStepFileName(L"1_ACME_DDL.sql", n, schema, kind));
    CHECK(!ParseStepFileName(L"01_ACME_CODE.sql", n, schema, kind));
    CHECK(!ParseStepFileName(L"00_ACME_DDL.sql", n, schema, kind));

    CHECK(ChangeRequestFolder(2026, L"1234") == L"_Scripts\\2026\\1234");
    CHECK(IncludeLine(L"ACME\\function\\BEST_CUSTOMER_FUN.fnc") == L"@@../../../ACME/function/BEST_CUSTOMER_FUN.fnc");
    CHECK(SchemaLine(L"ACME") == L"ALTER SESSION SET CURRENT_SCHEMA = ACME;");

    // The include line resolves, from the change request's folder, back to the object file.
    std::wstring resolved;
    CHECK(ResolveInclude(L"_Scripts\\2026\\1234", L"../../../ACME/function/X.fnc", resolved));
    CHECK(resolved == L"ACME\\function\\X.fnc");
    CHECK(ResolveInclude(L"", L"ACME/view/V.vw", resolved) && resolved == L"ACME\\view\\V.vw");
    CHECK(!ResolveInclude(L"_Scripts\\2026\\1234", L"../../../../outside.sql", resolved));
    CHECK(!ResolveInclude(L"", L"C:/Windows/x.sql", resolved));
    CHECK(!ResolveInclude(L"", L"/etc/passwd", resolved));
}

TEST(ScriptsFolderIsNeverASchema) {
    // Issue #72: the export page, git_compare_database and the code tabs all go through ParsePath.
    const code::Extensions ext = code::DefaultExtensions(EngineKind::Oracle);
    CHECK(code::ParsePath(L"ACME\\view\\V.vw", EngineKind::Oracle, ext).has_value());
    CHECK(!code::ParsePath(L"_Scripts\\view\\V.vw", EngineKind::Oracle, ext).has_value());
    CHECK(!code::ParsePath(L"_scripts/function/F.fnc", EngineKind::Oracle, ext).has_value());
    CHECK(!code::ParsePath(L"_Scripts\\2026\\9999\\01_ACME_DDL.sql", EngineKind::Oracle, ext).has_value());
    CHECK(BranchName(L"CR-1234") == L"cr/CR-1234");
}

TEST(ObjectFilesEndTheWaySqlPlusNeeds) {
    CHECK(ObjectFileText(L"create or replace function f return number is begin return 1; end;", code::Kind::Function) ==
          L"create or replace function f return number is begin return 1; end;\n/\n");
    // Already ended with a / line: kept, not doubled.
    CHECK(ObjectFileText(L"create or replace procedure p is begin null; end;\r\n/\r\n\r\n", code::Kind::Procedure) ==
          L"create or replace procedure p is begin null; end;\n/\n");
    CHECK(ObjectFileText(L"create or replace view v as select 1 x from dual", code::Kind::View) ==
          L"create or replace view v as select 1 x from dual;\n");
    CHECK(ObjectFileText(L"create or replace view v as select 1 x from dual;\n", code::Kind::View) ==
          L"create or replace view v as select 1 x from dual;\n");
}

TEST(SqlPlusStatementsAndCommands) {
    const auto items = Parse(
        L"REM a comment line\n"
        L"SET DEFINE OFF\n"
        L"PROMPT creating\n"
        L"ALTER SESSION SET CURRENT_SCHEMA = ACME;\n"
        L"\n"
        L"create table t (\n"
        L"  id number primary key,\n"
        L"  name varchar2(20)\n"
        L");\n"
        L"@@../../../ACME/function/F.fnc\n"
        L"@ACME/view/V\n"
        L"START other.sql\n"
        L"exec dbms_stats.gather_table_stats(user, 'T');\n"
        L"begin\n"
        L"  insert into t values (1, 'a');\n"
        L"\n"
        L"  insert into t values (2, 'b');\n"
        L"end;\n"
        L"/\n"
        L"select * from t\n"
        L"/\n"
        L"SET TRANSACTION READ ONLY;\n"
        L"EXIT\n"
        L"drop table t;\n");
    CHECK_EQ(items.size(), 13u);
    if (items.size() != 13) return;
    CHECK(items[0].type == Item::Type::Skipped && items[1].type == Item::Type::Skipped && items[2].type == Item::Type::Skipped);
    CHECK(items[3].type == Item::Type::Statement && items[3].text == L"ALTER SESSION SET CURRENT_SCHEMA = ACME");
    CHECK(items[4].type == Item::Type::Statement && items[4].line == 6);
    CHECK(items[4].text.starts_with(L"create table t (") && items[4].text.ends_with(L")"));
    CHECK(items[5].type == Item::Type::Include && items[5].relativeToScript && items[5].text == L"../../../ACME/function/F.fnc");
    CHECK(items[6].type == Item::Type::Include && !items[6].relativeToScript && items[6].text == L"ACME/view/V.sql");
    CHECK(items[7].type == Item::Type::Include && items[7].text == L"other.sql");
    CHECK(items[8].text == L"BEGIN dbms_stats.gather_table_stats(user, 'T'); END;");
    // A PL/SQL block keeps its blank line and its own semicolons, and ends at the "/".
    CHECK(items[9].line == 14 && items[9].text.starts_with(L"begin") && items[9].text.ends_with(L"end;"));
    CHECK(items[10].text == L"select * from t" && items[10].line == 20);
    CHECK(items[11].type == Item::Type::Statement && items[11].text == L"SET TRANSACTION READ ONLY");
    // EXIT: SQL*Plus stops, so the DROP after it is never reached.
    CHECK(items[12].type == Item::Type::Exit);

    // A code file: CREATE OR REPLACE ... ending in END; then "/".
    const auto unit = Parse(L"create or replace function f return number is\nbegin\n  return 1;\nend f;\n/\n");
    CHECK(unit.size() == 1 && unit[0].text.ends_with(L"end f;"));
    // A view file ends with ";".
    CHECK(Parse(L"create or replace view v as\nselect 1 x from dual;\n").size() == 1);
}

TEST(SqlPlusMisreadingsAreRefused) {
    // A "/" straight after ";" runs the statement twice in SQL*Plus.
    CHECK(Refused(L"insert into t values (1);\n/\n"));
    // A blank line inside a SQL statement ends it early in SQL*Plus...
    CHECK(Refused(L"create table t (\n  id number\n\n);\n"));
    // ...unless the script says SQLBLANKLINES ON.
    CHECK(!Refused(L"set sqlblanklines on\ncreate table t (\n  id number\n\n);\n"));
    // Never terminated: SQL*Plus never runs it.
    CHECK(Refused(L"insert into t values (1)\n"));
    CHECK(Refused(L"create or replace procedure p is begin null; end;\n"));
    // Nothing that changes the connection or runs programs.
    CHECK(Refused(L"connect sys/x@db\n"));
    CHECK(Refused(L"host del *.*\n"));
    CHECK(Refused(L"!rm -rf /\n"));
    std::string error;
    Parse(L"select 1 from dual;\n\ninsert into t values (1)\n", &error);
    if (error.find("line 3") == std::string::npos) SQC_FAIL(error);
}

TEST(StepsExpandTheirIncludes) {
    std::map<std::wstring, std::wstring> files = {
        {L"_Scripts\\2026\\9999\\01_ACME_DDL.sql",
         L"ALTER SESSION SET CURRENT_SCHEMA = ACME;\ncreate table t (id number);\n@@../../../ACME/function/F.fnc\n"
         L"@@../../../ACME/view/V.vw\n"},
        {L"ACME\\function\\F.fnc", L"create or replace function f return number is\nbegin\n  return 1;\nend;\n/\n"},
        {L"ACME\\view\\V.vw", L"create or replace view v as\nselect f x from dual;\n"},
        {L"loop.sql", L"@@loop.sql\n"},
        {L"bad.sql", L"select 1 from dual\n"},
    };
    const Reader read = [&](const std::wstring& rel, std::wstring& text, std::string& error) {
        for (const auto& [k, v] : files)
            if (EqualsNoCase(k, rel)) {
                text = v;
                return true;
            }
        error = "not found";
        return false;
    };
    std::vector<ExpandedStatement> out;
    std::vector<std::wstring> read_;
    std::string error;
    CHECK(ExpandScript(L"_Scripts\\2026\\9999\\01_ACME_DDL.sql", read, out, read_, error));
    CHECK_EQ(out.size(), 4u);
    CHECK_EQ(read_.size(), 3u);
    if (out.size() == 4) {
        CHECK(out[2].file == L"ACME\\function\\F.fnc" && out[2].line == 1 && out[2].sql.ends_with(L"end;"));
        CHECK(out[3].file == L"ACME\\view\\V.vw");
    }
    CHECK(!ExpandScript(L"loop.sql", read, out, read_, error) && error.find("itself") != std::string::npos);
    CHECK(!ExpandScript(L"bad.sql", read, out, read_, error) && error.find("bad.sql") != std::string::npos);
    CHECK(!ExpandScript(L"missing.sql", read, out, read_, error));
}

TEST(StepsAreCheckedAsAWhole) {
    using namespace sqc::assistant;
    StatementCheck c;
    std::string error;
    CHECK(CheckScript({L"ALTER SESSION SET CURRENT_SCHEMA = ACME", L"create table t (id number)"}, Dialect::Oracle, c, error));
    CHECK(c.change == Change::Structure && c.commitsFirst && c.risk.empty());
    CHECK(CheckScript({L"ALTER SESSION SET CURRENT_SCHEMA = ACME", L"insert into t values (1)", L"COMMIT"}, Dialect::Oracle, c,
                      error));
    CHECK(c.change == Change::Data && !c.risk.empty());
    // The commit in a DML step always asks, whatever the mode.
    CHECK(!ApprovalReason(c, Mode::Auto, false, false, false).empty());
    CHECK(CheckScript({L"drop table t purge"}, Dialect::Oracle, c, error) && c.change == Change::Destructive);
    CHECK(!CheckScript({}, Dialect::Oracle, c, error));
    CHECK(CheckScript({L"ALTER SESSION SET CURRENT_SCHEMA = ACME"}, Dialect::Oracle, c, error) && c.change == Change::Read);
}

TEST(ChangeScriptToolsReplaceRunStatement) {
    using namespace sqc::assistant;
    auto names = [](const json::Value& tools) {
        std::string s;
        for (size_t i = 0; i < tools.Size(); ++i) s += tools.At(i).Get("name").AsString() + " ";
        return s;
    };
    const std::string plain = names(ToolDefinitions(Access::Full, true, Mode::Ask, false));
    const std::string scripted = names(ToolDefinitions(Access::Full, true, Mode::Ask, true));
    CHECK(plain.find("run_statement") != std::string::npos && plain.find("run_step") == std::string::npos);
    CHECK(scripted.find("run_statement") == std::string::npos);
    CHECK(scripted.find("set_change_request") != std::string::npos && scripted.find("write_object_file") != std::string::npos &&
          scripted.find("write_step") != std::string::npos && scripted.find("run_step") != std::string::npos);
    CHECK(scripted.find("commit ") != std::string::npos);
    // The API refuses a request with more than 20 strict tools: the most this app ever offers.
    for (bool scriptsOn : {false, true}) {
        const json::Value all = ToolDefinitions(Access::Full, true, Mode::Ask, scriptsOn);
        size_t strict = 0;
        for (size_t i = 0; i < all.Size(); ++i) strict += all.At(i).Get("strict").IsBool() ? 1 : 0;
        CHECK(strict <= 20);
    }
    // Read only mode: none of them.
    CHECK(names(ToolDefinitions(Access::Full, true, Mode::ReadOnly, true)).find("write_step") == std::string::npos);
    std::string error;
    const ToolCall step{"id", "write_step", json::Parse(R"({"number":"1","schema":"ACME","kind":"DDL","content":"create table t (id number);"})")};
    CHECK(ValidateToolInput(step, Access::Full, error, true, Mode::Ask, true));
    CHECK(!ValidateToolInput(step, Access::Full, error, true, Mode::Ask, false));
    CHECK(!ValidateToolInput(ToolCall{"id", "run_statement", json::Parse(R"({"sql":"select 1 from dual"})")}, Access::Full, error,
                             true, Mode::Ask, true));

    Context ctx;
    ctx.connected = true;
    ctx.engine = EngineKind::Oracle;
    ctx.access = Access::Full;
    ctx.mode = Mode::Ask;
    ctx.scripts = true;
    CHECK(SystemPrompt(ctx).find("set_change_request") != std::string::npos);
    ctx.changeRequest = "9999";
    CHECK(SystemPrompt(ctx).find("The active one is 9999") != std::string::npos);
}

// --- SQL Server: steps as sqlcmd reads them (issue #124) ------------------------------------

namespace {
std::vector<Item> ParseT(const std::wstring& script, std::string* error = nullptr) {
    std::vector<Item> items;
    std::string e;
    if (!ParseSqlcmd(script, items, e)) items.clear();
    if (error) *error = e;
    return items;
}
bool RefusedT(const std::wstring& script) {
    std::vector<Item> items;
    std::string e;
    return !ParseSqlcmd(script, items, e) && !e.empty();
}
}  // namespace

TEST(SqlcmdBatchesAndCommands) {
    const auto items = ParseT(L"SET ANSI_NULLS ON;\nSET QUOTED_IDENTIFIER ON;\nGO\n\n"
                              L"CREATE TABLE sales.t (id int);\n\nCREATE INDEX ix ON sales.t (id);\ngo\n"
                              L":on error exit\n:r \"sales/procedure/p.sql\"\n"
                              L"INSERT INTO sales.t VALUES (1)\n");  // the last batch runs at the end of the file
    CHECK_EQ(items.size(), 5u);
    if (items.size() == 5) {
        CHECK(items[0].type == Item::Type::Statement && items[0].text == L"SET ANSI_NULLS ON;\nSET QUOTED_IDENTIFIER ON;" &&
              items[0].line == 1);
        CHECK(items[1].type == Item::Type::Statement && items[1].line == 5 &&
              items[1].text == L"CREATE TABLE sales.t (id int);\n\nCREATE INDEX ix ON sales.t (id);");  // blank lines are fine
        CHECK(items[2].type == Item::Type::Skipped);
        CHECK(items[3].type == Item::Type::Include && items[3].text == L"sales/procedure/p.sql" && !items[3].relativeToScript);
        CHECK(items[4].type == Item::Type::Statement && items[4].line == 11);
    }
    // A GO inside a string is not a batch end... but sqlcmd would take it as one: refused.
    CHECK(RefusedT(L"SELECT 'a\nGO\nb'\nGO"));
    CHECK(RefusedT(L"/* note\nGO\n*/ SELECT 1"));
    CHECK(RefusedT(L"SELECT 1\nGO 5"));
    CHECK(RefusedT(L"SELECT 1\n:r x.sql\nGO"));  // spliced into the batch by sqlcmd
    CHECK(RefusedT(L":setvar x 1\nSELECT 1"));
    CHECK(RefusedT(L"SELECT '$(x)'"));
    CHECK(RefusedT(L":connect otherserver"));
    CHECK(RefusedT(L"!!dir"));
    CHECK(RefusedT(L"SELECT 'open"));
    // EXIT ends the script; GOTO and a word starting GO are not GO.
    const auto ex = ParseT(L"SELECT 1\nGO\nEXIT\nSELECT 2");
    CHECK(ex.size() == 2 && ex[1].type == Item::Type::Exit);
    const auto go = ParseT(L"IF 1 = 1 GOTO done\nSELECT 1\ndone:\nGO");
    CHECK(go.size() == 1 && go[0].text.find(L"GOTO done") != std::wstring::npos);
}

TEST(SqlServerStepsAndObjectFiles) {
    CHECK(IncludeLine(L"sales\\procedure\\p.sql", Dialect::SqlServer) == L":r \"sales/procedure/p.sql\"");
    CHECK(ObjectFileText(L"CREATE OR ALTER PROCEDURE sales.p AS SELECT 1\r\nGO\r\n\r\n", code::Kind::Procedure, Dialect::SqlServer) ==
          L"CREATE OR ALTER PROCEDURE sales.p AS SELECT 1\nGO\n");
    CHECK(ObjectFileText(L"CREATE OR ALTER VIEW sales.v AS SELECT 1 a", code::Kind::View, Dialect::SqlServer) ==
          L"CREATE OR ALTER VIEW sales.v AS SELECT 1 a\nGO\n");
    const std::wstring ddl = SqlServerStep(L"CREATE TABLE sales.t (id int)", StepKind::Ddl, false);
    CHECK(ddl == L"SET ANSI_NULLS ON;\nSET QUOTED_IDENTIFIER ON;\nGO\n\nCREATE TABLE sales.t (id int)\nGO\n");
    const std::wstring dml = SqlServerStep(L"UPDATE sales.t SET id = 2\nGO", StepKind::Dml, false);
    CHECK(dml.find(L"BEGIN TRANSACTION;\nGO\n\nUPDATE sales.t SET id = 2\nGO\n\nCOMMIT TRANSACTION;\nGO\n") != std::wstring::npos);
    CHECK(SqlServerStep(L"BEGIN TRAN\nUPDATE t SET a = 1\nCOMMIT", StepKind::Dml, true).find(L"BEGIN TRANSACTION;") == std::wstring::npos);
    std::vector<Item> items;
    std::string e;
    CHECK(ParseSqlcmd(dml, items, e) && items.size() == 4);  // what the app writes, it reads back
    // The header: T-SQL's PROC, brackets, and the schema kept.
    const code::Header h = code::ParseHeader(L"CREATE OR ALTER PROC [sales].[usp p] AS SELECT 1", Dialect::SqlServer);
    CHECK(h.found && h.kind == L"PROCEDURE" && h.orReplace && h.qualified && h.schema == L"sales" && h.name == L"usp p");
    CHECK(Classify(L"BEGIN TRAN") == StatementKind::Transaction && Classify(L"BEGIN TRY SELECT 1 END TRY") != StatementKind::Transaction);
    // Includes from the instance root, whatever folder the step is in.
    const std::map<std::wstring, std::wstring> files = {
        {L"_Scripts\\2026\\7\\01_sales_DDL.sql", L"CREATE TABLE sales.t (id int)\nGO\n:r \"sales/procedure/p.sql\"\n"},
        {L"sales\\procedure\\p.sql", L"CREATE OR ALTER PROCEDURE sales.p AS SELECT 1\nGO\n"}};
    const Reader read = [&](const std::wstring& rel, std::wstring& text, std::string& error) {
        const auto it = files.find(rel);
        if (it == files.end()) {
            error = "missing";
            return false;
        }
        text = it->second;
        return true;
    };
    std::vector<ExpandedStatement> out;
    std::vector<std::wstring> read2;
    CHECK(ExpandScript(L"_Scripts\\2026\\7\\01_sales_DDL.sql", read, out, read2, e, Dialect::SqlServer));
    CHECK(out.size() == 2 && out[1].file == L"sales\\procedure\\p.sql" && out[1].sql.find(L"PROCEDURE sales.p") != std::wstring::npos);

    assistant::Context ctx;
    ctx.connected = true;
    ctx.engine = EngineKind::SqlServer;
    ctx.access = assistant::Access::Full;
    ctx.mode = assistant::Mode::Ask;
    ctx.scripts = true;
    const std::string prompt = assistant::SystemPrompt(ctx);
    CHECK(prompt.find("sqlcmd") != std::string::npos && prompt.find("CREATE OR ALTER") != std::string::npos &&
          prompt.find(":r line") != std::string::npos);
}