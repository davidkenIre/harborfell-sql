// Execute and Debug a routine (issue #51): its arguments and the block that calls it, without a
// server. DataTests.cpp's OracleRoutineCallRuns runs the block against one.

#include "RoutineCall.h"
#include "TestFramework.h"
#include "Text.h"

using namespace sqc;
using namespace sqc::call;

namespace {
bool Has(const std::wstring& text, const std::wstring& part) { return text.find(part) != std::wstring::npos; }

// object_name, overload, position, argument_name, in_out, data_type, pls_type, type_owner, type_name, type_subname, defaulted
std::vector<std::vector<std::string>> PackageRows() {
    return {
        {"TOTAL", "1", "0", "", "OUT", "NUMBER", "NUMBER", "", "", "", "N"},
        {"TOTAL", "1", "1", "P_ID", "IN", "NUMBER", "NUMBER", "", "", "", "N"},
        {"TOTAL", "2", "0", "", "OUT", "PL/SQL BOOLEAN", "", "", "", "", "N"},
        {"TOTAL", "2", "1", "P_NAME", "IN", "VARCHAR2", "VARCHAR2", "", "", "", "Y"},
        {"TOTAL", "2", "2", "P_OUT", "OUT", "DATE", "DATE", "", "", "", "N"},
        {"TOTAL", "2", "3", "P_LIST", "IN/OUT", "TABLE", "", "ACME", "PKG", "T_LIST", "N"},
        {"TOTAL", "2", "4", "P_ROWS", "OUT", "REF CURSOR", "", "", "", "", "N"},
        {"TOTAL", "2", "5", "P_FLAG", "OUT", "PL/SQL BOOLEAN", "", "", "", "", "N"},
        {"TOUCH", "", "1", "", "IN", "", "", "", "", "", "N"},  // no arguments
    };
}
}  // namespace

TEST(RoutineArgumentsParseIntoOverloads) {
    const ObjectInfo pkg{"ACME", "PKG", ObjectType::Package, ""};
    const auto routines = ParseArguments(pkg, PackageRows());
    CHECK_EQ(routines.size(), 3u);
    CHECK(routines[0].function && routines[0].overload == "1" && routines[0].args.size() == 1);
    CHECK(routines[0].Label() == L"TOTAL(P_ID NUMBER) RETURN NUMBER");
    const Routine& two = routines[1];
    CHECK(two.function && two.result.kind == Kind::Boolean);
    CHECK_EQ(two.args.size(), 5u);
    CHECK(two.args[0].kind == Kind::Text && two.args[0].declared == "VARCHAR2(32767)" && two.args[0].defaulted);
    CHECK(two.args[2].kind == Kind::Complex && two.args[2].declared == "ACME.PKG.T_LIST");
    CHECK(two.args[3].kind == Kind::Cursor && two.args[3].declared == "SYS_REFCURSOR");
    CHECK(routines[2].name == "TOUCH" && routines[2].args.empty() && !routines[2].function);
    CHECK(routines[2].Qualified() == L"\"ACME\".\"PKG\".\"TOUCH\"");
    // The query asks for one member, or all of a package; standalone routines have no package.
    CHECK(ArgumentsQuery(pkg, "TOTAL").find("object_name = 'TOTAL'") != std::string::npos);
    CHECK(ArgumentsQuery({"ACME", "P", ObjectType::Procedure, ""}, "").find("package_name IS NULL") != std::string::npos);
}

