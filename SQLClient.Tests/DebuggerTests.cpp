// The PL/SQL debugger's protocol text (issue #49): the DBMS_DEBUG blocks and the parsing of
// their answers, without a server. DataTests.cpp's OracleDebuggerStopsAtABreakpoint runs them
// against one.

#include <algorithm>

#include "Debugger.h"
#include "TestFramework.h"

using namespace sqc;
using namespace sqc::debug;

namespace {
bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
}  // namespace

TEST(DebuggerBlocksQuoteTheirInputs) {
    CHECK_EQ(Quote("it's"), std::string("'it''s'"));
    CHECK(Has(AttachBlock("ab'c"), "attach_session('ab''c')"));
    CHECK(Has(GetValueBlock("v_total", 1), "get_value('v_total', 1, v, null)"));
    Location at;
    at.owner = "O'BRIEN";
    at.name = "PKG";
    at.type = ObjectType::Package;
    at.body = true;
    at.line = 12;
    const std::string bp = SetBreakpointBlock(at);
    CHECK(Has(bp, "p.owner := 'O''BRIEN'"));
    CHECK(Has(bp, "namespace_pkg_body"));
    CHECK(Has(bp, "set_breakpoint(p, 12, bp)"));
    at.body = false;
    CHECK(Has(SetBreakpointBlock(at), "namespace_pkgspec_or_toplevel"));
    at.type = ObjectType::Trigger;
    CHECK(Has(SetBreakpointBlock(at), "namespace_trigger"));
}

TEST(DebuggerStepsChooseTheirBreakFlags) {
    CHECK(Has(ContinueBlock(Step::Run, false), "continue(ri, 0, "));
    CHECK(Has(ContinueBlock(Step::Run, true), "continue(ri, 0 + dbms_debug.break_exception, "));
    CHECK(Has(ContinueBlock(Step::Over, false), "dbms_debug.break_next_line"));
    CHECK(Has(ContinueBlock(Step::Into, false), "dbms_debug.break_any_call"));
    CHECK(Has(ContinueBlock(Step::Out, false), "dbms_debug.break_any_return"));
    // Aborting never asks to stop again on the way out.
    const std::string abort = ContinueBlock(Step::Abort, true);
    CHECK(Has(abort, "dbms_debug.abort_execution"));
    CHECK(!Has(abort, "break_exception"));
    // Both answer with the same ten out-binds.
    CHECK(Has(SynchronizeBlock(), ":o10 := ri.oer;"));
    CHECK(Has(SynchronizeBlock(), ":o11 := case when ri.program.namespace"));
    CHECK(Has(ContinueBlock(Step::Over, true), ":o10 := ri.oer;"));
}

TEST(DebuggerParsesStopsAndStacks) {
    std::vector<std::optional<std::string>> o = {"0", "breakpoint", "0", "SQC", "SQC_T_DBG", "PROCEDURE", "7", "2", "1", "0", "1"};
    Stop s = ParseStop(o);
    CHECK_EQ(s.result, 0);
    CHECK_EQ(s.reason, std::string("breakpoint"));
    CHECK(!s.Ended());
    CHECK_EQ(s.name, std::string("SQC_T_DBG"));
    CHECK_EQ(s.line, 7);
    CHECK_EQ(s.depth, 2);
    CHECK_EQ(s.breakpoint, 1);
    CHECK(s.body);
    o[1] = "exit";
    o[3] = std::nullopt;
    CHECK(ParseStop(o).Ended());
    CHECK(ParseStop(o).owner.empty());
    CHECK(ParseStop({}).reason.empty());  // a short answer is no stop, not a crash

    const auto frames = ParseBacktrace("||0|1\nSQC|SQC_T_DBG|7|7\n");
    CHECK_EQ(frames.size(), 2u);
    CHECK_EQ(frames[0].name, std::string("SQC_T_DBG"));  // innermost first
    CHECK_EQ(frames[0].unitType, std::string("PROCEDURE"));
    CHECK_EQ(frames[1].unitType, std::string("ANONYMOUS BLOCK"));
    CHECK(ParseBacktrace("").empty());
}

