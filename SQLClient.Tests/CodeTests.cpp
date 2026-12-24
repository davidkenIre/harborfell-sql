// Database code in git (issue #17): the layout, the extension lists, the comparison that
// decides whether a tab offers to sync, and the statements a sync runs. No server, no repo.

#include "Code.h"
#include "TestFramework.h"

using namespace sqc;
using namespace sqc::code;

TEST(CodePathsFollowTheLayout) {
    CHECK(RelativePath(L"APP_TEST", Kind::PackageBody, L"PKG", L"pkb") == L"APP_TEST\\package\\body\\PKG.pkb");
    CHECK(RelativePath(L"app", Kind::Event, L"nightly", L"sql") == L"app\\event\\nightly.sql");
    const Extensions oracle = DefaultExtensions(EngineKind::Oracle);
    auto p = ParsePath(L"APP_TEST/package/body/PKG.PKB", EngineKind::Oracle, oracle);
    CHECK(p && p->schema == L"APP_TEST" && p->name == L"PKG" && p->kind == Kind::PackageBody);
    p = ParsePath(L"APP_TEST\\Procedure\\do_it.sql", EngineKind::Oracle, oracle);  // folders in any case, .sql too
    CHECK(p && p->name == L"do_it" && p->kind == Kind::Procedure);
    CHECK(!ParsePath(L"APP_TEST\\procedure\\do_it.txt", EngineKind::Oracle, oracle));   // not a listed extension
    CHECK(!ParsePath(L"APP_TEST\\event\\e.sql", EngineKind::Oracle, oracle));         // Oracle has no events
    CHECK(!ParsePath(L"main\\procedure\\p.sql", EngineKind::Sqlite, DefaultExtensions(EngineKind::Sqlite)));
    CHECK(!ParsePath(L"README.md", EngineKind::Oracle, oracle));
    CHECK(!ParsePath(L"S\\table\\T.sql", EngineKind::Oracle, oracle));
    // The first listed extension names a new file; every one is a place to look.
    const auto candidates = CandidatePaths(L"S", Kind::PackageSpec, L"P", oracle[Kind::PackageSpec]);
    CHECK(candidates.size() == 3 && candidates[0] == L"S\\package\\spec\\P.pls" && candidates[2] == L"S\\package\\spec\\P.sql");
}

TEST(CodeFileNamesHoldAnyObjectName) {
    for (const std::wstring name : {L"PLAIN", L"A/B:C", L"100%", L"trail.", L"CON", L"x\u00E9\u4E2D", L"with space"}) {
        const std::wstring file = EncodeFileName(name);
        CHECK(file.find_first_of(L"<>:\"/\\|?*") == std::wstring::npos);
        CHECK(DecodeFileName(file) == name);
    }
    CHECK(EncodeFileName(L"PLAIN") == L"PLAIN");
    CHECK(EncodeFileName(L"CON") != L"CON");
}

TEST(CodeExtensionListsParse) {
    CHECK((ParseExtensions(L" .TRG, sql;sql  prc ") == ExtensionList{L"trg", L"sql", L"prc"}));
    CHECK(ParseExtensions(L"").empty());
    CHECK(ParseExtensions(L"*.?").empty());
    CHECK(FormatExtensions({L"pkb", L"plb", L"sql"}) == L"pkb, plb, sql");
    const Extensions oracle = DefaultExtensions(EngineKind::Oracle);
    CHECK(oracle[Kind::PackageSpec].front() == L"pls");
    CHECK(oracle[Kind::PackageBody].front() == L"pkb");
    CHECK(oracle[Kind::Trigger].front() == L"trg");
    CHECK(oracle[Kind::Event].empty());
    const Extensions mysql = DefaultExtensions(EngineKind::MySql);
    CHECK(mysql[Kind::Event] == ExtensionList{L"sql"});
    CHECK(mysql[Kind::PackageBody].empty());
    // Every code object type the engines report has a kind; tables and indexes do not.
    CHECK(KindOf(ObjectType::Package, true) == Kind::PackageBody);
    CHECK(KindOf(ObjectType::Type, false) == Kind::TypeSpec);
    CHECK(!KindOf(ObjectType::Table, false));
    CHECK(!KindOf(ObjectType::Sequence, false));
}