TEST(RoutineCallBlockPassesAndShowsValues) {
    const auto routines = ParseArguments({"ACME", "PKG", ObjectType::Package, ""}, PackageRows());
    // Overload 1: a number in, the return value out as one row.
    std::wstring b = CallBlock(routines[0], {{Value::Use::Given, L" 42 "}});
    CHECK(Has(b, L"  P_ID NUMBER := 42;\n"));
    CHECK(Has(b, L"  ret_value := \"ACME\".\"PKG\".\"TOTAL\"(\n    P_ID => P_ID);\n"));
    CHECK(Has(b, L"OPEN out_values FOR SELECT ret_value AS \"Return value\" FROM dual;"));
    CHECK(Has(b, L"DBMS_SQL.RETURN_RESULT(out_values);"));

    // Overload 2: a defaulted argument left out, a date and a boolean out, a collection
    // declared but not shown, a cursor returned as its own result.
    b = CallBlock(routines[1], {{Value::Use::Default, L""}, {}, {}, {}, {}});
    CHECK(!Has(b, L"P_NAME"));  // not declared, not passed
    CHECK(Has(b, L"  P_LIST ACME.PKG.T_LIST;\n"));
    CHECK(Has(b, L"-- P_LIST is a record, collection or object: not shown"));
    CHECK(Has(b, L"b_1 := CASE WHEN P_FLAG THEN 'TRUE' WHEN NOT P_FLAG THEN 'FALSE' END;"));
    CHECK(Has(b, L"SELECT b_ret AS \"Return value\", P_OUT AS \"P_OUT\", b_1 AS \"P_FLAG\" FROM dual"));
    CHECK(Has(b, L"DBMS_SQL.RETURN_RESULT(P_ROWS);"));

    // Text is quoted, quotes doubled; "=" makes an expression; NULL is NULL.
    b = CallBlock(routines[1], {{Value::Use::Given, L"O'Brien"}, {}, {}, {}, {}});
    CHECK(Has(b, L"P_NAME VARCHAR2(32767) := 'O''Brien';"));
    b = CallBlock(routines[1], {{Value::Use::Given, L"=USER"}, {}, {}, {}, {}});
    CHECK(Has(b, L"P_NAME VARCHAR2(32767) := USER;"));
    b = CallBlock(routines[1], {{Value::Use::Null, L"ignored"}, {}, {}, {}, {}});
    CHECK(Has(b, L"  P_NAME VARCHAR2(32767);\n") && Has(b, L"P_NAME => P_NAME"));

    // No arguments: just the call.
    CHECK(CallBlock(routines[2], {}) == L"BEGIN\n  \"ACME\".\"PKG\".\"TOUCH\";\nEND;");
}

TEST(RoutineCallLocalsDoNotHideTheCall) {
    // An argument named like the schema would make "ACME"."P" resolve ACME to the local.
    const auto r = ParseArguments({"ACME", "P", ObjectType::Procedure, ""},
                                  {{"P", "", "1", "ACME", "IN", "NUMBER", "NUMBER", "", "", "", "N"},
                                   {"P", "", "2", "lower", "IN", "BOOLEAN", "", "", "", "", "N"}});
    const std::wstring b = CallBlock(r[0], {{Value::Use::Given, L"1"}, {Value::Use::Given, L"true"}});
    CHECK(Has(b, L"  v_ACME NUMBER := 1;\n") && Has(b, L"ACME => v_ACME"));
    CHECK(Has(b, L"  \"lower\" BOOLEAN := TRUE;\n"));  // quoted: not an upper-case identifier
}

TEST(RoutineCallValuesRoundTrip) {
    SavedValues all;
    all[L"{p}|ACME.PKG.TOTAL#2"]["P_NAME"] = {Value::Use::Given, L"tab\there\nline \\ two"};
    all[L"{p}|ACME.PKG.TOTAL#2"]["P_OUT"] = {Value::Use::Null, L""};
    all[L"{p}|ACME.P"]["X"] = {Value::Use::Default, L""};
    const auto back = LoadValues(SaveValues(all) + L"broken\tline\n");
    CHECK_EQ(back.size(), 2u);
    const auto& t = back.at(L"{p}|ACME.PKG.TOTAL#2");
    CHECK(t.at("P_NAME").text == L"tab\there\nline \\ two" && t.at("P_NAME").use == Value::Use::Given);
    CHECK(t.at("P_OUT").use == Value::Use::Null);
    CHECK(back.at(L"{p}|ACME.P").at("X").use == Value::Use::Default);
    Routine r;
    r.owner = "ACME";
    r.package = "PKG";
    r.name = "TOTAL";
    r.overload = "2";
    CHECK(RoutineKey(L"{p}", r) == L"{p}|ACME.PKG.TOTAL#2");
}