TEST(DebuggerCompilesWithDebug) {
    ObjectInfo o{"SQC", "PKG", ObjectType::Package, ""};
    CHECK_EQ(CompileDebugStatement(o, true), std::string("ALTER PACKAGE \"SQC\".\"PKG\" COMPILE DEBUG BODY"));
    CHECK_EQ(CompileDebugStatement(o, false), std::string("ALTER PACKAGE \"SQC\".\"PKG\" COMPILE DEBUG"));
    o.type = ObjectType::Procedure;
    CHECK_EQ(CompileDebugStatement(o, false), std::string("ALTER PROCEDURE \"SQC\".\"PKG\" COMPILE DEBUG"));
    o.type = ObjectType::Table;
    CHECK(CompileDebugStatement(o, false).empty());
    CHECK(Has(DebugInfoQuery("SQC", "PKG", "PACKAGE BODY"), "type = 'PACKAGE BODY'"));
    CHECK_EQ(ResultText(2), std::string("the program was compiled without debug information"));
    CHECK_EQ(ResultText(99), std::string("error 99"));
}

TEST(DebuggerMapsTabLinesAndBlocks) {
    CHECK_EQ(SourceStartLine(L"CREATE OR REPLACE PROCEDURE p AS\nBEGIN NULL; END;"), 0);
    CHECK_EQ(SourceStartLine(L"-- header\n\n/* a\n   b */\n  create or replace package body p as\nend;"), 4);
    CHECK_EQ(SourceStartLine(L"/* one line */\nCREATE TRIGGER t"), 1);
    CHECK_EQ(SourceStartLine(L"SELECT 1 FROM dual"), 0);  // not code: no offset
    CHECK_EQ(SourceStartLine(L""), 0);

    CHECK(AsBlock(L"BEGIN p(1); END;") == L"BEGIN p(1); END;");
    CHECK(AsBlock(L"  declare n number; begin n := 1; end;\n/") == L"declare n number; begin n := 1; end;");
    CHECK(AsBlock(L"EXEC acme.p(1)") == L"BEGIN\n  acme.p(1);\nEND;");
    CHECK(AsBlock(L"call p();") == L"BEGIN\n  p();\nEND;");
    CHECK(AsBlock(L"SELECT * FROM dual").empty());
    CHECK(AsBlock(L"EXEC").empty());

    ObjectType type;
    bool body;
    CHECK(UnitObject("PACKAGE BODY", type, body) && type == ObjectType::Package && body);
    CHECK(UnitObject("FUNCTION", type, body) && type == ObjectType::Function && !body);
    CHECK(UnitObject("TYPE BODY", type, body) && type == ObjectType::Type && body);
    CHECK(!UnitObject("ANONYMOUS BLOCK", type, body));
}

TEST(DebuggerBreakpointsRoundTrip) {
    std::vector<ObjectBreakpoints> all(2);
    all[0] = {L"{id-1}", "ACME", "PKG", ObjectType::Package, true, {3, 12}};
    all[1] = {L"{id-1}", "ACME", "EMPTY", ObjectType::Procedure, false, {}};  // nothing to keep
    const std::wstring text = SaveBreakpoints(all);
    CHECK(text == L"{id-1}\tACME\tPKG\t6\t1\t3,12\n");
    const auto back = LoadBreakpoints(text + L"junk line\n{x}\tA\tB\t99\t0\t1\n{y}\tA\tB\t2\t0\t7,5,7\n");
    CHECK_EQ(back.size(), 2u);  // the junk and the unknown type are skipped
    CHECK(back[0].name == "PKG" && back[0].type == ObjectType::Package && back[0].body && back[0].lines == std::vector<int>({3, 12}));
    CHECK(back[1].lines == std::vector<int>({5, 7}));  // sorted, once each
}