TEST(CodeHeadersAreFound) {
    Header h = ParseHeader(L"-- hello\nCREATE OR REPLACE EDITIONABLE PACKAGE BODY \"APP_TEST\".\"PKG\" AS", Dialect::Oracle);
    CHECK(h.found && h.kind == L"PACKAGE BODY" && h.name == L"PKG" && h.qualified && h.orReplace);
    h = ParseHeader(L"CREATE DEFINER=`root`@`%` PROCEDURE `p`(IN a INT)", Dialect::MySql);
    CHECK(h.found && h.kind == L"PROCEDURE" && h.name == L"p" && !h.qualified && !h.orReplace);
    CHECK(h.definerEnd > h.definerBegin);
    h = ParseHeader(L"CREATE VIEW IF NOT EXISTS v AS SELECT 1", Dialect::Sqlite);
    CHECK(h.found && h.kind == L"VIEW" && h.name == L"v");
    h = ParseHeader(L"create type t_point as object (x number)", Dialect::Oracle);
    CHECK(h.found && h.kind == L"TYPE" && h.name == L"t_point");
    CHECK(!ParseHeader(L"CREATE TABLE t (view_name int)", Dialect::MySql).found);
    CHECK(!ParseHeader(L"SELECT 1", Dialect::MySql).found);
}

TEST(CodeComparisonIgnoresWhatTheDatabaseRewrites) {
    // Oracle keeps the source from the object keyword on; the file has its own header,
    // terminator, line endings and trailing blanks.
    const std::wstring file = L"-- Does nothing, carefully\r\ncreate procedure app_test.do_it is   \r\nbegin\r\n  null;\r\nend;\r\n/\r\n";
    const std::wstring db = L"CREATE OR REPLACE procedure app_test.do_it is\nbegin\n  null;\nend;\n/";
    CHECK(SameCode(file, db, Dialect::Oracle));
    CHECK(SameCode(L"CREATE OR REPLACE EDITIONABLE PROCEDURE \"APP_TEST\".\"DO_IT\" is\nbegin\n  null;\nend;", db, Dialect::Oracle));
    // Code is code: a changed line, a changed comment or changed indentation all differ.
    CHECK(!SameCode(L"create procedure do_it is\nbegin\n  null; -- x\nend;\n/", db, Dialect::Oracle));
    CHECK(!SameCode(L"create procedure do_it is\nbegin\n    null;\nend;\n/", db, Dialect::Oracle));
    // A package body is not its specification.
    CHECK(!SameCode(L"create package body p as end;\n/", L"create package p as end;\n/", Dialect::Oracle));

    // MySQL: DEFINER and quoting in the server's copy (which Source wraps in DELIMITER, as
    // any routine with a semicolon in it must be), DELIMITER in the file.
    CHECK(SameCode(L"DELIMITER $$\nCREATE PROCEDURE p(IN a INT)\nBEGIN\n  SELECT a;\nEND$$\nDELIMITER ;\n",
                   L"DELIMITER $$\nCREATE DEFINER=`root`@`%` PROCEDURE `p`(IN a INT)\nBEGIN\n  SELECT a;\nEND$$\nDELIMITER ;",
                   Dialect::MySql));
    CHECK(SameCode(L"DELIMITER //\nCREATE PROCEDURE p(IN a INT)\nBEGIN\n  SELECT a;\nEND //\nDELIMITER ;\n",
                   L"DELIMITER $$\nCREATE DEFINER=`root`@`%` PROCEDURE `p`(IN a INT)\nBEGIN\n  SELECT a;\nEND$$\nDELIMITER ;",
                   Dialect::MySql));

    // A view: Oracle's DBMS_METADATA rebuilds everything before the query.
    CHECK(SameCode(L"create or replace view v as\nselect id, name from t;\n",
                   L"CREATE OR REPLACE FORCE EDITIONABLE VIEW \"S\".\"V\" (\"ID\", \"NAME\") AS \n  select id, name from t;",
                   Dialect::Oracle));
    CHECK(!SameCode(L"create view v as select id from t;", L"create view v as select name from t;", Dialect::Oracle));
}