// Issue #122: SQL Server - defaults read from the header, and the T-SQL batch.
TEST(TsqlRoutineCallBlocks) {
    const std::wstring def =
        L"CREATE PROCEDURE dbo.p\n  @id int,\n  @name nvarchar(20) = N'a, b', -- a comma in a default\n"
        L"  @when datetime2(3) = NULL OUTPUT,\n  @n AS decimal(10, 2),\n  @out int OUTPUT\nAS\nBEGIN SET @out = @id; END";
    CHECK(!TsqlHasDefault(def, L"@id") && TsqlHasDefault(def, L"@name") && TsqlHasDefault(def, L"@WHEN"));
    CHECK(!TsqlHasDefault(def, L"@n") && !TsqlHasDefault(def, L"@out") && !TsqlHasDefault(def, L"@missing"));
    const std::wstring fdef = L"CREATE FUNCTION dbo.f(@a int, @b int = 2) RETURNS int AS BEGIN RETURN @a + @b END";
    CHECK(!TsqlHasDefault(fdef, L"@a") && TsqlHasDefault(fdef, L"@b"));

    // name, type, parameter_id, parameter, is_output, base type, declared, is_table_type, has_default_value, definition
    const ObjectInfo po{"dbo", "p", ObjectType::Procedure, ""};
    const auto procs = ParseArguments(po, {{"p", "P", "1", "@id", "0", "int", "int", "0", "0", Narrow(def)},
                                           {"p", "P", "2", "@name", "0", "nvarchar", "nvarchar(20)", "0", "0", ""},
                                           {"p", "P", "3", "@when", "1", "datetime2", "datetime2(3)", "0", "0", ""},
                                           {"p", "P", "4", "@n", "0", "decimal", "decimal(10,2)", "0", "0", ""},
                                           {"p", "P", "5", "@out", "1", "int", "int", "0", "0", ""}},
                                      Dialect::SqlServer);
    CHECK(procs.size() == 1 && !procs[0].function && procs[0].args.size() == 5);
    const Routine& p = procs[0];
    CHECK(p.args[1].defaulted && p.args[2].defaulted && p.args[2].Out() && p.args[2].In() && p.args[1].kind == Kind::Text);
    CHECK(p.Label() == L"p(@id int, @name nvarchar(20), @when datetime2(3) OUTPUT, @n decimal(10,2), @out int OUTPUT)");
    using U = Value::Use;
    const std::wstring block = CallBlock(p, {{U::Given, L"7"}, {U::Default, L""}, {U::Given, L"=SYSDATETIME()"}, {U::Null, L""}, {}});
    CHECK(Has(block, L"DECLARE @id int = 7;\n") && !Has(block, L"DECLARE @name") && Has(block, L"DECLARE @when datetime2(3) = SYSDATETIME();"));
    CHECK(Has(block, L"DECLARE @n decimal(10,2);\n") && Has(block, L"DECLARE @return_value int;"));
    CHECK(Has(block, L"EXEC @return_value = [dbo].[p]\n    @id = @id,\n    @when = @when OUTPUT,\n    @n = @n,\n    @out = @out OUTPUT;"));
    CHECK(Has(block, L"SELECT @return_value AS [Return value], @when AS [@when], @out AS [@out];"));
    CHECK(Has(CallBlock(p, {{U::Given, L"1"}, {U::Given, L"O'Neil"}}), L"DECLARE @name nvarchar(20) = N'O''Neil';"));

    // A scalar function: positional, DEFAULT for a default; a table-valued one, and none at all.
    const ObjectInfo fo{"dbo", "f", ObjectType::Function, ""};
    const auto fs = ParseArguments(fo, {{"f", "FN", "0", "", "1", "int", "int", "0", "0", Narrow(fdef)},
                                        {"f", "FN", "1", "@a", "0", "int", "int", "0", "0", ""},
                                        {"f", "FN", "2", "@b", "0", "int", "int", "0", "0", ""}},
                                   Dialect::SqlServer);
    CHECK(fs.size() == 1 && fs[0].function && !fs[0].table && fs[0].args.size() == 2 && fs[0].result.declared == "int");
    CHECK(fs[0].args[1].defaulted && fs[0].Label() == L"f(@a int, @b int) RETURNS int");
    CHECK(Has(CallBlock(fs[0], {{U::Given, L"1"}, {U::Default, L""}}), L"SELECT [dbo].[f](@a, DEFAULT) AS [Return value];"));
    const auto tvf = ParseArguments(fo, {{"t", "IF", "", "", "", "", "", "", "", "CREATE FUNCTION t() RETURNS TABLE AS RETURN SELECT 1 a"}},
                                    Dialect::SqlServer);
    CHECK(tvf.size() == 1 && tvf[0].table && tvf[0].args.empty() && CallBlock(tvf[0], {}) == L"SELECT * FROM [dbo].[t]();");
    // A table-valued parameter: declared, passed, defaulted (an empty table).
    const auto tvp = ParseArguments(po, {{"p", "P", "1", "@rows", "0", "", "[dbo].[ids]", "1", "0", ""}}, Dialect::SqlServer);
    CHECK(tvp[0].args[0].kind == Kind::Complex && tvp[0].args[0].defaulted);
    CHECK(Has(CallBlock(tvp[0], {{U::Given, L""}}), L"DECLARE @rows [dbo].[ids];  -- a table"));
}