// Issue #52: the names a stop's Locals ask GET_VALUE for, from the unit's source.
TEST(DebuggerFindsTheNamesInScope) {
    const std::wstring body =
        L"PACKAGE BODY pkg AS\n"                                  // 1
        L"  g_count NUMBER := 0;\n"                               // 2
        L"  e_bad EXCEPTION;\n"                                   // 3
        L"  CURSOR c_all IS SELECT 1 FROM dual;\n"                // 4
        L"  TYPE t_rec IS RECORD (a NUMBER, b NUMBER);\n"         // 5
        L"  PROCEDURE helper(p_x IN NUMBER);\n"                   // 6 forward declaration
        L"  FUNCTION total(p_id IN NUMBER, \"Mixed\" OUT DATE) RETURN NUMBER IS\n"  // 7
        L"    v_sum NUMBER := CASE WHEN p_id > 0 THEN 1 END;\n"   // 8
        L"    r t_rec;\n"                                         // 9
        L"  BEGIN\n"                                              // 10
        L"    FOR i IN 1 .. p_id LOOP\n"                          // 11
        L"      IF i > 2 THEN v_sum := v_sum + i; END IF;\n"      // 12
        L"    END LOOP;\n"                                        // 13
        L"    DECLARE\n"                                          // 14
        L"      v_inner VARCHAR2(10);\n"                          // 15
        L"    BEGIN\n"                                            // 16
        L"      v_inner := CASE v_sum WHEN 1 THEN 'a' ELSE 'b' END;\n"  // 17
        L"    END;\n"                                             // 18
        L"    RETURN v_sum;\n"                                    // 19
        L"  END total;\n"                                         // 20
        L"  PROCEDURE helper(p_x IN NUMBER) IS\n"                 // 21
        L"  BEGIN\n"                                              // 22
        L"    g_count := g_count + p_x;\n"                        // 23
        L"  END;\n"                                               // 24
        L"END pkg;\n";
    auto has = [](const std::vector<std::string>& v, const char* n) { return std::find(v.begin(), v.end(), n) != v.end(); };
    Scope s = ScopeAt(body, 12);
    CHECK(has(s.locals, "P_ID") && has(s.locals, "Mixed") && has(s.locals, "V_SUM") && has(s.locals, "R") && has(s.locals, "I"));
    CHECK(!has(s.locals, "G_COUNT") && !has(s.locals, "P_X") && !has(s.locals, "V_INNER"));
    CHECK(has(s.package, "G_COUNT") && !has(s.package, "E_BAD") && !has(s.package, "C_ALL") && !has(s.package, "T_REC"));
    s = ScopeAt(body, 17);  // the inner block's names too, and still the routine's
    CHECK(has(s.locals, "V_INNER") && has(s.locals, "V_SUM"));
    s = ScopeAt(body, 23);  // the next routine: its own parameter, none of total's
    CHECK(has(s.locals, "P_X") && !has(s.locals, "V_SUM") && !has(s.locals, "TOTAL"));
    const auto pv = PackageVariables(body);
    CHECK(has(pv, "G_COUNT") && !has(pv, "TOTAL") && !has(pv, "HELPER") && !has(pv, "V_SUM"));
    // An anonymous block, and one without DECLARE.
    CHECK(has(ScopeAt(L"DECLARE\n  o NUMBER;\nBEGIN\n  p(4, o);\nEND;", 4).locals, "O"));
    CHECK(ScopeAt(L"BEGIN\n  p(4);\nEND;", 2).locals.empty());
    // A specification's variables.
    CHECK(has(PackageVariables(L"PACKAGE pkg AS\n  g_limit CONSTANT NUMBER := 5;\n  PROCEDURE p;\nEND;"), "G_LIMIT"));
}

TEST(DebuggerReadsValuesAndOutput) {
    const std::string b = ValuesBlock({"V_SUM", "Mixed"}, 1);
    CHECK(Has(b, "dbms_debug.get_value('V_SUM', 1, v, null);\n  :o1 := r || chr(31)") &&
          Has(b, "dbms_debug.get_value('Mixed', 1, v, null);\n  :o2 := "));
    CHECK(Has(PackageValuesBlock("ACME", "PKG", true, {"G"}), "h.namespace := dbms_debug.namespace_pkg_body"));
    CHECK(Has(PackageValuesBlock("ACME", "PKG", true, {"G"}), "dbms_debug.get_value('G', h, v, null)"));
    const auto v = ParseValues({"V_SUM", "Mixed", "BAD"}, {std::string("0\x1f" "42"), std::string("32\x1f"), std::string("3\x1f")});
    CHECK(v.size() == 3 && v[0].value == "42" && v[0].Readable() && v[1].Readable() && v[1].Shown() == "(NULL)");
    CHECK(!v[2].Readable());
    CHECK(Has(SetValueBlock(0, "v := 'it''s';"), "dbms_debug.set_value(0, 'v := ''it''''s'';')"));
    CHECK(Has(OutputBlock(), "dbms_debug.execute(") && Has(OutputBlock(), "dbms_output.get_lines(l, n)"));
    CHECK(SplitLines("a\n\nb\n") == std::vector<std::string>({"a", "", "b"}));
}