TEST(CodeDiffShowsTheChangedLines) {
    CHECK(LineDiff(L"a\nb\nc", L"a\nb\nc", L"db", L"git").empty());
    const std::wstring d = LineDiff(L"one\ntwo\nthree\nfour", L"one\nTWO\nthree\nfour\nfive", L"database", L"git");
    CHECK(d.find(L"--- database\n+++ git\n") == 0);
    CHECK(d.find(L"- two\n") != std::wstring::npos);
    CHECK(d.find(L"+ TWO\n") != std::wstring::npos);
    CHECK(d.find(L"+ five\n") != std::wstring::npos);
    CHECK(d.find(L"  one\n") != std::wstring::npos);  // context
    CHECK(d.find(L"- one") == std::wstring::npos);
}

TEST(CodeDeployReplacesTheObjectInItsSchema) {
    // Oracle: OR REPLACE added, the name qualified with the schema folder.
    auto s = DeployStatements(L"create procedure do_it is\nbegin\n  null;\nend;\n/\n", Dialect::Oracle, L"APP_TEST", Kind::Procedure);
    CHECK_EQ(s.size(), 1u);
    CHECK(s[0].find(L"create OR REPLACE procedure APP_TEST.do_it is") == 0);
    // Already OR REPLACE and qualified: left alone.
    s = DeployStatements(L"CREATE OR REPLACE PACKAGE BODY other.pkg AS\nEND;\n/", Dialect::Oracle, L"APP_TEST", Kind::PackageBody);
    CHECK(s.size() == 1 && s[0].find(L"CREATE OR REPLACE PACKAGE BODY other.pkg AS") == 0);

    // MySQL routines: no OR REPLACE, so DROP first; the DELIMITER lines are not statements.
    s = DeployStatements(L"DELIMITER $$\nCREATE PROCEDURE p()\nBEGIN\n  SELECT 1;\nEND$$\nDELIMITER ;\n", Dialect::MySql, L"app",
                         Kind::Procedure);
    CHECK_EQ(s.size(), 2u);
    CHECK(s[0] == L"DROP PROCEDURE IF EXISTS app.p");
    CHECK(s[1].find(L"CREATE PROCEDURE app.p()") == 0);
    CHECK(s[1].find(L"SELECT 1;") != std::wstring::npos);
    // A file that drops first itself is not given a second DROP.
    s = DeployStatements(L"DROP TRIGGER IF EXISTS app.t;\nCREATE TRIGGER app.t BEFORE INSERT ON x FOR EACH ROW SET NEW.a = 1;",
                         Dialect::MySql, L"app", Kind::Trigger);
    CHECK_EQ(s.size(), 2u);
    // MySQL views can replace.
    s = DeployStatements(L"CREATE VIEW v AS SELECT 1;", Dialect::MySql, L"app", Kind::View);
    CHECK(s.size() == 1 && s[0] == L"CREATE OR REPLACE VIEW app.v AS SELECT 1");

    // SQLite: DROP first, and "main" needs no qualifying.
    s = DeployStatements(L"CREATE VIEW v AS SELECT 1;", Dialect::Sqlite, L"main", Kind::View);
    CHECK(s.size() == 2 && s[0] == L"DROP VIEW IF EXISTS v" && s[1] == L"CREATE VIEW v AS SELECT 1");
}