// Issue #77: conditions evaluated with the stop's values put in, and kept with the breakpoint.
TEST(DebuggerConditionsTakeTheValues) {
    const std::wstring c = L"v_total > 5 AND r.kind = 'x' AND NOT v_flag AND TRUNC(d) < SYSDATE AND \"Mixed\" IS NULL";
    const auto names = ConditionNames(c);
    CHECK(names == std::vector<std::string>({"V_TOTAL", "R.KIND", "V_FLAG", "D", "SYSDATE", "Mixed"}));
    std::vector<Variable> values = {{"V_TOTAL", "6", 0}, {"R.KIND", "it's", 0}, {"V_FLAG", "FALSE", 0},
                                    {"D", "2024-02-29", 0}, {"SYSDATE", "", 3}, {"Mixed", "", 32}};
    CHECK(SubstituteCondition(c, values) ==
          L"6 > 5 AND 'it''s' = 'x' AND NOT FALSE AND TRUNC('2024-02-29') < SYSDATE AND NULL IS NULL");
    CHECK(Has(ConditionBlock(L"6 > 5"), ":o1 := case when (6 > 5) then 'Y' when not (6 > 5) then 'N' else 'U' end;"));
    CHECK(SubstituteCondition(L"i = -1.5e3", {{"I", "-1.5E3", 0}}) == L"-1.5E3 = -1.5e3");

    ObjectBreakpoints o{L"{p}", "ACME", "PKG", ObjectType::Package, true, {7, 12}, {}};
    o.options[12] = {L"v_total > 5\tand x = 'a\\b'", 3};
    o.options[99] = {L"not a breakpoint line", 2};  // dropped: no breakpoint there
    const auto back = LoadBreakpoints(SaveBreakpoints({o}));
    CHECK(back.size() == 1 && back[0].lines == std::vector<int>({7, 12}) && back[0].options.size() == 1);
    if (back.size() == 1 && back[0].options.count(12)) {
        CHECK(back[0].options.at(12).condition == L"v_total > 5\tand x = 'a\\b'");
        CHECK_EQ(back[0].options.at(12).hitCount, 3);
    }
    // A save from before issue #77 still loads.
    CHECK(LoadBreakpoints(L"{p}\tACME\tP\t5\t0\t3,4\n").size() == 1);
}

// Issue #78: declared types, and the TYPE declarations they name.
TEST(DebuggerReadsDeclaredTypes) {
    const std::wstring src =
        L"PROCEDURE p(p_in IN OUT NOCOPY t_rec, p_n NUMBER DEFAULT 1) IS\n"
        L"  TYPE t_rec IS RECORD (a NUMBER(5) NOT NULL := 0, b VARCHAR2(10), c emp%ROWTYPE);\n"
        L"  TYPE t_tab IS TABLE OF t_rec INDEX BY PLS_INTEGER;\n"
        L"  TYPE t_keys IS TABLE OF NUMBER INDEX BY VARCHAR2(30);\n"
        L"  TYPE t_va IS VARRAY(10) OF VARCHAR2(5);\n"
        L"  TYPE t_nt IS TABLE OF pkg.t_x;\n"
        L"  v_ts TIMESTAMP WITH TIME ZONE;\n"
        L"  c_max CONSTANT PLS_INTEGER := 10;\n"
        L"  r emp%ROWTYPE;\n"
        L"BEGIN\n"
        L"  NULL;\n"
        L"END;";
    const Scope s = ScopeAt(src, 11);
    auto type = [&](const char* n) { return s.types.count(n) ? s.types.at(n) : std::string("(none)"); };
    CHECK_EQ(type("P_IN"), std::string("T_REC"));
    CHECK_EQ(type("P_N"), std::string("NUMBER"));
    CHECK_EQ(type("V_TS"), std::string("TIMESTAMP WITH TIME ZONE"));
    CHECK_EQ(type("C_MAX"), std::string("PLS_INTEGER"));
    CHECK_EQ(type("R"), std::string("EMP%ROWTYPE"));
    const auto t = LocalTypes(src);
    CHECK_EQ(t.size(), static_cast<size_t>(5));
    if (t.count("T_REC")) {
        const auto& r = t.at("T_REC");
        CHECK(r.kind == Variable::Kind::Record && r.fields.size() == 3);
        if (r.fields.size() == 3) {
            CHECK(r.fields[0] == std::make_pair(std::string("A"), std::string("NUMBER(5)")));
            CHECK(r.fields[2] == std::make_pair(std::string("C"), std::string("EMP%ROWTYPE")));
        }
    }
    if (t.count("T_TAB")) CHECK(t.at("T_TAB").indexBy && !t.at("T_TAB").stringKeys && t.at("T_TAB").element == "T_REC");
    if (t.count("T_KEYS")) CHECK(t.at("T_KEYS").stringKeys);
    if (t.count("T_VA")) CHECK(!t.at("T_VA").indexBy && t.at("T_VA").element == "VARCHAR2(5)");
    if (t.count("T_NT")) CHECK(!t.at("T_NT").indexBy && t.at("T_NT").element == "PKG.T_X");
    CHECK_EQ(ElementName("N", 0, false), std::string("N(1)"));
    CHECK_EQ(ElementName("T", 5, true), std::string("T(5)"));
    CHECK_EQ(FieldName("R", "A"), std::string("R.A"));
}