TEST(CodeDefinerIsStripped) {
    CHECK(StripDefiner(L"CREATE ALGORITHM=UNDEFINED DEFINER=`root`@`%` SQL SECURITY DEFINER VIEW `v` AS select 1") ==
          L"CREATE ALGORITHM=UNDEFINED SQL SECURITY DEFINER VIEW `v` AS select 1");
    CHECK(StripDefiner(L"CREATE DEFINER = CURRENT_USER PROCEDURE p() SELECT 1") == L"CREATE PROCEDURE p() SELECT 1");
    CHECK(StripDefiner(L"CREATE PROCEDURE p() SELECT 1") == L"CREATE PROCEDURE p() SELECT 1");
}

TEST(CodeIdentifiersAreQuotedOnlyWhenNeeded) {
    CHECK(Identifier(L"APP_TEST", Dialect::Oracle) == L"APP_TEST");
    CHECK(Identifier(L"app_test", Dialect::Oracle) == L"\"app_test\"");  // lower case is a quoted name in Oracle
    CHECK(Identifier(L"app", Dialect::MySql) == L"app");
    CHECK(Identifier(L"my app", Dialect::MySql) == L"`my app`");
    CHECK(Identifier(L"select", Dialect::Sqlite) == L"\"select\"");
}

// Issue #28: the Database export page's comparison of a fresh export with the branch.
TEST(CodeExportComparesWithTheBranch) {
    CHECK(SameFileText("a\r\nb  \r\n\r\n", "\xEF\xBB\xBF" "a\nb\n"));  // CRLF, BOM, trailing blanks and lines
    CHECK(!SameFileText("a\n  b\n", "a\nb\n"));                         // indentation still counts
    const FileTexts exported = {
        {L"HR\\procedure\\SAME.prc", "create procedure same is\nbegin\n  null;\nend;\n"},
        {L"HR\\procedure\\DO_IT.prc", "CREATE OR REPLACE EDITIONABLE PROCEDURE \"HR\".\"DO_IT\" is\nbegin\n  null;\nend;\n"},
        {L"HR\\view\\CHANGED.vw", "create view changed as select 2 from dual;\n"},
        {L"HR\\view\\NEW_ONE.vw", "create view new_one as select 1 from dual;\n"},
    };
    const FileTexts committed = {
        {L"HR\\procedure\\SAME.prc", "create procedure same is\r\nbegin\r\n  null;\r\nend;\r\n"},
        {L"HR/procedure/do_it.prc", "create or replace procedure do_it is\nbegin\n  null;\nend;\n/\n"},  // SameCode, other case
        {L"HR\\view\\CHANGED.vw", "create view changed as select 1 from dual;\n"},
        {L"HR\\view\\DROPPED.vw", "create view dropped as select 1 from dual;\n"},
    };
    size_t same = 0;
    const auto d = CompareExport(exported, committed, Dialect::Oracle, &same);
    CHECK(same == 2);
    CHECK(d.size() == 3);
    if (d.size() == 3) {
        // Sorted by path, case ignored.
        CHECK(d[0].path == L"HR\\view\\CHANGED.vw" && d[0].state == ExportDifference::State::Changed);
        CHECK(d[0].committed.find("select 1") != std::string::npos && d[0].exported.find("select 2") != std::string::npos);
        CHECK(d[1].path == L"HR\\view\\DROPPED.vw" && d[1].state == ExportDifference::State::NotInDatabase);
        CHECK(d[2].path == L"HR\\view\\NEW_ONE.vw" && d[2].state == ExportDifference::State::New);
    }
    // A changed file keeps the branch's spelling, so copying writes over it.
    const auto d2 = CompareExport({{L"HR\\view\\V.vw", "x\n"}}, {{L"HR/view/v.vw", "y\n"}}, Dialect::Oracle);
    CHECK(d2.size() == 1 && d2[0].path == L"HR/view/v.vw");
}