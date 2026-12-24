#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "Code.h"
#include "Completion.h"
#include "Find.h"
#include "Format.h"
#include "GridEdit.h"
#include "Import.h"
#include "TableDesign.h"
#include "SchemaCompare.h"
#include "Plan.h"
#include "ErDiagram.h"
#include "Mcp.h"
#include "ResultData.h"
#include "ResultExport.h"
#include "ServerOutput.h"
#include "Variables.h"
#include "ObjectActions.h"
#include "Sql.h"
#include "Text.h"
#include "TestFramework.h"
#include "TextBuffer.h"
#include "Tns.h"
#include "ValueView.h"

using namespace sqc;

namespace {

std::wstring Slice(std::wstring_view text, const Statement& s) { return std::wstring(text.substr(s.begin, s.end - s.begin)); }

std::wstring AtCaret(std::wstring_view text, size_t caret, Dialect d = Dialect::MySql) {
    uint32_t b = 0, e = 0;
    if (!StatementAtCaret(text, d, static_cast<uint32_t>(caret), b, e)) return L"<none>";
    return std::wstring(text.substr(b, e - b));
}

}  // namespace

// --- Text ---------------------------------------------------------------------------------

TEST(Utf8RoundTripsAcrossPlanes) {
    const std::wstring s = L"caf\u00E9 \u20AC \U0001F600 z";
    CHECK(Widen(Narrow(s)) == s);
    CHECK(Narrow(L"\u00E9") == "\xC3\xA9");
}

TEST(MalformedUtf8BecomesReplacementCharacter) { CHECK(Widen("a\xFF" "b") == L"a\uFFFDb"); }

TEST(CountsAreGrouped) {
    CHECK(FormatCount(0) == L"0");
    CHECK(FormatCount(16) == L"16");  // issue #26: two digits came out "1,6"
    CHECK(FormatCount(99) == L"99");
    CHECK(FormatCount(999) == L"999");
    CHECK(FormatCount(12345) == L"12,345");
    CHECK(FormatCount(1000) == L"1,000");
    CHECK(FormatCount(1234567) == L"1,234,567");
}

// --- Lexer and splitter ----------------------------------------------------------------------

TEST(KeywordTablesAreSortedForBinarySearch) { CHECK(KeywordTablesSorted()); }

TEST(KeywordsAreCaseInsensitive) {
    CHECK(IsKeyword(L"select"));
    CHECK(IsKeyword(L"SeLeCt"));
    CHECK(!IsKeyword(L"customer"));
}

TEST(SemicolonInStringDoesNotSplit) {
    const std::wstring sql = L"select 'a;b'; select \"c;d\"; select `e;f`";
    const auto parts = SplitStatements(sql, Dialect::MySql);
    CHECK_EQ(parts.size(), 3u);
    CHECK(Slice(sql, parts[0]) == L"select 'a;b'");
    CHECK(Slice(sql, parts[2]) == L"select `e;f`");
}

TEST(CommentsDoNotSplitAndLeadingCommentsAreDropped) {
    const std::wstring sql = L"-- first; not a split\nselect 1 /* ; */ ;\n# mysql comment;\nselect 2";
    const auto parts = SplitStatements(sql, Dialect::MySql);
    CHECK_EQ(parts.size(), 2u);
    CHECK(Slice(sql, parts[0]) == L"select 1 /* ; */");
    CHECK(Slice(sql, parts[1]) == L"select 2");
}

TEST(BackslashEscapedQuoteInMySqlString) {
    const std::wstring sql = L"select 'it\\'s; fine'; select 2";
    CHECK_EQ(SplitStatements(sql, Dialect::MySql).size(), 2u);
}

TEST(DelimiterDirectiveChangesTheDelimiter) {
    const std::wstring sql =
        L"DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END$$\nDELIMITER ;\nSELECT 3;";
    const auto parts = SplitStatements(sql, Dialect::MySql);
    CHECK_EQ(parts.size(), 2u);
    CHECK(Slice(sql, parts[0]) == L"CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END");
    CHECK(Slice(sql, parts[1]) == L"SELECT 3");
}

TEST(SqliteTriggerBodyKeepsItsSemicolons) {
    const std::wstring sql =
        L"CREATE TRIGGER t AFTER INSERT ON a BEGIN UPDATE b SET n = n + 1; DELETE FROM c; END; SELECT 1;";
    const auto parts = SplitStatements(sql, Dialect::Sqlite);
    CHECK_EQ(parts.size(), 2u);
    CHECK(Slice(sql, parts[1]) == L"SELECT 1");
}

TEST(SqliteDoubleQuotesAreIdentifiers) {
    const auto tokens = Lex(L"select \"x\"", Dialect::Sqlite);
    CHECK(tokens.back().kind == TokenKind::Quoted);
    CHECK(Lex(L"select \"x\"", Dialect::MySql).back().kind == TokenKind::String);
}

TEST(MySqlDoubleDashNeedsASpace) {
    // "a--1" is a minus a minus in MySQL, not a comment.
    const auto parts = SplitStatements(L"select 5--1; select 2", Dialect::MySql);
    CHECK_EQ(parts.size(), 2u);
}

TEST(FunctionsNeedAParenthesis) {
    const auto tokens = Lex(L"count(x) count", Dialect::MySql);
    CHECK(tokens[0].kind == TokenKind::Function);
    CHECK(tokens.back().kind == TokenKind::Identifier);
}

TEST(CaretPicksTheStatementItIsIn) {
    const std::wstring sql = L"select 1;\nselect 2;\nselect 3;";
    CHECK(AtCaret(sql, 0) == L"select 1");
    CHECK(AtCaret(sql, sql.find(L"2")) == L"select 2");
    CHECK(AtCaret(sql, sql.size()) == L"select 3");  // just after the last ";"
}

TEST(CaretTreatsBlankLinesAsStatementEnds) {
    // Toad's F9: no semicolons, just a blank line between queries.
    const std::wstring sql = L"select *\nfrom a\n\nselect *\nfrom b\n";
    CHECK(AtCaret(sql, 3) == L"select *\nfrom a");
    CHECK(AtCaret(sql, sql.find(L"from b")) == L"select *\nfrom b");
}

TEST(BlankLineInsideAStringIsNotABreak) {
    const std::wstring sql = L"select 'a\n\nb'";
    CHECK(AtCaret(sql, 2) == sql);
}

TEST(StatementsAreClassified) {
    CHECK(Classify(L"  select 1") == StatementKind::Query);
    CHECK(Classify(L"(select 1) union (select 2)") == StatementKind::Query);
    CHECK(Classify(L"-- note\nupdate t set a=1") == StatementKind::Dml);
    CHECK(Classify(L"with x as (select 1) delete from t") == StatementKind::Dml);
    CHECK(Classify(L"with x as (select 1) select * from x") == StatementKind::Query);
    CHECK(Classify(L"DROP TABLE t") == StatementKind::Ddl);
    CHECK(Classify(L"commit") == StatementKind::Transaction);
    CHECK(IsModifying(Classify(L"truncate t")));
    CHECK(!IsModifying(Classify(L"show tables")));
}

TEST(IdentifiersAreQuotedPerDialect) {
    CHECK(QuoteIdentifier(L"a`b", Dialect::MySql) == L"`a``b`");
    CHECK(QuoteIdentifier(L"a\"b", Dialect::Sqlite) == L"\"a\"\"b\"");
}

// --- TextBuffer ----------------------------------------------------------------------------

TEST(InsertAndGetText) {
    TextBuffer b;
    b.Insert(L"select 1\r\nfrom t");
    CHECK_EQ(b.LineCount(), 2);
    CHECK(b.GetText() == L"select 1\nfrom t");
    CHECK(b.caret == (TextPos{1, 6}));
}

TEST(NewLineKeepsIndentation) {
    TextBuffer b;
    b.SetText(L"    select");
    b.MoveDocEnd(false);
    b.NewLine();
    CHECK(b.Line(1) == L"    ");
    CHECK(b.caret == (TextPos{1, 4}));
}

TEST(TypingUndoesOneWordAtATime) {
    TextBuffer b;
    for (wchar_t c : std::wstring(L"select now"))
        b.InsertChar(c);
    CHECK(b.GetText() == L"select now");
    // A space starts a new step, so the step is " now", then "select".
    CHECK(b.Undo());
    CHECK(b.GetText() == L"select");
    CHECK(b.Undo());
    CHECK(b.GetText() == L"");
    CHECK(b.Redo());
    CHECK(b.GetText() == L"select");
}

TEST(BackspaceInIndentStepsToTabStop) {
    TextBuffer b;
    b.SetText(L"        x");
    b.MoveTo({0, 8}, false);
    b.Backspace(false);
    CHECK(b.Line(0) == L"    x");
}

TEST(BackspaceJoinsLines) {
    TextBuffer b;
    b.SetText(L"ab\ncd");
    b.MoveTo({1, 0}, false);
    b.Backspace(false);
    CHECK(b.GetText() == L"abcd");
    CHECK(b.caret == (TextPos{0, 2}));
}

TEST(WordMovementAndDeletion) {
    TextBuffer b;
    b.SetText(L"select  customer_id, name");
    b.MoveDocEnd(false);
    b.MoveLeft(true, false);
    CHECK(b.caret.col == 21);
    b.Backspace(true);
    CHECK(b.GetText() == L"select  customer_idname");
}

TEST(IndentAndUnindentABlock) {
    TextBuffer b;
    b.SetText(L"a\nb\nc");
    b.Select({0, 0}, {2, 0});  // ends at column 0 of line 2: lines 0-1 only
    b.Indent();
    CHECK(b.GetText() == L"    a\n    b\nc");
    b.Unindent();
    CHECK(b.GetText() == L"a\nb\nc");
    CHECK(b.Undo());
    CHECK(b.GetText() == L"    a\n    b\nc");
}

TEST(ToggleCommentAddsAndRemoves) {
    TextBuffer b;
    b.SetText(L"  select 1\n  from t");
    b.SelectAll();
    b.ToggleComment(L"-- ");
    CHECK(b.GetText() == L"  -- select 1\n  -- from t");
    b.SelectAll();
    b.ToggleComment(L"-- ");
    CHECK(b.GetText() == L"  select 1\n  from t");
}

TEST(OffsetsMatchGetText) {
    TextBuffer b;
    b.SetText(L"ab\ncde\nf");
    CHECK_EQ(b.OffsetOf({1, 2}), 5u);
    CHECK(b.PosOf(5) == (TextPos{1, 2}));
    CHECK(b.PosOf(7) == (TextPos{2, 0}));
}

TEST(ModifiedTracksSave) {
    TextBuffer b;
    b.SetText(L"x");
    CHECK(!b.Modified());
    b.InsertChar(L'y');
    CHECK(b.Modified());
    b.MarkSaved();
    CHECK(!b.Modified());
}

// --- ResultData ------------------------------------------------------------------------------

TEST(TsvAndCsvFormatting) {
    ResultData d;
    d.columns = {{"id", "INT", true}, {"name", "VARCHAR", false}};
    d.rows = {{{"1", false}, {"a,b", false}}, {{"2", false}, {"", true}}, {{"3", false}, {"say \"hi\"\nthere", false}}};
    CHECK(ToTsv(d, {0, 0, 1, 1}, true) == L"id\tname\r\n1\ta,b\r\n2\t");
    CHECK(ToCsv(d, true) == "id,name\r\n1,\"a,b\"\r\n2,\r\n3,\"say \"\"hi\"\"\nthere\"\r\n");
    CHECK(SqlLiteral({"O'Brien", false}, false) == "'O''Brien'");
    CHECK(SqlLiteral({"", true}, false) == "NULL");
}

// Issue #104: Run script's text output. Numbers right, text left, NULL blank, line breaks
// flattened, long values cut, and the row cap honoured.
TEST(ResultsPrintAsTextTables) {
    ResultData d;
    d.columns = {{"id", "INT", true}, {"name", "VARCHAR", false}, {"n", "INT", true}};
    d.rows = {{{"1", false}, {"alpha", false}, {"", true}},
              {{"200", false}, {"a\nb", false}, {"7", false}},
              {{"3", false}, {"abcdefghijkl", false}, {"8", false}}};
    const auto t = TextTable(d, 10, 8);
    CHECK(t.size() == 5);
    CHECK(t[0] == L" id name     n");
    CHECK(t[1] == L"--- -------- -");
    CHECK(t[2] == L"  1 alpha");
    CHECK(t[3] == L"200 a b      7");
    CHECK(t[4] == L"  3 abcde... 8");
    CHECK(TextTable(d, 1).size() == 3);
}

// Issue #95: two schemas compared, parts matched by what they are, not what they are called.
TEST(SchemaCompareMatchesPartsByWhatTheyAre) {
    using namespace sqc::compare;
    using sqc::Dialect;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    auto col = [](std::string name, std::string type, bool nullable = true, bool key = false) {
        Column c;
        c.name = c.original = std::move(name);
        c.type = std::move(type);
        c.nullable = nullable;
        c.key = key;
        return c;
    };
    Table src;
    src.schema = "DEV";
    src.name = "ORDERS";
    src.columns = {col("ID", "NUMBER(10)", false, true), col("QTY", "NUMBER(10)", false), col("NOTE", "VARCHAR2(40)")};
    src.indexes = {{"ORDERS_QTY_IX", "QTY", false, false, "ORDERS_QTY_IX"}};
    src.checks = {{"ORDERS_QTY_CK", "QTY > 0", "ORDERS_QTY_CK", true}};
    src.foreignKeys = {{"ORDERS_CUST_FK", "QTY", "DEV.CUSTOMERS", "ID", "", "ORDERS_CUST_FK"}};
    Table tgt = src;
    tgt.schema = "LIVE";
    tgt.columns = {col("ID", "NUMBER(10)", false, true), col("QTY", "NUMBER", true)};
    tgt.indexes = {{"SYS_IX1", "\"QTY\"", false, false, "SYS_IX1"}};       // the same index, its own name
    tgt.checks = {{"SYS_C0042", "(\"QTY\">0)", "SYS_C0042", true}};      // the same check, written by Oracle
    tgt.foreignKeys = {{"SYS_C0043", "QTY", "LIVE.CUSTOMERS", "ID", "", "SYS_C0043"}};
    Table customers;
    customers.schema = "DEV";
    customers.name = "CUSTOMERS";
    customers.columns = {col("ID", "NUMBER(10)", false, true)};
    Table liveCustomers = customers, gone = customers;
    liveCustomers.schema = gone.schema = "LIVE";
    gone.name = "OLD_STUFF";
    Table fresh = customers;
    fresh.name = "INVOICES";
    fresh.foreignKeys = {{"INV_CUST_FK", "ID", "DEV.CUSTOMERS", "ID", "", "INV_CUST_FK"}};
    const auto entries = Compare({src, customers, fresh}, {tgt, liveCustomers, gone}, "LIVE", Dialect::Oracle);
    CHECK_EQ(entries.size(), 4u);
    CHECK(entries[0].name == "CUSTOMERS" && entries[0].status == Status::Same);
    CHECK(entries[1].name == "INVOICES" && entries[1].status == Status::OnlySource);
    // Created in the target schema, referring to the target's own CUSTOMERS.
    CHECK(entries[1].statements[0].find("\"LIVE\".\"INVOICES\"") != std::string::npos);
    CHECK(entries[1].statements[0].find("REFERENCES \"CUSTOMERS\"") != std::string::npos);
    CHECK(entries[2].name == "OLD_STUFF" && entries[2].status == Status::OnlyTarget && entries[2].statements.empty());
    CHECK(entries[2].dropSql == "DROP TABLE \"LIVE\".\"OLD_STUFF\"");
    const Entry& orders = entries[3];
    CHECK(orders.status == Status::Differs && orders.error.empty());
    std::string all;
    for (const auto& s : orders.statements) all += s + "\n";
    // The column changes, and nothing else: no index, check or key dropped and remade.
    CHECK(all.find("MODIFY") != std::string::npos && all.find("\"NOTE\"") != std::string::npos);
    CHECK(all.find("DROP") == std::string::npos && all.find("INDEX") == std::string::npos && all.find("CHECK") == std::string::npos);
    CHECK(all.find("FOREIGN") == std::string::npos);
    CHECK(orders.differences.size() == 2);
    // The script runs nothing: the drop is commented out.
    const std::string script = Script(entries, "DEV", "LIVE", Dialect::Oracle);
    CHECK(script.find("-- DROP TABLE \"LIVE\".\"OLD_STUFF\";") != std::string::npos);
    CHECK(script.find("\nDROP") == std::string::npos);
    // MySQL 8 shows int, 5.7 int(11): the same type. tinyint(1) is not tinyint.
    CHECK(NormaliseType("int(11) unsigned", Dialect::MySql) == NormaliseType("INT UNSIGNED", Dialect::MySql));
    CHECK(NormaliseType("tinyint(1)", Dialect::MySql) != NormaliseType("tinyint", Dialect::MySql));
    CHECK(NormaliseType("NUMBER(10)", Dialect::Oracle) != NormaliseType("NUMBER", Dialect::Oracle));
    // Line diff: shared lines pair up, the rest stand alone.
    const auto d = DiffLines({"a", "b", "c"}, {"a", "c", "d"});
    CHECK(d.size() == 4 && d[0] == std::make_pair(0, 0) && d[1] == std::make_pair(1, -1) && d[2] == std::make_pair(2, 1) &&
          d[3] == std::make_pair(-1, 2));
}

// Issue #111: a schema's tables against their files in the git folder.
TEST(SchemaCompareWithGitFolderFiles) {
    using namespace sqc::compare;
    using sqc::Dialect;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    auto col = [](std::string name, std::string type, bool nullable = true, bool key = false) {
        Column c;
        c.name = c.original = std::move(name);
        c.type = std::move(type);
        c.nullable = nullable;
        c.key = key;
        return c;
    };
    Table orders;
    orders.schema = "DEV";
    orders.name = "ORDERS";
    orders.columns = {col("ID", "NUMBER(10)", false, true), col("CUST", "NUMBER(10)")};
    orders.foreignKeys = {{"ORDERS_CUST_FK", "CUST", "DEV.CUSTOMERS", "ID", "", "ORDERS_CUST_FK"}};
    Table customers;
    customers.schema = "DEV";
    customers.name = "CUSTOMERS";
    customers.columns = {col("ID", "NUMBER(10)", false, true)};
    Table notes = customers;
    notes.name = "NOTES";

    // The file names neither the schema nor the schema of a table of its own it refers to, so a
    // file committed from DEV is the same file for LIVE.
    const std::string file = TableFile(orders, Dialect::Oracle);
    CHECK(file.find("\"DEV\"") == std::string::npos && file.find("DEV.") == std::string::npos);
    CHECK(file.find("CREATE TABLE \"ORDERS\"") != std::string::npos);
    CHECK(file.find("REFERENCES \"CUSTOMERS\"") != std::string::npos);
    Table live = orders;
    live.schema = "LIVE";
    live.foreignKeys[0].refTable = "LIVE.CUSTOMERS";
    CHECK(TableFile(live, Dialect::Oracle) == file);

    // As committed: CRLF and a BOM, which don't count. CUSTOMERS' file has a column the table
    // lacks; OLD_STUFF has a file and no table; NOTES has a table and no file.
    std::string crlf = "\xEF\xBB\xBF";
    for (char c : file) crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
    std::string changed = TableFile(customers, Dialect::Oracle);
    changed.insert(changed.find("NOT NULL") + 8, ",\n  \"EXTRA\" NUMBER");
    const std::map<std::string, std::string> files = {
        {"orders", crlf}, {"CUSTOMERS", changed}, {"OLD_STUFF", "CREATE TABLE OLD_STUFF (ID NUMBER);\n"}};
    const auto entries = CompareWithFiles({orders, customers, notes}, files, Dialect::Oracle);
    CHECK_EQ(entries.size(), 4u);
    CHECK(entries[0].name == "CUSTOMERS" && entries[0].status == Status::Differs);
    CHECK(entries[0].differences.size() == 1 && entries[0].differences[0].find("1 line") != std::string::npos);
    CHECK(entries[0].statements.empty());  // never a script from a file
    CHECK(entries[1].name == "NOTES" && entries[1].status == Status::OnlySource && entries[1].targetDdl.empty());
    CHECK(entries[2].name == "OLD_STUFF" && entries[2].status == Status::OnlyTarget && entries[2].sourceDdl.empty());
    CHECK(entries[3].name == "ORDERS" && entries[3].status == Status::Same);
    CHECK(entries[3].targetDdl.find('\r') == std::string::npos);  // shown without the CRs

    // The layout: <SCHEMA>\table\<NAME>.sql, and nothing else is a table's file.
    using namespace sqc::code;
    CHECK(TablePath(L"DEV", L"ORDERS") == L"DEV\\table\\ORDERS.sql");
    CHECK(TablePath(L"DEV", L"A/B") == L"DEV\\table\\A%2FB.sql");
    const auto p = ParseTablePath(L"DEV/table/A%2FB.SQL");
    CHECK(p && p->schema == L"DEV" && p->name == L"A/B");
    CHECK(!ParseTablePath(L"DEV\\view\\V.sql"));
    CHECK(!ParseTablePath(L"DEV\\table\\T.txt"));
    CHECK(!ParseTablePath(L"_Scripts\\table\\T.sql"));
    CHECK(!ParseTablePath(L"DEV\\table\\sub\\T.sql"));
    // Not code: no code tab, deploy or sync ever takes a table's file for one.
    CHECK(!ParsePath(L"DEV\\table\\ORDERS.sql", sqc::EngineKind::Oracle, DefaultExtensions(sqc::EngineKind::Oracle)));
}

// Issue #85: which results can be edited, and the SQL that saves the edits.
TEST(TableDesignWritesDdl) {  // issue #90
    using namespace sqc::design;
    using sqc::Dialect;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    auto col = [](std::string name, std::string type, bool nullable = true, bool key = false, std::string def = {}) {
        Column c;
        c.name = c.original = std::move(name);
        c.type = std::move(type);
        c.nullable = nullable;
        c.key = key;
        c.defaultValue = std::move(def);
        return c;
    };
    // A new table, as each engine writes it.
    Table t;
    t.schema = "shop";
    t.name = "orders";
    t.columns = {col("id", "INT", false, true), col("placed", "DATE", false, false, "CURRENT_DATE"), col("note", "VARCHAR(100)")};
    for (auto& c : t.columns) c.original.clear();
    t.columns[2].comment = "it's free text";
    t.indexes = {{"", "placed DESC, note", false, false, ""}};
    t.checks = {{"", "id > 0", "", false}};
    t.foreignKeys = {{"fk_cust", "note", "customers", "name", "cascade", ""}};
    Script m = Create(t, Dialect::MySql);
    CHECK(m.error.empty() && m.statements.size() == 2);
    CHECK(m.statements[0] ==
          "CREATE TABLE `shop`.`orders` (\n    `id` INT NOT NULL,\n    `placed` DATE NOT NULL DEFAULT CURRENT_DATE,\n"
          "    `note` VARCHAR(100) NULL COMMENT 'it''s free text',\n    PRIMARY KEY (`id`),\n"
          "    CONSTRAINT `fk_cust` FOREIGN KEY (`note`) REFERENCES `customers` (`name`) ON DELETE CASCADE,\n    CHECK (id > 0)\n)");
    CHECK(m.statements[1] == "CREATE INDEX `orders_placed_ix` ON `shop`.`orders` (`placed` DESC, `note`)");
    Script o = Create(t, Dialect::Oracle);
    CHECK(o.statements[0].find("\"ID\" INT NOT NULL") != std::string::npos && o.statements[0].find("\"PLACED\" DATE DEFAULT CURRENT_DATE NOT NULL") != std::string::npos);
    CHECK(o.statements[1] == "CREATE INDEX \"shop\".\"ORDERS_PLACED_IX\" ON \"shop\".\"ORDERS\" (\"PLACED\" DESC, \"NOTE\")");
    CHECK(o.statements.back() == "COMMENT ON COLUMN \"shop\".\"ORDERS\".\"NOTE\" IS 'it''s free text'");
    t.schema = "main";
    Script s = Create(t, Dialect::Sqlite);
    CHECK(s.statements[0].find("CREATE TABLE \"orders\" (") == 0 && s.statements[0].find("\"placed\" DATE NOT NULL DEFAULT CURRENT_DATE") != std::string::npos);
    CHECK(s.statements[1] == "CREATE INDEX \"orders_placed_ix\" ON \"orders\" (\"placed\" DESC, \"note\")");
    t.columns[1].name.clear();
    CHECK(!Create(t, Dialect::MySql).error.empty());

    // Changes on MySQL: only what changed, in an order that works.
    Table before;
    before.schema = "shop";
    before.name = "items";
    before.columns = {col("id", "int", false, true), col("name", "varchar(20)"), col("qty", "int", true, false, "0"), col("old", "text")};
    before.indexes = {{"ix_name", "name", false, false, "ix_name"}};
    Table after = before;
    after.columns[1].name = "title";                                  // renamed only
    after.columns[2].type = "bigint";                                 // changed
    after.columns.erase(after.columns.begin() + 3);                   // dropped
    after.columns.insert(after.columns.begin() + 1, col("sku", "varchar(10)", false));  // new, second
    after.columns[1].original.clear();
    after.indexes[0].unique = true;                                   // remade
    after.comment = "stock";
    Script a = Alter(before, after, Dialect::MySql);
    const std::vector<std::string> want = {
        "DROP INDEX `ix_name` ON `shop`.`items`",
        "ALTER TABLE `shop`.`items` DROP COLUMN `old`",
        "ALTER TABLE `shop`.`items` ADD COLUMN `sku` varchar(10) NOT NULL AFTER `id`",
        "ALTER TABLE `shop`.`items` RENAME COLUMN `name` TO `title`",
        "ALTER TABLE `shop`.`items` MODIFY COLUMN `qty` bigint NULL DEFAULT 0",
        "CREATE UNIQUE INDEX `ix_name` ON `shop`.`items` (`title`)",
        "ALTER TABLE `shop`.`items` COMMENT = 'stock'"};
    CHECK(a.error.empty());
    CHECK(a.statements == want);
    CHECK(Alter(before, before, Dialect::MySql).error == "Nothing has changed.");
    Table keyed = before;
    keyed.columns[1].key = true;
    CHECK((Alter(before, keyed, Dialect::MySql).statements ==
           std::vector<std::string>{"ALTER TABLE `shop`.`items` DROP PRIMARY KEY", "ALTER TABLE `shop`.`items` ADD PRIMARY KEY (`id`, `name`)"}));

    // Oracle: MODIFY says only what changed (restating NOT NULL is an error there).
    Table ob;
    ob.schema = "APP";
    ob.name = "ITEMS";
    ob.columns = {col("ID", "NUMBER(10)", false, true), col("NAME", "VARCHAR2(20)")};
    Table oa = ob;
    oa.columns[1].nullable = false;
    oa.columns[1].comment = "the name";
    oa.columns.push_back(col("qty", "NUMBER", true, false, "0"));
    oa.columns.back().original.clear();
    oa.checks = {{"ck_qty", "qty >= 0", "", false}};
    const auto ox = Alter(ob, oa, Dialect::Oracle).statements;
    CHECK((ox == std::vector<std::string>{"ALTER TABLE \"APP\".\"ITEMS\" MODIFY (\"NAME\" NOT NULL)",
                                           "COMMENT ON COLUMN \"APP\".\"ITEMS\".\"NAME\" IS 'the name'",
                                           "ALTER TABLE \"APP\".\"ITEMS\" ADD (\"QTY\" NUMBER DEFAULT 0)",
                                           "ALTER TABLE \"APP\".\"ITEMS\" ADD CONSTRAINT \"CK_QTY\" CHECK (qty >= 0)"}));

    // SQLite: in place where it can, a rebuild where it cannot.
    Table sb;
    sb.schema = "main";
    sb.name = "t";
    sb.columns = {col("id", "INTEGER", false, true), col("v", "TEXT")};
    sb.indexes = {{"ix_v", "v", false, false, "ix_v"}, {"sqlite_autoindex_t_1", "v", true, true, "sqlite_autoindex_t_1"}};
    sb.triggers = {"CREATE TRIGGER tr AFTER INSERT ON t BEGIN SELECT 1; END"};
    Table sa = sb;
    sa.columns.push_back(col("n", "INTEGER", true, false, "5"));
    sa.columns.back().original.clear();
    sa.columns[1].name = "val";
    const Script inPlace = Alter(sb, sa, Dialect::Sqlite);
    CHECK(!inPlace.rebuild);
    CHECK((inPlace.statements == std::vector<std::string>{"ALTER TABLE \"t\" RENAME COLUMN \"v\" TO \"val\"",
                                                         "ALTER TABLE \"t\" ADD COLUMN \"n\" INTEGER DEFAULT 5"}));
    sa.columns[2].nullable = false;
    sa.columns[2].defaultValue.clear();  // NOT NULL without a default: not by ADD COLUMN
    const Script rb = Alter(sb, sa, Dialect::Sqlite);
    CHECK(rb.rebuild && rb.error.empty());
    CHECK(rb.outsideTransaction && rb.statements[0] == "PRAGMA foreign_keys = OFF" && rb.statements[1] == "BEGIN" && rb.statements.back() == "PRAGMA foreign_keys = ON");
    CHECK(std::find(rb.statements.begin(), rb.statements.end(), "ALTER TABLE \"t__rebuild\" RENAME TO \"t\"") != rb.statements.end());
    CHECK(std::find(rb.statements.begin(), rb.statements.end(), "INSERT INTO \"t__rebuild\" (\"id\", \"val\")\nSELECT \"id\", \"v\" FROM \"t\"") !=
          rb.statements.end());
    CHECK(std::find(rb.statements.begin(), rb.statements.end(), sb.triggers[0]) != rb.statements.end());
    const auto create = std::find_if(rb.statements.begin(), rb.statements.end(), [](const std::string& x) { return x.rfind("CREATE TABLE", 0) == 0; });
    CHECK(create != rb.statements.end() && create->find("UNIQUE (\"val\")") != std::string::npos && create->find("PRIMARY KEY (\"id\")") != std::string::npos);
    sb.unsupported = "AUTOINCREMENT";
    CHECK(Alter(sb, sa, Dialect::Sqlite).error.find("AUTOINCREMENT") != std::string::npos);

    // Reading SQLite's CREATE.
    const std::string ddl = "CREATE TABLE \"p\" (id INTEGER PRIMARY KEY, price REAL CHECK (price > 0), note TEXT DEFAULT 'check (x)',\n"
                            "  CONSTRAINT \"ck note\" CHECK (length(note) < 10)) WITHOUT ROWID";
    const auto checks = SqliteChecks(ddl);
    CHECK(checks.size() == 2 && checks[0].expression == "price > 0" && checks[0].name.empty() && checks[1].name == "ck note" &&
          checks[1].expression == "length(note) < 10");
    CHECK(SqliteOptions(ddl) == "WITHOUT ROWID");
    CHECK(SqliteUnsupported(ddl).empty());
    CHECK(SqliteUnsupported("CREATE TABLE a (id INTEGER PRIMARY KEY AUTOINCREMENT, b TEXT COLLATE NOCASE)") == "AUTOINCREMENT and a COLLATE");

    // Defaults from MySQL's catalog, as SQL.
    sqc::ColumnInfo ci;
    ci.type = "varchar(10)";
    ci.defaultIsNull = false;
    ci.defaultValue = "it's";
    CHECK(DefaultFromCatalog(ci, Dialect::MySql) == "'it''s'");
    ci.defaultValue = "'quoted'";  // MariaDB
    CHECK(DefaultFromCatalog(ci, Dialect::MySql) == "'quoted'");
    ci.type = "int";
    ci.defaultValue = "7";
    CHECK(DefaultFromCatalog(ci, Dialect::MySql) == "7");
    ci.extra = "DEFAULT_GENERATED";
    ci.defaultValue = "(rand() * 10)";
    CHECK(DefaultFromCatalog(ci, Dialect::MySql) == "((rand() * 10))");
    ci.defaultIsNull = true;
    CHECK(DefaultFromCatalog(ci, Dialect::MySql).empty());
    // The table's comment (issue #127): a row or none, and NULL is none.
    CHECK(TableCommentQuery("main", "t", Dialect::Sqlite).empty());
    CHECK(TableCommentQuery("shop", "t", Dialect::MySql).find("TABLE_COMMENT") != std::string::npos);
    {
        Table tc;
        tc.comment = "stale";
        ReadTableComment(tc, {});
        CHECK(tc.comment.empty());
        sqc::Row r(1);
        r[0].text = "what it holds";
        ReadTableComment(tc, {r});
        CHECK(tc.comment == "what it holds");
        r[0].null = true;
        ReadTableComment(tc, {r});
        CHECK(tc.comment.empty());
    }
    CHECK(Name("order_id", Dialect::Oracle) == "\"ORDER_ID\"" && Name("MixedCase", Dialect::Oracle) == "\"MixedCase\"");
    CHECK(NameList("a, lower(b), c DESC", Dialect::Sqlite) == "\"a\", lower(b), \"c\" DESC");
}
TEST(ImportReadsCsvAndExcel) {  // issue #91
    using namespace sqc::import;
    using sqc::Dialect;
    CHECK(DetectDelimiter("a;b;c\n1;2;3\n") == ';');
    CHECK(DetectDelimiter("a,b\n1,2\n") == ',');
    CHECK(DetectDelimiter("a\tb\n1\t2\n") == '\t');
    Table t = ParseCsv("\xEF\xBB\xBFid,name,note\r\n1,\"Pear, green\",\"said \"\"hi\"\"\nthen\"\r\n2,Plum\r\n\r\n", ',', true);
    CHECK(t.header.size() == 3 && t.header[1] == "name");
    CHECK(t.rows.size() == 2 && t.rows[0][1] == "Pear, green" && t.rows[0][2] == "said \"hi\"\nthen" && t.rows[1][2].empty());
    Table n = ParseCsv("1,2\n3,4\n", ',', false);
    CHECK(n.header[0] == "Column1" && n.rows.size() == 2);

    std::string iso;
    CHECK(ToIsoDate("2024-03-01", DateOrder::Iso, iso) && iso == "2024-03-01");
    CHECK(ToIsoDate("2024-03-01T14:30:05.123", DateOrder::Iso, iso) && iso == "2024-03-01 14:30:05");
    CHECK(ToIsoDate("3/4/2024", DateOrder::Dmy, iso) && iso == "2024-04-03");
    CHECK(ToIsoDate("3/4/2024 9:05", DateOrder::Mdy, iso) && iso == "2024-03-04 09:05:00");
    CHECK(!ToIsoDate("3/4/2024", DateOrder::Iso, iso) && !ToIsoDate("2023-02-29", DateOrder::Iso, iso) &&
          !ToIsoDate("12.5", DateOrder::Dmy, iso));

    Table g;
    g.header = {"id", "price", "zip", "when", "name", "empty"};
    g.rows = {{"1", "2.50", "007", "2024-01-02", "Pear", ""}, {"12", "-3", "10", "2024-01-03", "Plum", ""}};
    const auto guess = GuessColumns(g, DateOrder::Iso);
    CHECK(guess[0].kind == Kind::Integer && guess[1].kind == Kind::Decimal && guess[2].kind == Kind::Text &&
          guess[3].kind == Kind::Date && guess[4].kind == Kind::Text && guess[5].kind == Kind::Text);
    CHECK(SqlType(guess[1], Dialect::MySql) == L"DECIMAL(3,2)");
    CHECK(SqlType(guess[4], Dialect::Oracle) == L"VARCHAR2(50 CHAR)" && SqlType(guess[0], Dialect::Sqlite) == L"INTEGER");
    CHECK(SqlType(guess[3], Dialect::Sqlite) == L"DATE" && KindOfType("DATE", Dialect::Sqlite) == Kind::Date);
    CHECK(KindOfType("datetime", Dialect::MySql) == Kind::DateTime && KindOfType("DATE", Dialect::Oracle) == Kind::DateTime &&
          KindOfType("varchar(20)", Dialect::MySql) == Kind::Text && KindOfType("bigint", Dialect::MySql) == Kind::Integer);
    std::vector<std::wstring> taken;
    CHECK(ColumnName("Order Date", Dialect::Oracle, taken) == L"ORDER_DATE");
    CHECK(ColumnName("order date", Dialect::Oracle, taken) == L"ORDER_DATE_2");
    CHECK(ColumnName("2nd", Dialect::MySql, taken) == L"c_2nd");

    Plan p;
    p.table = L"\"fruit\"";
    p.columns = {L"\"id\"", L"\"name\"", L"\"when\""};
    p.source = {0, 4, 3};
    p.kinds = {Kind::Integer, Kind::Text, Kind::Date};
    const std::string v = RowValues(p, g.rows[0], Dialect::Sqlite);
    CHECK(v == "(1, 'Pear', '2024-01-02')");
    CHECK(RowValues(p, {"x' OR 1=1", "", "", "", ""}, Dialect::MySql) == "('x'' OR 1=1', NULL, NULL)");
    CHECK(RowValues(p, g.rows[0], Dialect::Oracle).find("TO_DATE('2024-01-02', 'YYYY-MM-DD')") != std::string::npos);
    CHECK(InsertSql(p, {v, v}, Dialect::Sqlite) ==
          L"INSERT INTO \"fruit\" (\"id\", \"name\", \"when\") VALUES (1, 'Pear', '2024-01-02'),\n  (1, 'Pear', '2024-01-02')");
    const std::wstring all = InsertSql(p, {v, v}, Dialect::Oracle);
    CHECK(all.find(L"INSERT ALL\n  INTO \"fruit\"") == 0 && all.find(L"SELECT 1 FROM DUAL") == all.size() - 18);

    // Deflate: fixed codes ("hello"), and dynamic codes from .NET's DeflateStream.
    std::string out;
    CHECK(Inflate(std::string("\xcb\x48\xcd\xc9\xc9\x07\x00", 7), out) && out == "hello");
    static const char dynamic[] =
        "\x95\xd7\xcb\x6a\x9c\x31\x0c\x05\xe0\x57\x29\xb3\x1f\xc5\xba\x5b\x30\x99\x45\x5f\x25\xfb\x06\xd2\xd2\xbe\x7e\x49\x29\xbf\xe4\x20\x2f\xbc\x0b\x13\x38\x0c\xe3\xef"
        "\xc8\xf2\xe3\xe3\xfd\xcf\xb7\x8f\xd7\xdb\xb8\x3d\x1f\x6f\x9f\x7f\x7c\x1f\xb7\x6f\xbf\x5e\x6f\x3f\x6e\xcf\xc7\xef\xe7\x78\xbc\xfc\x7e\x3e\x5e\xde\x3e\xff\xf7\xeb"
        "\xf5\xf6\xf3\xcb\x87\x2f\x1f\xef\x7f\x9e\x8f\xff\x09\x78\x25\x60\x49\x98\x82\x20\x8e\x5d\x8e\xf7\x39\x74\xe5\x50\xc9\x89\x11\x40\xe1\x5d\x0e\xf6\x39\x7c\xe5\x70"
        "\xc9\x41\x41\x40\xea\x62\x66\x1f\x23\x57\x8c\x94\x98\xbb\xab\xc1\x1c\x6d\x10\xf5\x41\x7a\x05\x69\x0d\x0a\x9d\x10\x24\x5d\x50\xf4\x41\x76\x05\x59\x0d\x22\x0f\x10"
        "\xd4\x2e\x88\xfb\x20\xbf\x82\xbc\x04\x99\x1a\xc4\xec\x7f\xe9\xcd\xd1\xcf\x2b\x68\xd6\x23\x9b\x01\xac\xb3\x0b\x92\x3e\x27\xae\x9c\x28\x39\x82\x04\x88\x6d\x0e\x6e"
        "\xce\x1e\x93\x33\x56\xcf\x77\x15\x81\x41\x2d\x47\xdd\x44\x15\xd7\x15\xf6\x3d\x22\x20\xa2\xfd\x56\x1b\x01\x98\xb4\xb1\xda\xbe\x2b\x1b\xa8\x73\x97\x65\x9b\xa8\xd4"
        "\x8d\x95\xb7\xd0\x00\x34\x3f\xa9\x6d\x02\xc7\x2a\x3c\x62\x80\x0d\x3f\x28\x2e\xa6\x70\xac\xc4\x4d\x07\xd0\xec\xcf\x6f\x93\x94\xc4\x71\x35\x3e\x1d\x62\xf0\x41\x7d"
        "\x31\x91\x63\x55\x7e\x0f\x43\xe0\x7e\xa0\xec\x8e\x2f\x99\x63\x75\x7e\x77\x1d\xbb\xc6\x6c\x2a\x8c\x29\x1d\x2b\x75\x94\x80\xe9\x7e\xd0\x61\x4a\xe9\x54\xa5\x07\x12"
        "\x84\xe8\x49\x8b\x29\xa5\xd3\x32\xc2\xd9\xc0\xd4\x0e\x7a\x4c\x65\x86\x2f\xd0\x27\x4c\xc5\x93\x22\x53\x3a\xa7\xea\xfc\x3e\xc5\x80\xe8\xa0\xc7\x94\xce\x69\x99\xe4"
        "\x31\x14\xd4\x7b\x9e\x1b\x09\x94\xd2\x69\x19\xe6\xc8\x04\xac\x74\x50\x64\x4a\xea\x54\xa9\xbb\x11\x68\x3f\x3c\x77\xc7\x97\xd2\xa9\x4a\x0f\x35\x60\xb7\x93\x1b\x38"
        "\xa1\x53\x85\x4e\x3e\x20\x46\x9b\xb4\x3b\xbe\x74\x4e\xd5\xf9\xdd\x8c\xc1\x58\x0e\x8a\xcc\x09\x9d\x97\x91\x1e\x73\xc2\xe0\x93\x9b\x98\x13\x3a\x2f\x23\x5d\x86\xc0"
        "\xe0\x79\x50\x64\x4e\xe9\x5c\xa5\xab\x22\x08\x9d\x14\x99\xcb\xbe\x52\xa5\xff\xbb\x66\xfa\x8d\x65\x57\x64\x4e\xea\x5c\xa9\x2b\x05\x8c\xc9\x07\x45\xe6\x84\xce\x0b"
        "\x74\xa1\x09\xd8\x47\xed\xaa\xcc\x29\x9d\x97\xa1\x1e\x81\xe0\x1e\x07\x5d\xe6\xa4\xce\xcb\x50\x37\x61\x50\x3e\xea\x32\x27\x76\x5e\xb0\x87\x01\x5b\x1c\x54\x99\x13"
        "\x3b\x57\xec\x61\x0c\x1e\xed\x28\xde\x1c\xa0\xa4\x75\xa9\xd6\x5d\x14\x10\xf9\xa0\xca\x92\xd4\x65\xa1\x8e\x3a\xc1\xa8\x3f\xc0\x4d\x54\x52\x97\x65\xa8\x07\x1a\x28"
        "\x1d\xed\xd4\x69\x5d\xd6\xa9\xce\x9f\x14\xda\x9f\x6a\x73\x7c\x52\xf6\xf3\x6a\x1d\x1d\xbc\x5f\xcf\x37\x4d\x96\xa4\x2e\x95\xfa\xfc\xbc\xdc\x87\x1c\x34\x59\x12\xba"
        "\x54\xe8\x31\x10\x7c\xb3\x07\xed\x20\x24\x74\xa9\xd0\x91\x78\xb7\x30\x6e\x9a\x2c\xc9\x5c\xd6\xe5\xc5\x26\x90\xf6\x8b\xc2\x4e\x42\x42\x97\x65\xaa\x87\x32\xb8\xf2"
        "\x41\x93\x35\xa5\xeb\x32\xd5\xc9\x08\xb8\x97\xb0\x6b\xb2\xa6\x75\xad\xd6\xcd\x07\x10\x9d\x34\x59\x93\xba\x2e\x8f\xd0\x69\x60\x74\x72\x29\x6b\x4a\xd7\x2a\x9d\x43"
        "\x21\x48\x0f\x9a\xac\x09\x5d\x97\xfd\x45\x75\x82\xcf\xfe\x21\xb2\x89\x2a\x4f\xd1\xf5\x2d\x1a\x01\xde\x5b\xd8\x34\x59\xd3\xba\x2e\x43\x5d\x09\x41\xfb\x5d\x6f\x77"
        "\x7c\x69\x5d\xab\x75\x61\x03\xb4\xf6\x4b\x6d\xaa\xac\x69\x5d\x97\x07\x69\x10\xcc\xbe\x35\x9b\x2a\x6b\x4a\xd7\x2a\xdd\xd8\xc0\x37\xf7\xcc\x17\x09\x7f\x01";
    CHECK(Inflate(std::string(dynamic, sizeof dynamic - 1), out) && out.size() == 4449);
    uint64_t fnv = 14695981039346656037ull;
    for (char c : out) fnv = (fnv ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    CHECK(fnv == 14738864941475493378ull);
    CHECK(!Inflate("\xff\xff", out));

    // An .xlsx from the exporter (issue #92) reads back.
    sqc::ResultData r;
    r.columns = {{"id", "INT", true}, {"name", "VARCHAR", false}};
    r.rows = {{sqc::Cell{"1"}, sqc::Cell{"Pear & plum"}}, {sqc::Cell{"2"}, sqc::Cell{"", true}}};
    const std::string xlsx = sqc::ToXlsx(r);
    std::vector<std::string> sheets;
    std::string error;
    CHECK(XlsxSheets(xlsx, sheets, error) && sheets.size() == 1);
    Table x;
    CHECK(ReadXlsx(xlsx, 0, true, x, error));
    CHECK(x.header.size() == 2 && x.header[1] == "name" && x.rows.size() == 2 && x.rows[0][0] == "1" && x.rows[0][1] == "Pear & plum" &&
          x.rows[1][1].empty());
    CHECK(!ReadXlsx("not a zip", 0, true, x, error) && !error.empty());
}
TEST(ValueViewerFormatsAndDetects) {  // issue #97
    using namespace sqc::value;
    std::string out, error;
    CHECK(FormatJson(" {\"a\":[1,2,{}],\"b\":\"x\\\"y\",\"c\":null} ", out, error));
    CHECK(out == "{\n  \"a\": [\n    1,\n    2,\n    {}\n  ],\n  \"b\": \"x\\\"y\",\n  \"c\": null\n}");
    CHECK(!FormatJson("{\"a\":1,}", out, error) && error.find("line 1") != std::string::npos);
    CHECK(!FormatJson("[1] 2", out, error));
    CHECK(!FormatJson("01", out, error));
    CHECK(LooksJson("  [true, -1.5e3]") && !LooksJson("[oops") && !LooksJson("hello"));

    CHECK(FormatXml("<?xml version=\"1.0\"?><a x=\"1>2\"><b>text</b><c/><!-- note --><d><e>1</e></d></a>", out, error));
    CHECK(out == "<?xml version=\"1.0\"?>\n<a x=\"1>2\">\n  <b>text</b>\n  <c/>\n  <!-- note -->\n  <d>\n    <e>1</e>\n  </d>\n</a>");
    CHECK(!FormatXml("<a><b></a>", out, error) && error.find("</a>") != std::string::npos);
    CHECK(!FormatXml("<a>", out, error));
    CHECK(LooksXml(" <root/>") && !LooksXml("a < b"));

    CHECK(ImageFormat(std::string("\x89PNG\r\n\x1A\n....", 12)) == "PNG");
    CHECK(ImageFormat("\xFF\xD8\xFF\xE0") == "JPEG" && ImageFormat("GIF89a..") == "GIF" && ImageFormat("hello").empty());
    CHECK(!LooksBinary("plain text\r\n\tcaf\xC3\xA9") && LooksBinary(std::string("a\0b", 3)) && LooksBinary("\xC3") &&
          LooksBinary("\xFF\xFE"));

    CHECK(HexLine("Hello world\n", 0) == "00000000  48 65 6C 6C 6F 20 77 6F  72 6C 64 0A              |Hello world.|");
    std::string bytes;
    CHECK(ParseHex("0x48690A", bytes) && bytes == "Hi\n");
    CHECK(ParseHex("4869\xE2\x80\xA6 (300 bytes)", bytes) && bytes == "Hi");
    CHECK(!ParseHex("0x486", bytes) && !ParseHex("zz", bytes));
    CHECK(ToHex("Hi\n") == "48690A");
    CHECK(FormatSize(1) == L"1 byte" && FormatSize(1536) == L"1.5 KB" && FormatSize(3u << 20) == L"3.0 MB");

    // Bytes in the grid's edits become hex literals, and a truncated value never becomes SQL.
    sqc::Cell blob{"0x0102FF", false, true, false, 3};
    CHECK(sqc::edit::Literal(blob, false, sqc::Dialect::MySql) == "X'0102FF'");
    CHECK(sqc::edit::Literal(blob, false, sqc::Dialect::Oracle) == "HEXTORAW('0102FF')");
    blob.text = "0x41 OR 1=1";
    CHECK(sqc::edit::Literal(blob, false, sqc::Dialect::MySql).find("OR") == std::string::npos);
    sqc::Cell cut{"0x0102\xE2\x80\xA6", false, true, true, 100};
    CHECK(sqc::edit::Literal(cut, false, sqc::Dialect::Sqlite) == "(value not available)");
    // A long text for Oracle: TO_CLOB pieces, none of them a literal over 4,000 bytes.
    const std::string longText = std::string(3000, 'a') + std::string(1000, '\'') + "\xC3\xA9";
    const std::string clob = sqc::edit::Literal(sqc::Cell{longText}, false, sqc::Dialect::Oracle);
    CHECK(clob.find("TO_CLOB('") == 0 && clob.find(" || TO_CLOB(") != std::string::npos);
    CHECK(sqc::edit::Literal(sqc::Cell{longText}, false, sqc::Dialect::MySql).find("TO_CLOB") == std::string::npos);
}

TEST(GridEditsBecomeStatements) {
    using namespace sqc::edit;
    sqc::complete::TableRef t;
    std::wstring why;
    CHECK(SingleTable(L"select * from scott.emp e where e.sal > 10 order by 1", Dialect::Oracle, t, why));
    CHECK(t.schema == L"scott" && t.name == L"emp" && t.alias == L"e");
    CHECK(!SingleTable(L"select * from emp join dept on 1 = 1", Dialect::Oracle, t, why));
    CHECK(!SingleTable(L"select deptno, count(*) from emp group by deptno", Dialect::Oracle, t, why));
    CHECK(!SingleTable(L"select distinct job from emp", Dialect::Oracle, t, why));
    CHECK(!SingleTable(L"update emp set sal = 1", Dialect::Oracle, t, why));
    CHECK(SingleTable(L"select e.*, (select 1 from dual) x from emp e", Dialect::Oracle, t, why) == false);  // two tables

    ResultData r;
    r.columns = {{"ID", "NUMBER", true}, {"NAME", "VARCHAR2", false}, {"SAL", "NUMBER", true}, {"TWICE", "NUMBER", true}};
    std::vector<ColumnInfo> cols(3);
    cols[0].name = "ID";
    cols[0].key = "PRI";
    cols[0].nullable = false;
    cols[1].name = "NAME";
    cols[2].name = "SAL";
    Target target;
    CHECK(MakeTarget(r, L"SCOTT.EMP", cols, {}, Dialect::Oracle, target, why));
    CHECK(target.key == std::vector<int>{0});
    CHECK(target.columns[3].empty());  // an expression: not editable
    CHECK(target.keyLabel == L"primary key (ID)");

    Change upd;
    upd.original = {{"7", false}, {"O'Brien", false}, {"100", false}, {"200", false}};
    upd.values = {{"7", false}, {"O'Brien", false}, {"1); drop table emp; --", false}, {"200", false}};
    upd.set = {false, false, true, true};
    Change del;
    del.kind = Change::Kind::Delete;
    del.original = {{"8", false}, {"x", false}, {"", true}, {"", true}};
    Change ins;
    ins.kind = Change::Kind::Insert;
    ins.values = {{"9", false}, {"", true}, {"", true}, {"", true}};
    ins.set = {true, true, false, false};
    const auto sql = Statements(target, {upd, del, ins}, Dialect::Oracle);
    CHECK(sql.size() == 3);
    CHECK(sql[0] == L"DELETE FROM SCOTT.EMP WHERE \"ID\" = 8");
    // Text in a numeric column is quoted, never written as SQL; an expression column is left out.
    CHECK(sql[1] == L"UPDATE SCOTT.EMP SET \"SAL\" = '1); drop table emp; --' WHERE \"ID\" = 7");
    CHECK(sql[2] == L"INSERT INTO SCOTT.EMP (\"ID\", \"NAME\") VALUES (9, NULL)");
    CHECK(SqlLiteral({"1 or 1=1", false}, true) == "'1 or 1=1'");
    CHECK(SqlLiteral({"-1.5e3", false}, true) == "-1.5e3");

    // Without the key in the result: read-only, saying what to add.
    ResultData noKey;
    noKey.columns = {{"NAME", "VARCHAR2", false}};
    CHECK(!MakeTarget(noKey, L"EMP", cols, {}, Dialect::Oracle, target, why));
    CHECK(why.find(L"(ID)") != std::wstring::npos);
    // No key at all, but ROWID selected.
    std::vector<ColumnInfo> plain(1);
    plain[0].name = "NAME";
    ResultData withRowid;
    withRowid.columns = {{"ROWID", "ROWID", false}, {"NAME", "VARCHAR2", false}};
    CHECK(MakeTarget(withRowid, L"EMP", plain, {}, Dialect::Oracle, target, why));
    CHECK(target.keyNames == std::vector<std::wstring>{L"ROWID"} && target.columns[0].empty());
}

// Issue #84: what the caret is after, and what is offered there.
TEST(CompletionKnowsWhatFitsAtTheCaret) {
    using namespace sqc::complete;
    auto at = [](std::wstring_view sql, Dialect d = Dialect::Oracle) {
        const size_t caret = sql.find(L'|');
        std::wstring text(sql);
        text.erase(caret, 1);
        return Analyze(text, caret, d);
    };
    Context c = at(L"select * from em|");
    CHECK(c.kind == Kind::Object && c.prefix == L"em" && c.wordBegin == 14);
    CHECK(at(L"select * from a join |").kind == Kind::Object);
    CHECK(at(L"select * from a, |").kind == Kind::Object);
    CHECK(at(L"update |").kind == Kind::Object);
    CHECK(at(L"sel|").kind == Kind::Keyword);
    CHECK(at(L"select * from emp |").kind == Kind::Keyword);  // WHERE, JOIN...
    CHECK(at(L"select a, |").kind == Kind::Column);
    CHECK(at(L"select count(|").kind == Kind::Column);
    CHECK(at(L"select * from emp e where e.sal > |").kind == Kind::Column);
    CHECK(at(L"select * from emp order by sal desc, |").kind == Kind::Column);
    CHECK(at(L"select 'from |").kind == Kind::None);  // in a string
    CHECK(at(L"select 1 -- from |").kind == Kind::None);  // in a comment
    CHECK(at(L"select 12|").kind == Kind::None);   // a number

    c = at(L"select e.| from scott.emp e join dept d on d.deptno = e.deptno");
    CHECK(c.kind == Kind::Member && c.qualifier == L"e" && c.prefix.empty());
    CHECK(c.tables.size() == 2);
    const TableRef* t = Resolve(c.tables, L"E");
    CHECK(t && t->schema == L"scott" && t->name == L"emp");
    CHECK(Resolve(c.tables, L"dept") && Resolve(c.tables, L"dept")->alias == L"d");
    c = at(L"select x from hr.\"Jobs\".|", Dialect::Oracle);
    CHECK(c.kind == Kind::Member && c.qualifier == L"Jobs" && c.outer == L"hr");
    c = at(L"begin pkg.do_th|");
    CHECK(c.kind == Kind::Member && c.qualifier == L"pkg" && c.prefix == L"do_th");

    const auto tables = StatementTables(L"insert into t (a, b) select x from (select 1 x from dual) q, u as w", Dialect::Oracle);
    CHECK(tables.size() == 3);
    CHECK(tables[0].name == L"t" && tables[0].alias.empty());
    CHECK(Resolve(tables, L"dual") && Resolve(tables, L"w") && Resolve(tables, L"w")->name == L"u");
    CHECK(!Resolve(tables, L"q"));  // a subquery's alias names no table

    const std::vector<std::wstring> names = {L"EMP", L"DEPT", L"EMP_HISTORY", L"BONUS", L"TEMP"};
    const auto m = Match(names, L"emp", 10);
    CHECK(m.size() == 3 && names[m[0]] == L"EMP" && names[m[1]] == L"EMP_HISTORY" && names[m[2]] == L"TEMP");
    CHECK(Match(names, L"", 2).size() == 2);

    CHECK(InsertText(L"EMP_HISTORY", L"emp", Dialect::Oracle, false) == L"emp_history");
    CHECK(InsertText(L"EMP_HISTORY", L"EM", Dialect::Oracle, false) == L"EMP_HISTORY");
    CHECK(InsertText(L"Mixed", L"mi", Dialect::Oracle, false) == L"\"Mixed\"");
    CHECK(InsertText(L"order items", L"or", Dialect::MySql, false) == L"`order items`");
    CHECK(InsertText(L"CamelCase", L"ca", Dialect::MySql, false) == L"CamelCase");
    CHECK(InsertText(L"SELECT", L"sel", Dialect::MySql, true) == L"select");
}

// Issue #92: every export format, byte for byte where it is short enough to read.
TEST(ResultsExportInEveryFormat) {
    ResultData d;
    d.columns = {{"id", "INT", true}, {"name", "VARCHAR", false}, {"2nd", "DECIMAL", true}};
    d.rows = {{{"1", false}, {"a|<b>&\"c\"", false}, {"007", false}},
              {{"-2.5e3", false}, {"", true}, {"", true}}};
    CHECK(ToJson(d) ==
          "[\n  {\"id\": 1, \"name\": \"a|<b>&\\\"c\\\"\", \"2nd\": \"007\"},\n  {\"id\": -2.5e3, \"name\": null, \"2nd\": null}\n]\n");
    CHECK(ToMarkdown(d) == "| id | name | 2nd |\r\n| ---: | --- | ---: |\r\n| 1 | a\\|<b>&\"c\" | 007 |\r\n| -2.5e3 |  |  |\r\n");
    const std::string xml = ToXml(d);
    CHECK(xml.find("<name>a|&lt;b&gt;&amp;&quot;c&quot;</name>") != std::string::npos);
    CHECK(xml.find("<_2nd null=\"true\"/>") != std::string::npos);
    CHECK(ToInserts(d, L"", Dialect::MySql) ==
          "INSERT INTO table_name (`id`, `name`, `2nd`) VALUES (1, 'a|<b>&\"c\"', 007);\r\n"
          "INSERT INTO table_name (`id`, `name`, `2nd`) VALUES (-2.5e3, NULL, NULL);\r\n");
    CHECK(ToHtml(d).find("<td>a|&lt;b&gt;&amp;&quot;c&quot;</td>") != std::string::npos);
    CHECK(ExportFormatForPath(L"C:\\x.y\\Result.XLSX") == ExportFormat::Excel);
    CHECK(ExportFormatForPath(L"C:\\x.json\\result") == std::nullopt);
    CHECK(ExportResultData(d, ExportFormat::Csv, L"", Dialect::MySql).rfind("\xEF\xBB\xBF" "id,name,2nd\r\n", 0) == 0);

    CHECK(Crc32("123456789") == 0xCBF43926u);  // the check value every CRC-32 implementation shares
    const std::string zip = StoredZip({{"a.txt", "hello"}});
    CHECK(zip.rfind("PK\x03\x04", 0) == 0);
    CHECK(zip.size() == 30 + 5 + 5 + 46 + 5 + 22);
    CHECK(zip.compare(zip.size() - 22, 4, "PK\x05\x06") == 0);
    // A 19-digit number would lose its last digits as an Excel number: it goes in as text.
    ResultData big;
    big.columns = {{"n", "BIGINT", true}};
    big.rows = {{{"1234567890123456789", false}}, {{"42", false}}};
    const std::string xlsx = ToXlsx(big);
    CHECK(xlsx.find("<c r=\"A2\" t=\"inlineStr\"><is><t xml:space=\"preserve\">1234567890123456789</t>") != std::string::npos);
    CHECK(xlsx.find("<c r=\"A3\"><v>42</v></c>") != std::string::npos);
}

// Issue #89: sort and filter the fetched rows in place, and undo both.
TEST(FetchedRowsSortAndFilter) {
    ResultData d;
    d.columns = {{"n", "INT", true}, {"name", "VARCHAR", false}};
    d.rows = {{{"10", false}, {"beta", false}},
              {{"9", false}, {"Alpha", false}},
              {{"", true}, {"gamma", false}},
              {{"100", false}, {"alphabet", false}}};
    auto col = [&](size_t c) {
        std::string s;
        for (const auto& r : d.rows) s += (s.empty() ? "" : ",") + (r[c].null ? std::string("~") : r[c].text);
        return s;
    };
    RowView v;
    v.sortColumn = 0;
    ApplyRowView(d, v);
    CHECK(col(0) == "9,10,100,~");  // by value, not as text; NULL last
    v.descending = true;
    ApplyRowView(d, v);
    CHECK(col(0) == "100,10,9,~");  // NULL still last
    v.sortColumn = 1;
    v.descending = false;
    ApplyRowView(d, v);
    CHECK(col(1) == "Alpha,alphabet,beta,gamma");
    v.filter = L"ALPHA";
    ApplyRowView(d, v);
    CHECK(col(1) == "Alpha,alphabet");
    CHECK(v.Total(d) == 4);
    // A fetch while filtered: the new row joins, and is filtered too.
    d.rows.push_back({{"1", false}, {"zeta", false}});
    d.rows.push_back({{"2", false}, {"alpha2", false}});
    ApplyRowView(d, v);
    CHECK(col(1) == "Alpha,alpha2,alphabet");
    v.filter.clear();
    v.sortColumn = -1;
    ApplyRowView(d, v);
    CHECK(col(1) == "beta,Alpha,gamma,alphabet,zeta,alpha2");  // the fetch order again
    CHECK(v.hidden.empty());

    const CellStats s = SelectionStats(d, {0, 0, 5, 1});
    CHECK(s.values == 11);
    CHECK(s.numbers == 5);
    CHECK(s.sum == 122);
    CHECK(s.min == 1 && s.max == 100);
}

// --- Oracle dialect --------------------------------------------------------------------------

TEST(OraclePlSqlBlockKeepsItsSemicolonsAndEndsAtSlash) {
    const std::wstring sql =
        L"create or replace procedure p as\nbegin\n  null;\n\n  null;\nend;\n/\nselect 1 from dual;\nbegin x; end;\n/\n";
    const auto parts = SplitStatements(sql, Dialect::Oracle);
    CHECK_EQ(parts.size(), 3u);
    CHECK(Slice(sql, parts[0]) == L"create or replace procedure p as\nbegin\n  null;\n\n  null;\nend;");
    CHECK(parts[0].blankLines.empty());  // a blank line inside PL/SQL does not end it
    CHECK(Slice(sql, parts[1]) == L"select 1 from dual");
    CHECK(Slice(sql, parts[2]) == L"begin x; end;");
}

TEST(OracleQQuoteAndBindsLex) {
    const std::wstring sql = L"select q'[it's; fine]', :id from t where a := 1";
    const auto parts = SplitStatements(sql, Dialect::Oracle);
    CHECK_EQ(parts.size(), 1u);
    bool sawBind = false, sawString = false;
    for (const auto& t : Lex(sql, Dialect::Oracle)) {
        const std::wstring text = sql.substr(t.begin, t.end - t.begin);
        if (t.kind == TokenKind::Variable && text == L":id") sawBind = true;
        if (t.kind == TokenKind::String && text == L"q'[it's; fine]'") sawString = true;
        CHECK(!(t.kind == TokenKind::Variable && text.rfind(L":=", 0) == 0));
    }
    CHECK(sawBind);
    CHECK(sawString);
}

// Issue #54: statements that change nothing but hold locks until COMMIT or ROLLBACK.
TEST(LockingStatementsAreRecognised) {
    CHECK(HoldsLocks(L"LOCK TABLE acme.regions IN ROW EXCLUSIVE MODE", Dialect::Oracle));
    CHECK(HoldsLocks(L"lock table regions in exclusive mode nowait", Dialect::Oracle));
    CHECK(HoldsLocks(L"SELECT * FROM regions WHERE id = 1 FOR UPDATE", Dialect::Oracle));
    CHECK(HoldsLocks(L"select id from regions for update of name skip locked", Dialect::Oracle));
    CHECK(HoldsLocks(L"SELECT * FROM t FOR UPDATE", Dialect::MySql));
    CHECK(HoldsLocks(L"SELECT * FROM t FOR SHARE", Dialect::MySql));
    CHECK(HoldsLocks(L"SELECT * FROM t LOCK IN SHARE MODE", Dialect::MySql));
    CHECK(HoldsLocks(L"WITH x AS (SELECT 1 AS a FROM dual) SELECT a FROM x FOR UPDATE", Dialect::Oracle));
    // Not transactional (UNLOCK TABLES releases them, COMMIT doesn't), so not offered for Commit.
    CHECK(!HoldsLocks(L"LOCK TABLES t WRITE", Dialect::MySql));
    CHECK(!HoldsLocks(L"SELECT * FROM t FOR UPDATE", Dialect::Sqlite));  // SQLite has no row locks
    // The words in a comment, a string or a name don't count.
    CHECK(!HoldsLocks(L"SELECT 'for update' FROM dual", Dialect::Oracle));
    CHECK(!HoldsLocks(L"SELECT * FROM t -- for update\n", Dialect::Oracle));
    CHECK(!HoldsLocks(L"SELECT \"FOR\", \"UPDATE\" FROM t", Dialect::Oracle));
    CHECK(!HoldsLocks(L"SELECT * FROM regions", Dialect::Oracle));
    CHECK(!HoldsLocks(L"UPDATE regions SET name = 'x'", Dialect::Oracle));  // DML: counted as a change instead
}

// Issue #41: the schema browser's actions. Drop first; the later issues add theirs.
TEST(ObjectActionsBuildTheirSqlPerEngine) {
    using actions::ActionsFor;
    auto drop = [](EngineKind e, ObjectInfo o) -> std::wstring {
        for (const auto& a : ActionsFor(e, o))
            if (a.id == "drop") {
                CHECK(a.destructive && a.removesObject && a.statements.size() == 1);
                return a.statements.front();
            }
        return L"";
    };
    CHECK(drop(EngineKind::Oracle, {"ACME", "ORDERS", ObjectType::Table, {}}) == L"DROP TABLE \"ACME\".\"ORDERS\"");
    CHECK(drop(EngineKind::Oracle, {"ACME", "Mixed Case", ObjectType::View, {}}) == L"DROP VIEW \"ACME\".\"Mixed Case\"");
    CHECK(drop(EngineKind::Oracle, {"ACME", "PKG", ObjectType::Package, {}}) == L"DROP PACKAGE \"ACME\".\"PKG\"");
    CHECK(drop(EngineKind::Oracle, {"ACME", "IX", ObjectType::Index, "ORDERS"}) == L"DROP INDEX \"ACME\".\"IX\"");
    CHECK(drop(EngineKind::MySql, {"shop", "items", ObjectType::Table, {}}) == L"DROP TABLE `shop`.`items`");
    CHECK(drop(EngineKind::MySql, {"shop", "nightly", ObjectType::Event, {}}) == L"DROP EVENT `shop`.`nightly`");
    // MySQL names an index within its table: offered only when the table is known.
    CHECK(drop(EngineKind::MySql, {"shop", "ix_name", ObjectType::Index, "items"}) == L"DROP INDEX `ix_name` ON `shop`.`items`");
    CHECK(drop(EngineKind::MySql, {"shop", "ix_name", ObjectType::Index, {}}).empty());
    CHECK(drop(EngineKind::Sqlite, {"main", "t", ObjectType::Table, {}}) == L"DROP TABLE \"t\"");  // main implied
    CHECK(drop(EngineKind::Sqlite, {"aux", "v", ObjectType::View, {}}) == L"DROP VIEW \"aux\".\"v\"");
    // Not offered where the engine has no such thing.
    CHECK(drop(EngineKind::MySql, {"shop", "p", ObjectType::Package, {}}).empty());
    CHECK(drop(EngineKind::Oracle, {"ACME", "e", ObjectType::Event, {}}).empty());
    CHECK(drop(EngineKind::Sqlite, {"main", "p", ObjectType::Procedure, {}}).empty());
    CHECK(ActionsFor(EngineKind::Oracle, {"ACME", "", ObjectType::Table, {}}).empty());

    // The confirmation says what it means before the SQL: rows for a table, and Oracle's recycle bin.
    const auto table = ActionsFor(EngineKind::Oracle, {"ACME", "ORDERS", ObjectType::Table, {}});
    CHECK(!table.empty() && table[0].effect.find(L"every row") != std::wstring::npos &&
          table[0].effect.find(L"recycle bin") != std::wstring::npos);
    CHECK(table[0].title == L"Drop table \"ACME\".\"ORDERS\"?" && table[0].button == L"Drop table");
    const auto mysql = ActionsFor(EngineKind::MySql, {"shop", "items", ObjectType::Table, {}});
    CHECK(!mysql.empty() && mysql[0].effect.find(L"can't be undone") != std::wstring::npos);
    const auto trigger = ActionsFor(EngineKind::Oracle, {"ACME", "TRG", ObjectType::Trigger, "ORDERS"});
    CHECK(!trigger.empty() && trigger[0].effect.find(L"on ORDERS") != std::wstring::npos);

    // Issue #49: Compile with debug, for Oracle code only.
    auto compile = [](EngineKind e, ObjectInfo o) -> std::wstring {
        for (const auto& a : ActionsFor(e, o))
            if (a.id == "compile-debug") {
                CHECK(!a.destructive && !a.removesObject);
                return a.statements.front();
            }
        return L"";
    };
    CHECK(compile(EngineKind::Oracle, {"ACME", "PKG", ObjectType::Package, {}}) == L"ALTER PACKAGE \"ACME\".\"PKG\" COMPILE DEBUG");
    CHECK(compile(EngineKind::Oracle, {"ACME", "TRG", ObjectType::Trigger, "ORDERS"}) == L"ALTER TRIGGER \"ACME\".\"TRG\" COMPILE DEBUG");
    CHECK(compile(EngineKind::Oracle, {"ACME", "ORDERS", ObjectType::Table, {}}).empty());
    CHECK(compile(EngineKind::MySql, {"shop", "p", ObjectType::Procedure, {}}).empty());
}

// Issues #42 and #45: triggers, compile and sequences; several objects at once; a typed value.
TEST(ObjectActionsForTriggersCodeAndSequences) {
    using actions::ActionsFor;
    auto sql = [](EngineKind e, ObjectInfo o, const char* id) -> std::wstring {
        for (const auto& a : ActionsFor(e, o))
            if (a.id == id) return a.statements.empty() ? L"?" : a.statements.front();
        return L"";
    };
    const ObjectInfo trg{"ACME", "TRG", ObjectType::Trigger, "ORDERS"};
    CHECK(sql(EngineKind::Oracle, trg, "enable") == L"ALTER TRIGGER \"ACME\".\"TRG\" ENABLE");
    CHECK(sql(EngineKind::Oracle, trg, "disable") == L"ALTER TRIGGER \"ACME\".\"TRG\" DISABLE");
    CHECK(sql(EngineKind::Oracle, trg, "compile") == L"ALTER TRIGGER \"ACME\".\"TRG\" COMPILE");
    CHECK(sql(EngineKind::MySql, {"shop", "trg", ObjectType::Trigger, "items"}, "disable").empty());  // no such thing
    CHECK(!sql(EngineKind::MySql, {"shop", "trg", ObjectType::Trigger, "items"}, "drop").empty());
    CHECK(sql(EngineKind::Sqlite, {"main", "trg", ObjectType::Trigger, "t"}, "enable").empty());
    const ObjectInfo orders{"ACME", "ORDERS", ObjectType::Table, {}};
    CHECK(sql(EngineKind::Oracle, orders, "disable-triggers") == L"ALTER TABLE \"ACME\".\"ORDERS\" DISABLE ALL TRIGGERS");
    CHECK(sql(EngineKind::Oracle, orders, "enable-triggers") == L"ALTER TABLE \"ACME\".\"ORDERS\" ENABLE ALL TRIGGERS");
    CHECK(sql(EngineKind::MySql, {"shop", "items", ObjectType::Table, {}}, "disable-triggers").empty());

    // Compile: a package's three, a view's one; nothing on MySQL.
    const ObjectInfo pkg{"ACME", "PKG", ObjectType::Package, {}};
    CHECK(sql(EngineKind::Oracle, pkg, "compile") == L"ALTER PACKAGE \"ACME\".\"PKG\" COMPILE");
    CHECK(sql(EngineKind::Oracle, pkg, "compile-spec") == L"ALTER PACKAGE \"ACME\".\"PKG\" COMPILE SPECIFICATION");
    CHECK(sql(EngineKind::Oracle, pkg, "compile-body") == L"ALTER PACKAGE \"ACME\".\"PKG\" COMPILE BODY");
    CHECK(sql(EngineKind::Oracle, {"ACME", "V", ObjectType::View, {}}, "compile") == L"ALTER VIEW \"ACME\".\"V\" COMPILE");
    CHECK(sql(EngineKind::Oracle, {"ACME", "P", ObjectType::Procedure, {}}, "compile-body").empty());
    CHECK(sql(EngineKind::MySql, {"shop", "p", ObjectType::Procedure, {}}, "compile").empty());
    for (const auto& a : ActionsFor(EngineKind::Oracle, pkg))
        CHECK_EQ(a.listsUsedBy, a.id == "drop" || a.id == "compile-spec");

    // A sequence's restart asks for the number, and puts it in only when it is one.
    auto restart = ActionsFor(EngineKind::Oracle, {"ACME", "SEQ", ObjectType::Sequence, {}});
    auto it = std::find_if(restart.begin(), restart.end(), [](const auto& a) { return a.id == "restart"; });
    CHECK(it != restart.end());
    if (it != restart.end()) {
        CHECK(it->input == actions::InputKind::Integer && it->destructive);
        actions::Action a = *it;
        std::wstring error;
        CHECK(!actions::WithInput(a, L"12; DROP TABLE x", Dialect::Oracle, error) && !error.empty());
        CHECK(actions::WithInput(a, L" 500 ", Dialect::Oracle, error));
        CHECK(a.statements.front() == L"ALTER SEQUENCE \"ACME\".\"SEQ\" RESTART START WITH 500");
        CHECK(a.input == actions::InputKind::None);
    }
    CHECK(sql(EngineKind::MySql, {"shop", "s", ObjectType::Sequence, {}}, "restart") == L"ALTER SEQUENCE `shop`.`s` RESTART WITH {input}");

    // Names: plain Oracle ones are upper-cased unquoted, quoted ones kept; MySQL's are quoted.
    actions::Action rename;
    rename.input = actions::InputKind::Name;
    rename.statements = {L"RENAME x TO {input}"};
    std::wstring error;
    actions::Action r1 = rename;
    CHECK(actions::WithInput(r1, L"new_name", Dialect::Oracle, error) && r1.statements[0] == L"RENAME x TO NEW_NAME");
    actions::Action r2 = rename;
    CHECK(actions::WithInput(r2, L"\"Mixed\"", Dialect::Oracle, error) && r2.statements[0] == L"RENAME x TO \"Mixed\"");
    actions::Action r3 = rename;
    CHECK(!actions::WithInput(r3, L"has space", Dialect::Oracle, error));
    actions::Action r4 = rename;
    CHECK(actions::WithInput(r4, L"has space", Dialect::MySql, error) && r4.statements[0] == L"RENAME x TO `has space`");

    // Several triggers: the shared commands, every statement, one label; none across types.
    const std::vector<ObjectInfo> two{trg, {"ACME", "TRG2", ObjectType::Trigger, "ORDERS"}};
    const auto many = actions::ActionsForMany(EngineKind::Oracle, two);
    auto dis = std::find_if(many.begin(), many.end(), [](const auto& a) { return a.id == "disable"; });
    CHECK(dis != many.end());
    if (dis != many.end()) {
        CHECK_EQ(dis->statements.size(), static_cast<size_t>(2));
        CHECK(dis->label == L"Disable 2 triggers" && dis->title == L"Disable 2 triggers?");
    }
    CHECK(actions::ActionsForMany(EngineKind::Oracle, {trg, orders}).empty());
}

// Issues #46, #47: grants, synonyms and schema commands.
TEST(ObjectActionsForGrantsSynonymsAndSchemas) {
    using actions::ActionsFor;
    auto find = [](const std::vector<actions::Action>& list, const char* id) -> const actions::Action* {
        for (const auto& a : list)
            if (a.id == id) return &a;
        return nullptr;
    };
    std::wstring error;
    const ObjectInfo orders{"ACME", "ORDERS", ObjectType::Table, {}};
    actions::Action g = *find(ActionsFor(EngineKind::Oracle, orders), "grant-dml");
    CHECK(g.input == actions::InputKind::Grantee && actions::WithInput(g, L"reporting", Dialect::Oracle, error));
    CHECK(g.statements[0] == L"GRANT SELECT, INSERT, UPDATE, DELETE ON \"ACME\".\"ORDERS\" TO REPORTING");
    actions::Action pub = *find(ActionsFor(EngineKind::Oracle, orders), "grant-select");
    CHECK(actions::WithInput(pub, L"public", Dialect::Oracle, error) && pub.statements[0].ends_with(L" TO PUBLIC"));
    actions::Action my = *find(ActionsFor(EngineKind::MySql, {"shop", "p", ObjectType::Procedure, {}}), "grant-execute");
    CHECK(actions::WithInput(my, L"app@10.0.0.%", Dialect::MySql, error));
    CHECK(my.statements[0] == L"GRANT EXECUTE ON PROCEDURE `shop`.`p` TO 'app'@'10.0.0.%'");
    actions::Action any = *find(ActionsFor(EngineKind::MySql, {"shop", "t", ObjectType::Table, {}}), "grant-select");
    CHECK(actions::WithInput(any, L"'app'", Dialect::MySql, error) && any.statements[0].ends_with(L"TO 'app'@'%'"));
    CHECK(!find(ActionsFor(EngineKind::Sqlite, {"main", "t", ObjectType::Table, {}}), "grant-select"));

    // Revoke from Grants rows: Oracle quotes the grantee; MySQL's comes quoted from the catalog.
    const auto revoke = actions::ActionsForGrants(
        EngineKind::Oracle, {{orders, "REPORTING", "SELECT", ""}, {orders, "PUBLIC", "UPDATE", "STATUS"}});
    CHECK_EQ(revoke.size(), static_cast<size_t>(1));
    if (!revoke.empty()) {
        CHECK(revoke[0].statements.size() == 2 && revoke[0].destructive);
        CHECK(revoke[0].statements[0] == L"REVOKE SELECT ON \"ACME\".\"ORDERS\" FROM \"REPORTING\"");
        CHECK(revoke[0].statements[1] == L"REVOKE UPDATE ON \"ACME\".\"ORDERS\" FROM PUBLIC");
        CHECK(revoke[0].effect.find(L"column grant") != std::wstring::npos);
    }
    const auto myRevoke = actions::ActionsForGrants(
        EngineKind::MySql, {{{"shop", "p", ObjectType::Procedure, {}}, "'app'@'%'", "EXECUTE", "whole schema"}});
    CHECK(!myRevoke.empty() && myRevoke[0].statements[0] == L"REVOKE EXECUTE ON `shop`.* FROM 'app'@'%'");
    CHECK(actions::ActionsForGrants(EngineKind::MySql, {{orders, "app; DROP", "SELECT", ""}}).empty());
    CHECK(actions::ActionsForGrants(EngineKind::Oracle, {{orders, "X", "SELECT; DROP", ""}}).empty());

    // Synonyms.
    actions::Action syn = *find(ActionsFor(EngineKind::Oracle, orders), "public-synonym");
    CHECK(actions::WithInput(syn, L"orders", Dialect::Oracle, error));
    CHECK(syn.statements[0] == L"CREATE PUBLIC SYNONYM ORDERS FOR \"ACME\".\"ORDERS\"");
    CHECK(actions::ActionsForSynonym(EngineKind::Oracle, {"PUBLIC", "ORDERS"})[0].statements[0] == L"DROP PUBLIC SYNONYM \"ORDERS\"");
    CHECK(actions::ActionsForSynonym(EngineKind::Oracle, {"APP", "ORDERS"})[0].statements[0] == L"DROP SYNONYM \"APP\".\"ORDERS\"");

    // Schema commands, and the DDL script's assembly.
    const auto schema = actions::ActionsForSchema(EngineKind::Oracle, "ACME");
    CHECK(find(schema, "recompile-invalid") && !find(schema, "recompile-invalid")->followUp.empty());
    CHECK(find(schema, "find-problems") && find(schema, "find-problems")->readOnly);
    CHECK(find(actions::ActionsForSchema(EngineKind::Sqlite, "main"), "integrity")->statements[0] == L"PRAGMA integrity_check");
    CHECK(actions::ActionsForSchema(EngineKind::MySql, "shop").empty());
    const std::wstring script = actions::AssembleSchemaScript(
        "ACME", {{"3", "Tables", "T", "\n  CREATE TABLE \"ACME\".\"T\" (n NUMBER);\n"}, {"5", "Foreign keys", "T", "ALTER TABLE x;"}});
    CHECK(script.find(L"\n-- Tables\n\nCREATE TABLE \"ACME\".\"T\" (n NUMBER);\n") != std::wstring::npos);
    CHECK(script.find(L"-- Foreign keys") > script.find(L"-- Tables"));
}

// Issues #43, #44: tables, indexes and constraints; the generated DML.
TEST(ObjectActionsForTablesIndexesAndConstraints) {
    using actions::ActionsFor;
    auto find = [](const std::vector<actions::Action>& list, const char* id) -> const actions::Action* {
        for (const auto& a : list)
            if (a.id == id) return &a;
        return nullptr;
    };
    const auto ora = ActionsFor(EngineKind::Oracle, {"ACME", "ORDERS", ObjectType::Table, {}});
    const auto my = ActionsFor(EngineKind::MySql, {"shop", "items", ObjectType::Table, {}});
    const auto lite = ActionsFor(EngineKind::Sqlite, {"main", "t", ObjectType::Table, {}});
    CHECK(find(ora, "truncate") && find(ora, "truncate")->statements[0] == L"TRUNCATE TABLE \"ACME\".\"ORDERS\"");
    CHECK(find(ora, "truncate")->destructive);
    CHECK(find(lite, "truncate") && find(lite, "truncate")->statements[0] == L"DELETE FROM \"t\"");
    CHECK(find(ora, "drop-purge") && find(ora, "drop-purge")->statements[0] == L"DROP TABLE \"ACME\".\"ORDERS\" PURGE");
    CHECK(find(ora, "drop-cascade") && find(ora, "drop-cascade")->listsUsedBy);
    CHECK(!find(my, "drop-purge") && !find(lite, "shrink"));
    // Read-only ones go straight to the editor; reports go there after the confirmation.
    CHECK(find(my, "count") && find(my, "count")->readOnly && find(my, "count")->resultInEditor);
    CHECK(find(my, "check") && find(my, "check")->readOnly);
    CHECK(find(my, "optimize") && !find(my, "optimize")->readOnly && find(my, "optimize")->resultInEditor);
    CHECK(!find(ora, "optimize") && !find(ora, "check"));
    CHECK(find(ora, "stats") && find(ora, "stats")->statements[0].find(L"GATHER_TABLE_STATS(ownname => 'ACME', tabname => 'ORDERS'") !=
                                     std::wstring::npos);
    CHECK(find(lite, "stats")->statements[0] == L"ANALYZE \"t\"");
    CHECK(find(lite, "vacuum") && find(lite, "vacuum")->statements[0] == L"VACUUM");
    // Values typed in: a rename, a comment with a quote in it, a copy's name.
    std::wstring error;
    actions::Action rename = *find(my, "rename");
    CHECK(rename.removesObject && actions::WithInput(rename, L"goods", Dialect::MySql, error));
    CHECK(rename.statements[0] == L"RENAME TABLE `shop`.`items` TO `shop`.`goods`");
    actions::Action comment = *find(ora, "comment");
    CHECK(actions::WithInput(comment, L"Bob's orders", Dialect::Oracle, error));
    CHECK(comment.statements[0] == L"COMMENT ON TABLE \"ACME\".\"ORDERS\" IS 'Bob''s orders'");
    actions::Action copy = *find(ora, "copy-structure");
    CHECK(copy.inputInitial == L"ORDERS_COPY" && actions::WithInput(copy, L"orders_copy", Dialect::Oracle, error));
    CHECK(copy.statements[0] == L"CREATE TABLE \"ACME\".ORDERS_COPY AS SELECT * FROM \"ACME\".\"ORDERS\" WHERE 1 = 0");
    actions::Action move = *find(ora, "move");
    CHECK(move.statements.size() == 2 && move.statements[1].find(L"status = 'UNUSABLE'") != std::wstring::npos);

    // Indexes.
    const auto ix = ActionsFor(EngineKind::Oracle, {"ACME", "IX", ObjectType::Index, "ORDERS"});
    CHECK(find(ix, "rebuild") && find(ix, "rebuild")->statements[0] == L"ALTER INDEX \"ACME\".\"IX\" REBUILD");
    CHECK(find(ix, "invisible") && find(ix, "invisible")->statements[0] == L"ALTER INDEX \"ACME\".\"IX\" INVISIBLE");
    actions::Action ixRename = *find(ActionsFor(EngineKind::MySql, {"shop", "ix", ObjectType::Index, "items"}), "rename");
    CHECK(actions::WithInput(ixRename, L"ix2", Dialect::MySql, error));
    CHECK(ixRename.statements[0] == L"ALTER TABLE `shop`.`items` RENAME INDEX `ix` TO `ix2`");
    CHECK(!find(ActionsFor(EngineKind::MySql, {"shop", "ix", ObjectType::Index, {}}), "rename"));
    CHECK(find(ActionsFor(EngineKind::Sqlite, {"main", "ix", ObjectType::Index, "t"}), "reindex"));

    // Constraints.
    using actions::ConstraintKind;
    CHECK(actions::ConstraintKindFromName("Primary key") == ConstraintKind::PrimaryKey);
    CHECK(actions::ConstraintKindFromName("FOREIGN KEY") == ConstraintKind::ForeignKey);
    const auto pk = actions::ActionsForConstraint(EngineKind::Oracle, {"ACME", "ORDERS", "ORDERS_PK", ConstraintKind::PrimaryKey});
    CHECK(find(pk, "disable") && find(pk, "disable")->statements[0] ==
                                     L"ALTER TABLE \"ACME\".\"ORDERS\" DISABLE CONSTRAINT \"ORDERS_PK\"");
    CHECK(find(pk, "disable-cascade") && find(pk, "drop-cascade"));
    CHECK(find(pk, "disable")->effect.find(L"foreign key") != std::wstring::npos);  // warns about the keys to it
    const auto fk = actions::ActionsForConstraint(EngineKind::Oracle, {"ACME", "ORDERS", "ORDERS_FK", ConstraintKind::ForeignKey});
    CHECK(!find(fk, "disable-cascade") && find(fk, "enable-novalidate"));
    CHECK(find(actions::ActionsForConstraint(EngineKind::MySql, {"shop", "items", "fk1", ConstraintKind::ForeignKey}), "drop")
              ->statements[0] == L"ALTER TABLE `shop`.`items` DROP FOREIGN KEY `fk1`");
    CHECK(find(actions::ActionsForConstraint(EngineKind::MySql, {"shop", "items", "PRIMARY", ConstraintKind::PrimaryKey}), "drop")
              ->statements[0] == L"ALTER TABLE `shop`.`items` DROP PRIMARY KEY");
    CHECK(actions::ActionsForConstraint(EngineKind::Sqlite, {"main", "t", "u", ConstraintKind::Unique}).empty());

    // Generated DML: key in the WHERE, the rest in the SET.
    std::vector<ColumnInfo> cols(3);
    cols[0].name = "ID";
    cols[0].key = "PRI";
    cols[1].name = "NAME";
    cols[2].name = "QTY";
    using actions::Generate;
    CHECK(actions::GenerateStatement(Generate::Update, L"T", cols, Dialect::Oracle) ==
          L"UPDATE T\nSET \"NAME\" = ?,\n    \"QTY\" = ?\nWHERE \"ID\" = ?");
    CHECK(actions::GenerateStatement(Generate::Delete, L"T", cols, Dialect::Oracle) == L"DELETE FROM T\nWHERE \"ID\" = ?");
    CHECK(actions::GenerateStatement(Generate::Merge, L"T", cols, Dialect::Oracle).find(L"ON (t.\"ID\" = s.\"ID\")") !=
          std::wstring::npos);
    CHECK(actions::GenerateStatement(Generate::Merge, L"t", cols, Dialect::MySql).find(L"ON DUPLICATE KEY UPDATE `NAME` = VALUES(`NAME`)") !=
          std::wstring::npos);
    CHECK(actions::GenerateStatement(Generate::Merge, L"t", cols, Dialect::Sqlite).find(L"ON CONFLICT (\"ID\") DO UPDATE SET") !=
          std::wstring::npos);
}

TEST(OracleClassifiesBlocksAndTransactions) {
    CHECK(Classify(L"BEGIN dbms_output.put_line('x'); END;") == StatementKind::Dml);
    CHECK(Classify(L"DECLARE n NUMBER; BEGIN NULL; END;") == StatementKind::Dml);
    CHECK(Classify(L"EXEC dbms_stats.gather_schema_stats(USER)") == StatementKind::Dml);
    CHECK(Classify(L"BEGIN") == StatementKind::Transaction);
    CHECK(Classify(L"ALTER SESSION SET nls_date_format = 'YYYY'") == StatementKind::Session);
    CHECK(Classify(L"COMMENT ON TABLE t IS 'x'") == StatementKind::Ddl);
    CHECK(IsPlSqlBlock(L"create or replace package body p as end;"));
    CHECK(!IsPlSqlBlock(L"create table t (n number)"));
}

// Issue #99: tables and their foreign keys, laid out with parents to the left.
TEST(ErDiagramLaysOutParentsFirst) {
    using namespace sqc::er;
    namespace design = sqc::design;
    auto table = [](std::string name, std::vector<std::string> columns, std::vector<design::ForeignKey> fks = {}) {
        design::Table t;
        t.schema = "shop";
        t.name = std::move(name);
        for (size_t i = 0; i < columns.size(); ++i) {
            design::Column c;
            c.name = columns[i];
            c.type = "INT";
            c.key = i == 0;
            t.columns.push_back(c);
        }
        t.foreignKeys = std::move(fks);
        return t;
    };
    const std::vector<design::Table> designs = {
        table("order_lines", {"id", "order_id", "product_id"},
              {{"fk_order", "order_id", "orders", "id", "", ""}, {"fk_product", "product_id", "shop.products", "id", "", ""}}),
        table("orders", {"id", "customer_id"}, {{"fk_customer", "customer_id", "customers", "id", "", ""}}),
        table("customers", {"id", "referred_by"}, {{"fk_referrer", "referred_by", "customers", "id", "", ""}}),
        table("products", {"id"}),
        table("audit", {"id", "note"}),
        table("elsewhere", {"id", "x"}, {{"fk_out", "x", "other.thing", "id", "", ""}})};
    Diagram d = Build(designs);
    CHECK_EQ(d.tables.size(), 6u);
    CHECK_EQ(d.links.size(), 4u);  // the key into another schema is not drawn
    for (auto& t : d.tables) t.h = Height(t);
    CHECK(d.tables[0].columns[1].foreign && d.tables[0].columns[2].foreign && !d.tables[0].columns[0].foreign);
    Layout(d);
    auto at = [&](const char* name) -> const Table& {
        for (const auto& t : d.tables)
            if (t.name == name) return t;
        return d.tables[0];
    };
    // Parents to the left of their children; the loose table underneath everything.
    CHECK(at("customers").x < at("orders").x && at("orders").x < at("order_lines").x);
    CHECK(at("products").x < at("order_lines").x);
    float l, t, r, b;
    Bounds(d, l, t, r, b);
    CHECK(at("audit").y > at("customers").y + at("customers").h && at("elsewhere").y == at("audit").y);
    // No two tables overlap.
    for (size_t i = 0; i < d.tables.size(); ++i)
        for (size_t j = i + 1; j < d.tables.size(); ++j) {
            const auto &p = d.tables[i], &q = d.tables[j];
            CHECK(p.x + p.w <= q.x || q.x + q.w <= p.x || p.y + p.h <= q.y || q.y + q.h <= p.y);
        }
    // A link runs from the referencing column's row to the referenced key's.
    for (const auto& link : d.links) {
        const auto route = Route(d, link);
        CHECK(route.size() >= 4 && (route.size() - 1) % 3 == 0);
        const Table& from = d.tables[link.from];
        CHECK(std::abs(route[0].y - (from.y + kHeaderH + link.fromColumns[0] * kRowH + kRowH / 2)) < 0.01f);
    }
    // One table and its neighbours.
    const Diagram focus = Build(designs, "orders");
    CHECK(focus.tables.size() == 3 && focus.links.size() == 3);  // customers' reference to itself comes too
    const std::string svg = ToSvg(d, "shop <test>");
    CHECK(svg.rfind("<?xml", 0) == 0 && svg.find("<title>shop &lt;test&gt;</title>") != std::string::npos);
    CHECK(svg.find(">order_lines</text>") != std::string::npos && svg.find("marker-end") != std::string::npos);
}

// Issue #126: a column both key and foreign key shows both; products, referenced only by
// order_lines, sits beside it rather than in the first column; and no line runs through a
// table it doesn't belong to, a link spanning columns included.
TEST(ErDiagramLinksGoRoundTables) {
    using namespace sqc::er;
    namespace design = sqc::design;
    auto table = [](std::string name, std::vector<std::string> columns, std::vector<design::ForeignKey> fks = {}, size_t keys = 1) {
        design::Table t;
        t.schema = "shop";
        t.name = std::move(name);
        for (size_t i = 0; i < columns.size(); ++i) {
            design::Column c;
            c.name = columns[i];
            c.type = "INT";
            c.key = i < keys;
            t.columns.push_back(c);
        }
        t.foreignKeys = std::move(fks);
        return t;
    };
    // Every sampled point of every line, outside every box but its own two (a little inset,
    // where a line meets its own table's side).
    auto clear = [](const Diagram& d) {
        for (const auto& l : d.links) {
            const auto r = Route(d, l);
            for (size_t k = 0; k + 3 < r.size(); k += 3)
                for (int s = 0; s <= 40; ++s) {
                    const float u = s / 40.0f, v = 1 - u;
                    const float x = v * v * v * r[k].x + 3 * v * v * u * r[k + 1].x + 3 * v * u * u * r[k + 2].x + u * u * u * r[k + 3].x;
                    const float y = v * v * v * r[k].y + 3 * v * v * u * r[k + 1].y + 3 * v * u * u * r[k + 2].y + u * u * u * r[k + 3].y;
                    for (size_t i = 0; i < d.tables.size(); ++i) {
                        if (i == l.from || i == l.to) continue;
                        const Table& t = d.tables[i];
                        if (x > t.x + 1 && x < t.x + t.w - 1 && y > t.y + 1 && y < t.y + t.h - 1) return false;
                    }
                }
        }
        return true;
    };
    auto laidOut = [](std::vector<design::Table> designs) {
        Diagram d = Build(designs);
        for (auto& t : d.tables) t.h = Height(t);
        Layout(d);
        return d;
    };
    auto at = [](const Diagram& d, const char* name) -> const Table& {
        for (const auto& t : d.tables)
            if (t.name == name) return t;
        return d.tables[0];
    };
    // The issue's schema, as on SQLite: order_line's key is (order_id, line_no), order_id
    // also its foreign key to orders.
    Diagram shop = laidOut({table("customer", {"id"}), table("orders", {"id", "customer_id"}, {{"fk_c", "customer_id", "customer", "id", "", ""}}),
                            table("order_line", {"order_id", "line_no", "product_id"},
                                  {{"fk_o", "order_id", "orders", "id", "", ""}, {"fk_p", "product_id", "product", "id", "", ""}}, 2),
                            table("product", {"id"})});
    const Table& line = at(shop, "order_line");
    CHECK(line.columns[0].key && line.columns[0].foreign && !line.columns[1].foreign && line.columns[2].foreign);
    CHECK(MarkWidth(line) > kMarkW && MarkWidth(at(shop, "orders")) == kMarkW);
    CHECK(at(shop, "product").x == at(shop, "orders").x);  // beside order_line, not with customer
    CHECK(clear(shop));
    const std::string svg = ToSvg(shop, "shop");
    CHECK(svg.find(">PK</text>") != std::string::npos && svg.find(">FK</text>") != std::string::npos);
    // a <- b <- c <- d, and d -> a straight across three columns: it goes through slots.
    Diagram chain = laidOut({table("a", {"id"}), table("b", {"id", "a_id"}, {{"f1", "a_id", "a", "id", "", ""}}),
                             table("c", {"id", "b_id"}, {{"f2", "b_id", "b", "id", "", ""}}),
                             table("d", {"id", "c_id", "a_id"}, {{"f3", "c_id", "c", "id", "", ""}, {"f4", "a_id", "a", "id", "", ""}})});
    CHECK(at(chain, "a").x < at(chain, "b").x && at(chain, "b").x < at(chain, "c").x && at(chain, "c").x < at(chain, "d").x);
    size_t spanning = 0;
    for (const auto& l : chain.links) spanning += l.via.size();
    CHECK_EQ(spanning, 2u);  // f4 crosses b's column and c's
    CHECK(clear(chain));
    for (size_t i = 0; i < chain.tables.size(); ++i)  // and the slots kept the tables apart
        for (size_t j = i + 1; j < chain.tables.size(); ++j) {
            const auto &p = chain.tables[i], &q = chain.tables[j];
            CHECK(p.x + p.w <= q.x || q.x + q.w <= p.x || p.y + p.h <= q.y || q.y + q.h <= p.y);
        }
}

// Issue #96: each engine's plan, asked for and read back as one tree.
TEST(PlansAreReadAsATree) {
    using namespace sqc::plan;
    using sqc::Dialect;
    auto table = [](std::vector<std::string> names, std::vector<std::vector<std::string>> rows) {
        sqc::ResultData d;
        for (auto& n : names) d.columns.push_back({n, "", false});
        for (auto& r : rows) {
            sqc::Row row;
            for (auto& v : r) row.push_back({v, v == "NULL"});
            d.rows.push_back(row);
        }
        return d;
    };
    // MySQL 8's EXPLAIN ANALYZE: an indented text tree, statistics per loop.
    const std::string tree =
        "-> Nested loop inner join  (cost=4.75 rows=10) (actual time=0.110..0.200 rows=10 loops=1)\n"
        "    -> Filter: (c.id is not null)  (cost=1.25 rows=10) (actual time=0.040..0.060 rows=10 loops=1)\n"
        "        -> Table scan on c  (cost=1.25 rows=10) (actual time=0.039..0.055 rows=10 loops=1)\n"
        "    -> Single-row index lookup on o using PRIMARY (id=c.id)  (cost=0.26 rows=1) (actual time=0.010..0.012 rows=1 loops=10)\n"
        "-> Select #2 (subquery in condition; run only once)\n"
        "    -> Index lookup on x  (cost=0.35 rows=1) (never executed)\n";
    Plan m = Parse(table({"EXPLAIN"}, {{tree}}), Dialect::MySql);
    CHECK_EQ(m.nodes.size(), 6u);
    CHECK(m.actual && m.costs);
    CHECK(m.nodes[0].operation == "Nested loop inner join" && m.nodes[0].depth == 0 && m.nodes[0].cost == 4.75);
    CHECK(m.nodes[2].operation == "Table scan on c" && m.nodes[2].depth == 2 && m.nodes[2].parent == m.nodes[1].id);
    CHECK(m.nodes[3].depth == 1 && m.nodes[3].parent == m.nodes[0].id && m.nodes[3].actualRows == 10 && m.nodes[3].starts == 10);
    CHECK(m.nodes[3].timeMs > 0.11 && m.nodes[3].timeMs < 0.13);  // 0.012 ms a loop, ten loops
    CHECK(m.nodes[4].depth == 0 && m.nodes[5].actualRows == 0);
    const auto shares = Shares(m);
    double sum = 0;
    for (double s : shares) sum += s;
    CHECK(sum > 0.99 && sum < 1.01);
    // Oracle's PLAN_TABLE rows, out of order: parents first all the same.
    Plan o = Parse(table({"ID", "PARENT_ID", "DEPTH", "OPERATION", "OBJECT", "COST", "ROWS", "BYTES", "ACCESS", "FILTER"},
                         {{"0", "NULL", "0", "SELECT STATEMENT", "NULL", "5", "10", "100", "NULL", "NULL"},
                          {"2", "1", "2", "TABLE ACCESS FULL", "S.T", "3", "10", "100", "NULL", "\"X\">1"},
                          {"1", "0", "1", "HASH JOIN", "NULL", "5", "10", "100", "\"A\"=\"B\"", "NULL"}}),
                   Dialect::Oracle);
    CHECK(o.nodes.size() == 3 && o.nodes[1].operation == "HASH JOIN" && o.nodes[2].depth == 2 && o.nodes[2].object == "S.T");
    CHECK(o.nodes[1].predicates == "access: \"A\"=\"B\"" && !o.actual && o.costs);
    const auto os = Shares(o);
    CHECK(os[1] > 0.39 && os[1] < 0.41 && os[2] > 0.59 && os[2] < 0.61);  // the join 2 of 5 itself, the scan 3
    // SQLite: id/parent, 0 the top.
    Plan s = Parse(table({"id", "parent", "notused", "detail"}, {{"2", "0", "0", "SCAN c"}, {"5", "0", "0", "SEARCH o USING INTEGER PRIMARY KEY (rowid=?)"}}),
                   Dialect::Sqlite);
    CHECK(s.nodes.size() == 2 && s.nodes[0].depth == 0 && s.nodes[1].operation.rfind("SEARCH", 0) == 0);
    // MariaDB's ANALYZE: flat, with r_rows.
    Plan a = Parse(table({"id", "select_type", "table", "type", "possible_keys", "key", "rows", "r_rows", "filtered", "r_filtered", "Extra"},
                         {{"1", "SIMPLE", "c", "ALL", "NULL", "NULL", "10", "10.00", "100.00", "50.00", "Using where"}}),
                   Dialect::MySql);
    CHECK(a.nodes.size() == 1 && a.actual && a.nodes[0].actualRows == 5 && a.nodes[0].operation == "SIMPLE, ALL (full scan)");
    // What is asked for, by server.
    const Server my8 = ParseServer(Dialect::MySql, "8.0.36"), my57 = ParseServer(Dialect::MySql, "5.7.44-log"),
                 maria = ParseServer(Dialect::MySql, "10.11.6-MariaDB-0+deb12u1"), ora = ParseServer(Dialect::Oracle, "Oracle 19c");
    CHECK(my8.major == 8 && my8.patch == 36 && maria.mariadb && maria.major == 10);
    CHECK(Statements(L"select 1;", my8, false, 1).statements[0] == L"EXPLAIN FORMAT=TREE select 1");
    CHECK(Statements(L"select 1", my8, true, 1).statements[0] == L"EXPLAIN ANALYZE select 1");
    CHECK(Statements(L"select 1", my57, false, 1).statements[0] == L"EXPLAIN select 1");
    CHECK(!Statements(L"select 1", my57, true, 1).error.empty());
    CHECK(Statements(L"select 1", maria, true, 1).statements[0] == L"ANALYZE select 1");
    // Running it is for queries only: never a change, never a lock.
    CHECK(!Statements(L"delete from t", my8, true, 1).error.empty());
    CHECK(!Statements(L"select * from t for update", ora, true, 1).error.empty());
    CHECK(Statements(L"delete from t", ora, false, 1).statements.size() == 2);  // an estimate of anything
    const auto run = Statements(L"with x as (select 1 a from dual) select a from x", ora, true, 77);
    CHECK(run.error.empty() && run.statements.size() == 2);
    CHECK(run.statements[0].find(L"with x as (select /*+ gather_plan_statistics */ /* sqc-plan-77 */ 1 a") != std::wstring::npos);
    CHECK(run.statements[1].find(L"sqc-plan-77") == std::wstring::npos);  // never finds itself
    CHECK(!Statements(L"select 1", ParseServer(Dialect::Sqlite, "3.45"), true, 1).error.empty());
    // SQL Server (issue #121): SHOWPLAN_ALL to estimate, STATISTICS PROFILE to run, each alone.
    const Server mssql = ParseServer(Dialect::SqlServer, "16.00.4135");
    const auto est = Statements(L"select 1", mssql, false, 1), act = Statements(L"select 1", mssql, true, 1);
    CHECK(est.statements.size() == 3 && est.statements[0] == L"SET SHOWPLAN_ALL ON" && est.statements[2] == L"SET SHOWPLAN_ALL OFF");
    CHECK(act.error.empty() && act.statements[0] == L"SET STATISTICS PROFILE ON" && act.statements[1] == L"select 1");
    CHECK(!Statements(L"update t set a = 1", mssql, true, 1).error.empty());
    // The profile: Rows and Executes in front of SHOWPLAN_ALL's columns; the statement's own row.
    const std::vector<std::string> cols = {"Rows", "Executes", "StmtText", "StmtId", "NodeId", "Parent", "PhysicalOp", "LogicalOp",
                                           "Argument", "DefinedValues", "EstimateRows", "EstimateIO", "EstimateCPU", "AvgRowSize",
                                           "TotalSubtreeCost", "OutputList", "Warnings", "Type", "Parallel", "EstimateExecutions"};
    Plan q = Parse(table(cols, {{"3", "1", "SELECT ...", "1", "1", "0", "NULL", "NULL", "NULL", "NULL", "3.0", "NULL", "NULL", "NULL", "4.6E-2", "NULL", "NULL", "SELECT", "0", "NULL"},
                                {"300", "1", "|--Merge Join", "1", "2", "1", "Merge Join", "Inner Join", "MERGE:([c].[id])=([o].[cid])", "NULL", "300.0", "0.0", "8.8E-3", "33", "1.9E-2", "[c].[name]", "NULL", "PLAN_ROW", "0", "1.0"},
                                {"40", "1", "|--Index Seek", "1", "3", "2", "Index Seek", "Index Seek", "OBJECT:([db].[sales].[customer].[ix_region] AS [c]), SEEK:([c].[region_id]=(2)) ORDERED FORWARD", "NULL", "40.0", "0.003", "0.0002", "37", "3.3E-3", "[c].[id]", "NULL", "PLAN_ROW", "0", "1.0"},
                                {"1471", "1", "|--Index Scan", "1", "4", "2", "Index Scan", "Index Scan", "OBJECT:([db].[sales].[orders].[ix_cust] AS [o]), ORDERED FORWARD", "NULL", "1500.0", "0.005", "0.0018", "11", "7.1E-3", "[o].[cid]", "NULL", "PLAN_ROW", "0", "1.0"}}),
                   Dialect::SqlServer);
    CHECK(q.nodes.size() == 4 && q.actual && q.costs);
    CHECK(q.nodes[0].operation == "SELECT" && q.nodes[0].depth == 0 && q.nodes[1].operation == "Merge Join (Inner Join)");
    CHECK(q.nodes[2].depth == 2 && q.nodes[2].parent == q.nodes[1].id && q.nodes[2].object == "sales.customer.ix_region AS c");
    CHECK(q.nodes[3].actualRows == 1471 && q.nodes[3].rows == 1500 && q.nodes[3].starts == 1 && q.nodes[3].bytes == 16500);
    CHECK(q.nodes[2].predicates.find("SEEK:") != std::string::npos);
    // SHOWPLAN_ALL alone: an estimate.
    Plan e = Parse(table({"StmtText", "StmtId", "NodeId", "Parent", "PhysicalOp", "LogicalOp", "Argument", "EstimateRows", "TotalSubtreeCost", "Type"},
                         {{"select 1", "1", "1", "0", "NULL", "NULL", "1", "1.0", "1E-6", "SELECT"},
                          {"|--Constant Scan", "1", "2", "1", "Constant Scan", "Constant Scan", "NULL", "1.0", "1E-6", "PLAN_ROW"}}),
                   Dialect::SqlServer);
    CHECK(e.nodes.size() == 2 && !e.actual && e.nodes[1].operation == "Constant Scan" && e.nodes[1].predicates.empty());
}

TEST(TopRowsAndExplainFollowTheDialect) {
    CHECK(TopRowsQuery(L"\"S\".\"T\"", 50, Dialect::Oracle) == L"SELECT *\nFROM \"S\".\"T\"\nFETCH FIRST 50 ROWS ONLY");
    CHECK(TopRowsQuery(L"`s`.`t`", 50, Dialect::MySql) == L"SELECT *\nFROM `s`.`t`\nLIMIT 50");
    const auto ora = ExplainStatements(L"select 1 from dual", Dialect::Oracle);
    CHECK_EQ(ora.size(), 2u);
    CHECK(ora[0] == L"EXPLAIN PLAN FOR select 1 from dual");
    CHECK(ExplainStatements(L"select 1", Dialect::Sqlite)[0] == L"EXPLAIN QUERY PLAN select 1");
    CHECK(ExplainStatements(L"select 1", Dialect::MySql)[0] == L"EXPLAIN select 1");
}

// --- Schema browser tabs (issue #34) ---------------------------------------------------------

// Issue #59: the session ids come from grid cells, so only digits reach the SQL.
TEST(KillStatementsAreBuiltFromNumbersOnly) {
    using sqc::EngineKind;
    using sqc::KillKind;
    CHECK_EQ(sqc::KillStatement(EngineKind::Oracle, "85", "4558", KillKind::Session), std::string("ALTER SYSTEM KILL SESSION '85,4558' IMMEDIATE"));
    CHECK_EQ(sqc::KillStatement(EngineKind::Oracle, "85", "4558", KillKind::Statement), std::string("ALTER SYSTEM CANCEL SQL '85,4558'"));
    CHECK_EQ(sqc::KillStatement(EngineKind::MySql, "5529", "", KillKind::Session), std::string("KILL CONNECTION 5529"));
    CHECK_EQ(sqc::KillStatement(EngineKind::MySql, "5529", "", KillKind::Statement), std::string("KILL QUERY 5529"));
    CHECK(sqc::KillStatement(EngineKind::Oracle, "85", "", KillKind::Session).empty());  // a SID alone is reused
    CHECK(sqc::KillStatement(EngineKind::Sqlite, "1", "1", KillKind::Session).empty());
    for (const char* bad : {"", "1; DROP TABLE t", "1,2", "-1", "12a", "1 "})
        CHECK(sqc::KillStatement(EngineKind::MySql, bad, "", KillKind::Session).empty());
    CHECK(sqc::KillStatement(EngineKind::Oracle, "85", "1' OR '1", KillKind::Session).empty());
    CHECK(!sqc::OwnSessionQuery(EngineKind::Oracle).empty());
    CHECK(sqc::OwnSessionQuery(EngineKind::Sqlite).empty());
}

TEST(DetailTabsDependOnEngineAndType) {
    using sqc::DetailTab;
    auto has = [](const std::vector<DetailTab>& v, DetailTab t) { return std::find(v.begin(), v.end(), t) != v.end(); };
    for (auto engine : {sqc::EngineKind::MySql, sqc::EngineKind::Sqlite, sqc::EngineKind::Oracle}) {
        const auto table = sqc::DetailTabsFor(engine, sqc::ObjectType::Table);
        CHECK(table.front() == DetailTab::Columns);  // what people look at first
        CHECK(table.back() == DetailTab::Ddl);       // the script last
        CHECK(has(table, DetailTab::Data));
        CHECK(has(table, DetailTab::Constraints));
        CHECK(has(table, DetailTab::Referential));
        CHECK(has(table, DetailTab::UsedBy));
    }
    // Only what the engine can answer.
    CHECK(has(sqc::DetailTabsFor(sqc::EngineKind::Oracle, sqc::ObjectType::Table), DetailTab::Synonyms));
    CHECK(!has(sqc::DetailTabsFor(sqc::EngineKind::MySql, sqc::ObjectType::Table), DetailTab::Synonyms));
    CHECK(!has(sqc::DetailTabsFor(sqc::EngineKind::Sqlite, sqc::ObjectType::Table), DetailTab::Grants));
    CHECK(has(sqc::DetailTabsFor(sqc::EngineKind::Oracle, sqc::ObjectType::Table), DetailTab::Auditing));
    // Code objects open on their code.
    const auto pkg = sqc::DetailTabsFor(sqc::EngineKind::Oracle, sqc::ObjectType::Package);
    CHECK(pkg.front() == DetailTab::Source);
    CHECK(has(pkg, DetailTab::Body));
    CHECK(sqc::DetailTabsFor(sqc::EngineKind::MySql, sqc::ObjectType::Procedure).front() == DetailTab::Source);

    sqc::ObjectType t{};
    CHECK(sqc::ObjectTypeFromName("PACKAGE BODY", t) && t == sqc::ObjectType::Package);
    CHECK(sqc::ObjectTypeFromName("base table", t) && t == sqc::ObjectType::Table);
    CHECK(sqc::ObjectTypeFromName("TRIGGER", t) && t == sqc::ObjectType::Trigger);
    CHECK(!sqc::ObjectTypeFromName("SYNONYM", t));
}
// Issue #83: the editor's find and replace.
TEST(FindInEditorText) {
    using sqc::FindAll;
    using sqc::FindOptions;
    const std::wstring text = L"select v$session.sid from V$SESSION\nwhere v = 1 and sid_x = 2;\n-- Sid";
    // Case-insensitive by default; matchCase narrows it.
    CHECK_EQ(FindAll(text, L"sid", {}).matches.size(), size_t(3));  // .sid, sid_x, Sid
    FindOptions cased;
    cased.matchCase = true;
    CHECK_EQ(FindAll(text, L"Sid", cased).matches.size(), size_t(1));
    // Whole word treats $ and # as part of a name: V is not found inside V$SESSION, and sid is
    // not found in sid_x.
    FindOptions word;
    word.wholeWord = true;
    const auto v = FindAll(text, L"v", word);
    CHECK_EQ(v.matches.size(), size_t(1));
    CHECK_EQ(text.substr(v.matches[0].offset, 7), std::wstring(L"v = 1 a"));
    CHECK_EQ(FindAll(text, L"sid", word).matches.size(), size_t(2));  // .sid and -- Sid
    // No overlapping matches; an empty pattern finds nothing.
    CHECK_EQ(FindAll(L"aaaa", L"aa", {}).matches.size(), size_t(2));
    CHECK(FindAll(text, L"", {}).matches.empty());
    // A range: only inside it (find in the selection).
    const uint32_t line2 = static_cast<uint32_t>(text.find(L'\n') + 1);
    CHECK_EQ(FindAll(text, L"sid", {}, line2, line2 + 26).matches.size(), size_t(1));

    // Regex: groups, ^ at line starts, and empty matches skipped rather than looped on.
    FindOptions re;
    re.regex = true;
    CHECK_EQ(FindAll(text, L"^\\w+", re).matches.size(), size_t(2));  // select, where (not --)
    CHECK(FindAll(text, L"x*", re).matches.size() == 1);               // the x of sid_x only
    const auto bad = FindAll(text, L"(sid", re);
    CHECK(bad.matches.empty());
    CHECK(!bad.error.empty());
    CHECK(FindAll(L"aaaa", L"a", {}, 0, UINT32_MAX, 3).truncated);
}

TEST(FindNextAndReplace) {
    using sqc::TextMatch;
    const std::vector<TextMatch> m = {{2, 3}, {10, 3}, {20, 3}};
    CHECK_EQ(sqc::NextMatch(m, 0, 0, false), 0);
    CHECK_EQ(sqc::NextMatch(m, 2, 5, false), 1);    // a selected match moves on
    CHECK_EQ(sqc::NextMatch(m, 21, 21, false), 0);  // wraps round
    CHECK_EQ(sqc::NextMatch(m, 10, 13, true), 0);
    CHECK_EQ(sqc::NextMatch(m, 2, 5, true), 2);     // wraps round backwards
    CHECK_EQ(sqc::NextMatch({}, 0, 0, false), -1);

    // Replace all is one span, from the first match to the end of the last, so it is one edit.
    const std::wstring text = L"x emp e, dept d where e.deptno = d.deptno";
    const auto all = sqc::ReplaceAll(text, L"deptno", L"dept_id", {});
    CHECK_EQ(all.count, size_t(2));
    CHECK_EQ(all.from, static_cast<uint32_t>(text.find(L"deptno")));
    CHECK_EQ(all.to, static_cast<uint32_t>(text.size()));
    CHECK_EQ(all.text, std::wstring(L"dept_id = d.dept_id"));
    // Regex groups in the replacement.
    sqc::FindOptions re;
    re.regex = true;
    const std::wstring cols = L"a.x, b.y";
    const auto swapped = sqc::ReplaceAll(cols, L"(\\w)\\.(\\w)", L"$2 /* $1 */", re);
    CHECK_EQ(cols.substr(0, swapped.from) + swapped.text + cols.substr(swapped.to), std::wstring(L"x /* a */, y /* b */"));
    const auto one = sqc::FindAll(cols, L"(\\w)\\.(\\w)", re).matches.at(1);
    CHECK_EQ(sqc::ReplacementFor(cols, one, L"(\\w)\\.(\\w)", L"$1_$2", re), std::wstring(L"b_y"));
    CHECK_EQ(sqc::ReplaceAll(cols, L"zzz", L"q", {}).count, size_t(0));
}

// Issue #86: the DBMS_OUTPUT block's answer, parts of whole lines and a "more" flag.
TEST(ServerOutputAnswersSplitIntoLines) {
    std::vector<std::optional<std::string>> answer(output::kBinds + 1);
    answer[0] = std::string("one\n\nthree\n");
    answer[1] = std::string("four\n");
    answer[output::kBinds] = std::string("0");
    bool more = true;
    const auto lines = output::ReadOutput(answer, more);
    CHECK(!more);
    CHECK_EQ(lines.size(), size_t(4));
    CHECK(lines.size() == 4 && lines[0] == "one" && lines[1].empty() && lines[2] == "three" && lines[3] == "four");
    answer[output::kBinds] = std::string("1");
    output::ReadOutput(answer, more);
    CHECK(more);
    // The block binds every part and the flag, and never reads a line it has no room for.
    const std::string block = output::OutputBlock();
    CHECK(block.find(":o" + std::to_string(output::kBinds + 1) + " := more") != std::string::npos);
    CHECK(block.find("dbms_output.get_line") != std::string::npos);
    CHECK(block.find("more := 1; exit;") < block.find("dbms_output.get_line"));
}

// Issue #87: bind and substitution variables found, keyed and filled in.
TEST(VariablesAreFoundPerEngine) {
    using vars::Find;
    // Oracle: :binds folded to upper case, once per statement; &subs anywhere but comments; not
    // in strings for binds; := is not one; DDL has none (a trigger's :new).
    auto s = Find({L"SELECT * FROM &&tab WHERE id = :id AND name = ':nope' AND other = :Id -- :c &d\n AND x = '&v.'",
                   L"BEGIN x := :out; END;", L"CREATE TRIGGER t BEFORE INSERT ON x FOR EACH ROW BEGIN :new.a := 1; END;"},
                  Dialect::Oracle);
    CHECK_EQ(s.statements.size(), size_t(3));
    CHECK_EQ(s.variables.size(), size_t(4));
    if (s.variables.size() == 4) {
        CHECK(s.variables[0].key == L"&TAB" && s.variables[0].name == L"&tab" && !s.variables[0].bind);
        CHECK(s.variables[1].key == L"&V" && !s.variables[1].bind);
        CHECK(s.variables[2].key == L":ID" && s.variables[2].name == L":id" && s.variables[2].bind);
        CHECK(s.variables[3].key == L":OUT");
    }
    CHECK_EQ(s.statements[0].binds.size(), size_t(1));
    CHECK(s.statements[0].binds.size() == 1 && s.statements[0].binds[0].driverName == L"ID");
    CHECK(s.statements[2].binds.empty());
    const std::wstring filled = vars::Substitute(s.statements[0], Dialect::Oracle, {{L"&TAB", L"emp"}, {L"&V", L"x"}});
    CHECK_EQ(filled, std::wstring(L"SELECT * FROM emp WHERE id = :id AND name = ':nope' AND other = :Id -- :c &d\n AND x = 'x'"));
    // No substitution in what has no name after the &, and none on other engines.
    CHECK(Find({L"SELECT 'Tom & Jerry' FROM dual"}, Dialect::Oracle).variables.empty());
    CHECK(Find({L"SELECT a & b FROM t"}, Dialect::MySql).variables.empty());
    // SQL*Plus SET DEFINE lines are taken out, with or without a ";", and honoured.
    s = Find({L"SET DEFINE OFF", L"SELECT 'R&D' FROM dual", L"set def on\nSELECT '&x' FROM dual"}, Dialect::Oracle);
    CHECK_EQ(s.statements.size(), size_t(2));
    CHECK(s.statements.size() == 2 && !s.statements[0].define && s.statements[0].text == L"SELECT 'R&D' FROM dual");
    CHECK(s.statements.size() == 2 && s.statements[1].define && s.statements[1].text == L"SELECT '&x' FROM dual");
    CHECK_EQ(s.variables.size(), size_t(1));
    CHECK(Find({L"SET DEFINE OFF"}, Dialect::Oracle).definesOnly);
    // MySQL: ? placeholders, each its own value, numbered across the run; @vars are the script's.
    s = Find({L"SELECT ?, '?', @x FROM t WHERE a = ? /* ? */", L"SELECT ?"}, Dialect::MySql);
    CHECK_EQ(s.variables.size(), size_t(3));
    CHECK(s.variables.size() == 3 && s.variables[2].name == L"?3" && s.variables[2].key == L"?#3");
    CHECK(s.statements[0].binds.size() == 2 && s.statements[0].binds[0].driverName.empty());
    // SQLite: every parameter form, named ones as written.
    s = Find({L"SELECT :a, $b, @c, ?, ?7, :a"}, Dialect::Sqlite);
    CHECK_EQ(s.variables.size(), size_t(5));
    CHECK_EQ(s.statements[0].binds.size(), size_t(5));
    CHECK(s.statements[0].binds.size() == 5 && s.statements[0].binds[0].driverName == L":a" &&
          s.statements[0].binds[4].driverName == L"?7");
    // Binds left out for an explain plan; substitutions kept.
    CHECK_EQ(Find({L"SELECT :a FROM &t"}, Dialect::Oracle, false).variables.size(), size_t(1));
}

TEST(VariableValuesAreChecked) {
    using T = BindValue::Type;
    CHECK(vars::CheckValue(T::Number, L"42").empty());
    CHECK(vars::CheckValue(T::Number, L" -1.5e3 ").empty());
    CHECK(vars::CheckValue(T::Number, L".5").empty());
    CHECK(!vars::CheckValue(T::Number, L"1,5").empty());
    CHECK(!vars::CheckValue(T::Number, L"1e").empty());
    CHECK(!vars::CheckValue(T::Number, L"").empty());
    CHECK(vars::CheckValue(T::Date, L"2024-02-29").empty());
    CHECK(vars::CheckValue(T::Date, L"2024-02-29 13:45").empty());
    CHECK(vars::CheckValue(T::Date, L"2024-02-29T13:45:10").empty());
    CHECK(!vars::CheckValue(T::Date, L"2023-02-29").empty());
    CHECK(!vars::CheckValue(T::Date, L"2024-13-01").empty());
    CHECK(!vars::CheckValue(T::Date, L"29/02/2024").empty());
    CHECK(vars::CheckValue(T::Text, L"anything").empty());
}

// Issue #88: the formatter's layout, and its promise - only whitespace and case change.
namespace {
std::wstring Fmt(std::wstring_view s, Dialect d, FormatOptions o = {}) {
    const FormatResult r = FormatSql(s, d, o);
    CHECK(r.ok);
    CHECK_EQ(FormatSql(r.text, d, o).text, r.text);  // formatting again changes nothing
    return r.text;
}
}  // namespace

TEST(FormatterLaysOutQueries) {
    CHECK_EQ(Fmt(L"select a, b, count(*) from t join u on u.id = t.id and u.x = 1 left outer join v on v.a=t.a "
                 L"where a = 1 and b between 1 and 2 or c in (1, 2) group by a, b order by a desc",
                 Dialect::MySql),
             std::wstring(L"SELECT a,\n    b,\n    COUNT(*)\nFROM t\nJOIN u ON u.id = t.id\n    AND u.x = 1\n"
                          L"LEFT OUTER JOIN v ON v.a = t.a\nWHERE a = 1\n    AND b BETWEEN 1 AND 2\n    OR c IN (1, 2)\n"
                          L"GROUP BY a,\n    b\nORDER BY a DESC"));
    CHECK_EQ(Fmt(L"SELECT * FROM (SELECT id FROM t WHERE x > 0) s WHERE s.id IN (SELECT id FROM u)", Dialect::Oracle),
             std::wstring(L"SELECT *\nFROM (\n    SELECT id\n    FROM t\n    WHERE x > 0\n) s\nWHERE s.id IN (\n"
                          L"    SELECT id\n    FROM u\n)"));
    CHECK_EQ(Fmt(L"insert into t (a, b) values (1, -2);\n\n\nupdate t set a = 1, b = 'x' where id = :id;delete from t where 1=0",
                 Dialect::Oracle),
             std::wstring(L"INSERT INTO t (a, b)\nVALUES (1, -2);\n\nUPDATE t\nSET a = 1,\n    b = 'x'\nWHERE id = :id;\n"
                          L"DELETE FROM t\nWHERE 1 = 0"));
    CHECK_EQ(Fmt(L"create table t (id integer primary key, name varchar(40) not null)", Dialect::Sqlite),
             std::wstring(L"CREATE TABLE t (\n    id INTEGER PRIMARY KEY,\n    name VARCHAR(40) NOT NULL\n)"));
    // Strings and comments as written; a line comment keeps its line end.
    CHECK_EQ(Fmt(L"select 'a  b' -- keep\n, x /* c  d */ from t", Dialect::MySql),
             std::wstring(L"SELECT 'a  b' -- keep\n    , x /* c  d */\nFROM t"));
    // CASE stays on its line; GRANT's SELECT, INSERT is no query.
    CHECK_EQ(Fmt(L"select case when a > 0 then 'p' else 'n' end as s from t", Dialect::Sqlite),
             std::wstring(L"SELECT CASE WHEN a > 0 THEN 'p' ELSE 'n' END AS s\nFROM t"));
    CHECK_EQ(Fmt(L"grant select, insert on t to u", Dialect::Oracle), std::wstring(L"GRANT SELECT, INSERT ON t TO u"));
    // Options: leading commas, lower case, two-space indent, AND/OR left where they are.
    FormatOptions o;
    o.commaFirst = true;
    o.keywords = FormatOptions::Case::Lower;
    o.indent = 2;
    o.breakAndOr = false;
    CHECK_EQ(Fmt(L"SELECT a, b FROM T WHERE a = 1 AND b = 2", Dialect::MySql, o),
             std::wstring(L"select a\n  , b\nfrom T\nwhere a = 1 and b = 2"));
    // MySQL: a table named like a keyword keeps its case (case-sensitive on some servers).
    CHECK_EQ(Fmt(L"select * from status", Dialect::MySql), std::wstring(L"SELECT *\nFROM status"));
}

TEST(FormatterIndentsBlocks) {
    CHECK_EQ(Fmt(L"CREATE OR REPLACE PROCEDURE p(n IN NUMBER) IS v NUMBER := 0; BEGIN IF n > 0 THEN v := 1; "
                 L"ELSIF n < 0 THEN v := -1; ELSE v := 0; END IF; FOR i IN 1..n LOOP v := v + i; END LOOP; "
                 L"SELECT COUNT(*) INTO v FROM t WHERE a = n; EXCEPTION WHEN OTHERS THEN NULL; END p;\n/",
                 Dialect::Oracle),
             std::wstring(L"CREATE OR REPLACE PROCEDURE p(n IN NUMBER) IS\n    v NUMBER := 0;\nBEGIN\n    IF n > 0 THEN\n"
                          L"        v := 1;\n    ELSIF n < 0 THEN\n        v := -1;\n    ELSE\n        v := 0;\n    END IF;\n"
                          L"    FOR i IN 1..n LOOP\n        v := v + i;\n    END LOOP;\n    SELECT COUNT(*)\n    INTO v\n"
                          L"    FROM t\n    WHERE a = n;\nEXCEPTION\n    WHEN OTHERS THEN\n        NULL;\nEND p;\n/"));
    CHECK_EQ(Fmt(L"declare x number; begin null; end;", Dialect::Oracle),
             std::wstring(L"DECLARE\n    x NUMBER;\nBEGIN\n    NULL;\nEND;"));
    // A SQL*Plus line stays a line; BEGIN alone is a transaction.
    CHECK_EQ(Fmt(L"SET DEFINE OFF\nselect 'R&D' from dual;", Dialect::Oracle),
             std::wstring(L"SET DEFINE OFF\nSELECT 'R&D'\nFROM dual;"));
    CHECK_EQ(Fmt(L"begin; select 1; commit;", Dialect::Sqlite), std::wstring(L"BEGIN;\nSELECT 1;\nCOMMIT;"));
    // MySQL routine with its own delimiter.
    CHECK_EQ(Fmt(L"DELIMITER $$\ncreate procedure p() begin declare n int default 0; while n < 3 do set n = n + 1; "
                 L"end while; end$$\nDELIMITER ;",
                 Dialect::MySql),
             std::wstring(L"DELIMITER $$\nCREATE PROCEDURE p()\nBEGIN\n    DECLARE n INT DEFAULT 0;\n    WHILE n < 3 DO\n"
                          L"        SET n = n + 1;\n    END WHILE;\nEND$$\nDELIMITER ;"));
}

// Whatever the SQL, the formatter either keeps every token or gives the text back unchanged,
// and a second pass changes nothing. Snippets chosen to trip a token-level layout.
TEST(FormatterKeepsTrickySql) {
    const struct {
        Dialect dialect;
        const wchar_t* sql;
    } cases[] = {
        {Dialect::Oracle, L"select q'[it's]', q'{a;b}' from dual"},
        {Dialect::Oracle, L"select a--b\nfrom t"},
        {Dialect::Oracle, L"select 1 - -1, 2--3\n, 4 from dual"},
        {Dialect::Oracle, L"select x from t where a<>b and c!=d and e<=f and g>=h"},
        {Dialect::Oracle, L"select e.*, rowid from emp e where e.sal > (select avg(sal) from emp) order by 1"},
        {Dialect::Oracle, L"select sum(x) over (partition by a order by b rows between unbounded preceding and current row) from t"},
        {Dialect::Oracle, L"merge into t using s on (t.id = s.id) when matched then update set t.v = s.v when not matched then insert (id, v) values (s.id, s.v)"},
        {Dialect::Oracle, L"with a as (select 1 x from dual), b as (select 2 y from dual) select * from a, b"},
        {Dialect::Oracle, L"create or replace trigger trg before insert or update on t referencing new as n for each row when (n.x > 0) begin :n.y := 1; end;"},
        {Dialect::Oracle, L"create or replace package body pk as procedure a is begin null; end a; function f return number is begin return case when 1 = 1 then 1 else 0 end; end f; end pk;"},
        {Dialect::Oracle, L"begin case x when 1 then y := 2; else y := 3; end case; end;"},
        {Dialect::Oracle, L"select /*+ index(t i) */ * from t for update nowait"},
        {Dialect::Oracle, L"exec dbms_output.put_line('&x')"},
        {Dialect::Oracle, L"select level from dual connect by level <= 10 start with 1 = 1"},
        {Dialect::MySql, L"select `select`, \"str\" , @v := 1, j->>'$.a' from `t t` # comment\nwhere x in (select y from z)"},
        {Dialect::MySql, L"select * from a natural join b straight_join c cross join d"},
        {Dialect::MySql, L"insert into t values (1, 'a'), (2, 'b') on duplicate key update v = values(v)"},
        {Dialect::MySql, L"select if(a, 1, 2), left(s, 3) from t limit 10, 20"},
        {Dialect::Sqlite, L"select * from t where a glob '*x*' and b is not null union all select * from u except select * from v"},
        {Dialect::Sqlite, L"create trigger tr after insert on t begin update u set n = n + 1; end;"},
        {Dialect::Sqlite, L"select :a, $b, ?3 from t where x = ? -- end"},
        {Dialect::Sqlite, L"select (1+2)*3, -(4), +5, 6/ 2, 'a'||'b' from t"},
        {Dialect::Oracle, L"select 1 from dual where a = 1 and (b = 2 or c = 3) and not exists (select 1 from t)"},
        {Dialect::Oracle, L"select case when a between 1 and 2 and b = 1 then 1 end from t where a between 1 and 2 and b = 3"},
        {Dialect::Oracle, L""},
        {Dialect::Oracle, L"-- only a comment"},
        {Dialect::Oracle, L"select 'unterminated"},
        {Dialect::Oracle, L"select (( from t"},
        {Dialect::Oracle, L"end; end if; ) ) else then"},
        {Dialect::MySql, L"x as\n  -----\n  -- get_perc_usage - Get\n"},
        {Dialect::MySql, L"select 1 -----\n -- x\n from t"},
    };
    for (const auto& c : cases) {
        const FormatResult r = FormatSql(c.sql, c.dialect, {});
        if (!r.ok) std::printf("    not formatted: %ls\n    rejected: [%ls]\n", c.sql, r.rejected.c_str());
        if (std::getenv("SQC_FORMAT_SHOW")) std::printf("----\n%ls\n", r.text.c_str());
        CHECK(r.ok);
        CHECK(FormatSql(r.text, c.dialect, {}).text == r.text);
    }
}

// SQC_FORMAT_CORPUS: a file listing .sql files, one a line, to format under each dialect (for
// trying the formatter on real code; skipped when unset).
TEST(FormatterKeepsACorpus) {
    const char* list = std::getenv("SQC_FORMAT_CORPUS");
    if (!list || !*list) SKIP("SQC_FORMAT_CORPUS not set");
    std::ifstream files(list);
    std::string path;
    int formatted = 0, refused = 0, unstable = 0;
    while (std::getline(files, path)) {
        if (!path.empty() && path.back() == '\r') path.pop_back();
        std::ifstream f(path, std::ios::binary);
        if (!f) continue;
        std::stringstream ss;
        ss << f.rdbuf();
        std::wstring text = Widen(ss.str());
        text.erase(std::remove(text.begin(), text.end(), L'\r'), text.end());
        for (Dialect d : {Dialect::Oracle, Dialect::MySql, Dialect::Sqlite}) {
            const FormatResult r = FormatSql(text, d, {});
            ++formatted;
            if (!r.ok) {
                ++refused;
                std::printf("    refused (%d): %s\n", static_cast<int>(d), path.c_str());
                // The first token that differs, to see why.
                const auto a = Lex(text, d), b = Lex(r.rejected, d);
                std::vector<std::wstring> x, y;
                std::vector<uint32_t> at;
                for (const auto& t : a)
                    if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Newline) {
                        x.push_back(text.substr(t.begin, t.end - t.begin));
                        at.push_back(t.begin);
                    }
                for (const auto& t : b)
                    if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Newline) y.push_back(r.rejected.substr(t.begin, t.end - t.begin));
                for (size_t k = 0; k < std::min(x.size(), y.size()); ++k)
                    if ([&] {
                            std::wstring p = ToUpperAscii(x[k]), q = ToUpperAscii(y[k]);
                            while (!p.empty() && p.back() == L' ') p.pop_back();
                            while (!q.empty() && q.back() == L' ') q.pop_back();
                            if (p == q) return false;
                            size_t at = 0;
                            while (at < p.size() && at < q.size() && p[at] == q[at]) ++at;
                            std::printf("      lengths %zu / %zu, differ at %zu: [%ls] / [%ls]\n", p.size(), q.size(), at,
                                        p.substr(at > 20 ? at - 20 : 0, 50).c_str(), q.substr(at > 20 ? at - 20 : 0, 50).c_str());
                            return true;
                        }()) {
                        auto show = [](std::wstring v) {
                            v = v.substr(0, 70);
                            for (auto& c : v)
                                if (c == L'\n') c = L'|';
                            return v;
                        };
                        { std::wstring src = text.substr(at[k] > 60 ? at[k] - 60 : 0, 100); for (auto& c : src) if (c == L'\n') c = L'|'; std::printf("      source: [%ls]\n", src.c_str()); }
                        std::printf("      token %zu: [%ls] became [%ls]; before: [%ls]\n", k, show(x[k]).c_str(),
                                    show(y[k]).c_str(), k ? show(x[k - 1]).c_str() : L"");
                        break;
                    }
                if (x.size() != y.size()) std::printf("      %zu tokens became %zu\n", x.size(), y.size());
            } else if (FormatSql(r.text, d, {}).text != r.text) {
                ++unstable;
                std::printf("    unstable (%d): %s\n", static_cast<int>(d), path.c_str());
                const std::wstring again = FormatSql(r.text, d, {}).text;
                size_t at = 0;
                while (at < again.size() && at < r.text.size() && again[at] == r.text[at]) ++at;
                std::wstring one = r.text.substr(at > 80 ? at - 80 : 0, 140), two = again.substr(at > 80 ? at - 80 : 0, 140);
                for (auto* v : {&one, &two})
                    for (auto& c : *v)
                        if (c == L'\n') c = L'|';
                std::printf("      once:  [%ls]\n      twice: [%ls]\n", one.c_str(), two.c_str());
            }
        }
    }
    std::printf("    %d formatted, %d refused, %d unstable\n", formatted, refused, unstable);
    CHECK_EQ(refused, 0);
    CHECK_EQ(unstable, 0);
}

// Issue #98: the MCP protocol answers what it should, and nothing reaches the app that the
// connection's capped access does not allow.
namespace {
struct FakeMcpBackend : sqc::mcp::Backend {
    std::vector<sqc::mcp::Connection> list;
    std::vector<sqc::assistant::ToolCall> calls;
    std::vector<sqc::mcp::Connection> Connections() override { return list; }
    sqc::mcp::Result Call(const sqc::mcp::Connection&, const sqc::assistant::ToolCall& call) override {
        calls.push_back(call);
        return {"rows", false};
    }
};
}  // namespace

TEST(McpProtocolAnswersAndRefuses) {
    namespace mcp = sqc::mcp;
    namespace json = sqc::json;
    using sqc::assistant::Access;
    CHECK(mcp::Cap(Access::Full) == Access::SchemaAndData);
    CHECK(mcp::Cap(Access::SchemaOnly) == Access::SchemaOnly);

    const json::Value init = json::Parse(mcp::Handle(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})", nullptr));
    CHECK(init.Get("id").AsInt() == 1);
    CHECK(init.Get("result").Get("protocolVersion").AsString() == "2025-03-26");
    CHECK(init.Get("result").Get("serverInfo").Get("name").AsString() == "harborfell-sql");
    CHECK(mcp::Handle(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", nullptr).empty());
    CHECK(json::Parse(mcp::Handle("not json", nullptr)).Get("error").Get("code").AsInt() == -32700);
    CHECK(json::Parse(mcp::Handle(R"({"jsonrpc":"2.0","id":"x","method":"resources/list"})", nullptr)).Get("error").Get("code").AsInt() == -32601);

    // Only read-only tools, each needing a connection.
    const json::Value tools = json::Parse(mcp::Handle(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})", nullptr)).Get("result").Get("tools");
    bool query = false, listed = false;
    for (const auto& t : tools.Items()) {
        const std::string name = t.Get("name").AsString();
        CHECK(name != "run_statement" && name != "commit" && name != "rollback");
        if (name == "list_connections") listed = true;
        if (name == "run_read_only_query") {
            query = true;
            CHECK(t.Get("inputSchema").Get("required").At(0).AsString() == "connection");
            CHECK(t.Get("inputSchema").Get("properties").Find("sql") != nullptr);
            CHECK(t.Get("annotations").Get("readOnlyHint").AsBool());
        }
    }
    CHECK(query && listed);

    auto call = [](mcp::Backend* b, const std::string& args, const char* tool = "run_read_only_query") {
        return json::Parse(mcp::Handle(std::string(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":")") + tool +
                                           R"(","arguments":)" + args + "}}",
                                       b))
            .Get("result");
    };
    // The app not running: a tool result saying so, not a protocol error.
    const json::Value down = call(nullptr, R"({"connection":"dev","sql":"SELECT 1"})");
    CHECK(down.Get("isError").AsBool());
    CHECK(down.Get("content").At(0).Get("text").AsString().find("isn't running") != std::string::npos);

    FakeMcpBackend b;
    b.list.push_back({"dev", "SQLite", "", Access::SchemaAndData, sqc::Dialect::Sqlite});
    b.list.push_back({"prod", "MySQL", "Production", Access::SchemaOnly, sqc::Dialect::MySql});
    CHECK(call(&b, "{}", "list_connections").Get("content").At(0).Get("text").AsString().find("- prod: MySQL, Production") != std::string::npos);
    CHECK(call(&b, R"({"connection":"other","sql":"SELECT 1"})").Get("isError").AsBool());
    CHECK(call(&b, R"({"connection":"prod","sql":"SELECT 1"})").Get("isError").AsBool());  // schema only: no queries
    CHECK(call(&b, R"({"connection":"dev","sql":"SELECT 1","extra":"x"})").Get("isError").AsBool());
    CHECK(call(&b, R"({"connection":"dev"})", "run_statement").Get("isError").AsBool());
    CHECK(b.calls.empty());
    const json::Value ok = call(&b, R"({"connection":"dev","sql":"SELECT 1"})");
    CHECK(!ok.Get("isError").AsBool());
    CHECK(b.calls.size() == 1);
    CHECK(b.calls[0].input.Find("connection") == nullptr);
    CHECK(b.calls[0].input.Get("sql").AsString() == "SELECT 1");
}

// --- SQL Server: T-SQL in the editor (issue #115) ----------------------------------------------

TEST(TsqlGoEndsBatchesAndBlocksGoWhole) {
    const std::wstring sql =
        L"SELECT N'a;b' AS [x;y]\nGO\n"
        L"DECLARE @n int = 1;\nSELECT @n;\ngo 2\n"
        L"CREATE PROCEDURE dbo.p AS\nBEGIN\n  SELECT 1;\n\n  SELECT 2;\nEND\nGO\n"
        L"BEGIN TRAN; UPDATE #work SET a = 1; COMMIT;\n"
        L"SELECT 'GO' AS going -- GO\n";
    const auto parts = SplitStatements(sql, Dialect::SqlServer);
    CHECK_EQ(parts.size(), 7u);
    CHECK(Slice(sql, parts[0]) == L"SELECT N'a;b' AS [x;y]");
    CHECK(Slice(sql, parts[1]) == L"DECLARE @n int = 1;\nSELECT @n;");  // variables live for one batch
    CHECK(Slice(sql, parts[2]) == L"CREATE PROCEDURE dbo.p AS\nBEGIN\n  SELECT 1;\n\n  SELECT 2;\nEND");
    CHECK(parts[2].blankLines.empty());  // F9 inside the procedure runs all of it
    CHECK(Slice(sql, parts[3]) == L"BEGIN TRAN");  // a statement, not a block
    CHECK(Slice(sql, parts[4]) == L"UPDATE #work SET a = 1");
    CHECK(Slice(sql, parts[5]) == L"COMMIT");
    CHECK(Slice(sql, parts[6]).rfind(L"SELECT 'GO' AS going", 0) == 0);  // GO in a string or comment is not one
    // Only T-SQL has GO: elsewhere it is a word like any other.
    CHECK_EQ(SplitStatements(L"SELECT 1\nGO\nSELECT 2", Dialect::MySql).size(), 1u);
}

TEST(TsqlLexesBracketsUnicodeStringsAndTempTables) {
    const std::wstring sql = L"SELECT [a]]b], N'it''s', #t.x, ##g FROM [dbo].[t]";
    std::vector<std::wstring> kinds;
    int strings = 0, quoted = 0, idents = 0;
    for (const Token& t : Lex(sql, Dialect::SqlServer)) {
        const std::wstring w = sql.substr(t.begin, t.end - t.begin);
        if (t.kind == TokenKind::String) {
            ++strings;
            CHECK(w == L"N'it''s'");
        }
        if (t.kind == TokenKind::Quoted) ++quoted;
        if (t.kind == TokenKind::Identifier && (w == L"#t" || w == L"##g")) ++idents;
    }
    CHECK_EQ(strings, 1);
    CHECK_EQ(quoted, 3);  // [a]]b], [dbo], [t]
    CHECK_EQ(idents, 2);
    CHECK(QuoteIdentifier(L"a]b", Dialect::SqlServer) == L"[a]]b]");
    CHECK(TopRowsQuery(L"[dbo].[t]", 50, Dialect::SqlServer) == L"SELECT TOP (50) *\nFROM [dbo].[t]");
    CHECK(HoldsLocks(L"SELECT * FROM t WITH (UPDLOCK) WHERE id = 1", Dialect::SqlServer));
    CHECK(!HoldsLocks(L"SELECT * FROM t WHERE id = 1", Dialect::SqlServer));
}

TEST(TsqlLiteralsAreUnicodeAndBinaryIsHex) {
    CHECK(edit::Literal(Cell{"caf\xC3\xA9"}, false, Dialect::SqlServer) == "N'caf\xC3\xA9'");
    CHECK(edit::Literal(Cell{"12"}, true, Dialect::SqlServer) == "12");
    Cell bytes{"0x0AFF"};
    bytes.binary = true;
    CHECK(edit::Literal(bytes, false, Dialect::SqlServer) == "0x0AFF");
    Cell none;
    none.null = true;
    CHECK(edit::Literal(none, false, Dialect::SqlServer) == "NULL");
}

// Issue #119: SQL Server's DDL from the designer - IDENTITY after the type, a computed column
// as its expression, renames by sp_rename, and a default change as one batch that looks the
// default constraint up rather than guessing its name.
TEST(TableDesignWritesSqlServerDdl) {
    using namespace sqc::design;
    using sqc::Dialect;
    using Column = sqc::design::Column;
    using Table = sqc::design::Table;
    Column id;
    id.name = "id";
    id.type = "int";
    id.nullable = false;
    id.extra = "IDENTITY(1,1)";
    CHECK(ColumnDefinition(id, Dialect::SqlServer) == "[id] int IDENTITY(1,1) NOT NULL");
    Column total;
    total.name = "total";
    total.type = "decimal(12,2)";
    total.extra = "AS ([qty]*[price]) PERSISTED";
    CHECK(ColumnDefinition(total, Dialect::SqlServer) == "[total] AS ([qty]*[price]) PERSISTED");
    Table before;
    before.schema = "sales";
    before.name = "item";
    Column qty;
    qty.name = qty.original = "qty";
    qty.type = "int";
    qty.defaultValue = "1";
    before.columns = {qty};
    Table after = before;
    after.name = "items";
    after.columns[0].name = "quantity";
    after.columns[0].defaultValue = "0";
    const Script s = Alter(before, after, Dialect::SqlServer);
    CHECK(s.error.empty());
    CHECK_EQ(s.statements.size(), 3u);
    CHECK(s.statements[0] == "EXEC sp_rename N'[sales].[item]', N'items', N'OBJECT'");
    CHECK(s.statements[1] == "EXEC sp_rename N'[sales].[items].[qty]', N'quantity', N'COLUMN'");
    CHECK(s.statements[2].find("sys.default_constraints") != std::string::npos && s.statements[2].find("N'quantity'") != std::string::npos &&
          s.statements[2].find("COALESCE(@df") != std::string::npos);
    // A computed column is not changed in place.
    Table computed = before;
    computed.columns[0].extra = "AS ([a]+1)";
    Table changed = computed;
    changed.columns[0].name = "b";
    CHECK(Alter(computed, changed, Dialect::SqlServer).error.find("computed") != std::string::npos);
}
// Issue #140: tnsnames.ora, as the Oracle client reads it.
TEST(TnsNamesParse) {
    using namespace sqc::tns;
    const std::wstring text =
        L"# the team's servers\r\n"
        L"ORCL, Orcl.World =\r\n"
        L"  (DESCRIPTION =\r\n"
        L"    (ADDRESS_LIST =\r\n"
        L"      (ADDRESS = (PROTOCOL = TCP)(HOST = dbserver)(PORT = 1522))  # primary\r\n"
        L"      (ADDRESS = (PROTOCOL = TCP)(HOST = standby)(PORT = 1523)))\r\n"
        L"    (CONNECT_DATA = (SERVICE_NAME = orclpdb1)))\r\n"
        L"\r\n"
        L"old=(description=(address=(protocol=tcp)(host=legacy))(connect_data=(sid=OLD)))\n"
        L"BROKEN = (DESCRIPTION = (ADDRESS = (HOST = x)\n"
        L"IFILE = \"C:\\shared\\tns # names.ora\"\n"
        L"after.world = (DESCRIPTION = (ADDRESS = (PROTOCOL = BEQ)(PROGRAM = oracle)))\n";
    const File f = Parse(text);
    CHECK_EQ(f.entries.size(), 4u);
    const Entry& a = f.entries[0];
    CHECK(a.alias == L"ORCL" && f.entries[1].alias == L"Orcl.World");
    CHECK(a.host == L"dbserver" && a.port == 1522 && a.service == L"orclpdb1" && a.addresses == 2);
    CHECK(a.descriptor.find(L"#") == std::wstring::npos && a.descriptor.find(L'\n') == std::wstring::npos);
    CHECK(a.descriptor.rfind(L"(DESCRIPTION=(ADDRESS_LIST=", 0) == 0);
    CHECK(Summary(a) == L"dbserver:1522/orclpdb1  \u00B7  2 addresses");
    const Entry& old = f.entries[2];
    CHECK(old.host == L"legacy" && old.port == 1521 && old.sid == L"OLD" && Summary(old) == L"legacy:1521 (SID OLD)");
    // A broken entry is reported and skipped, and the file goes on after it.
    CHECK(f.problems.size() == 1 && f.problems[0].find(L"line 10") == 0);
    CHECK(f.includes.size() == 1 && f.includes[0] == L"C:\\shared\\tns # names.ora");
    const Entry& bequeath = f.entries[3];
    CHECK(bequeath.alias == L"after.world" && bequeath.host.empty() && Summary(bequeath) == bequeath.descriptor);
    // Names match without case, and a bare name finds its one .domain entry.
    CHECK(Find(f.entries, L"orcl") == &f.entries[0]);
    CHECK(Find(f.entries, L"AFTER") == &f.entries[3]);
    CHECK(Find(f.entries, L"nowhere") == nullptr);
    CHECK(Find(f.entries, L"orcl.world") == &f.entries[1]);
}
// Issue #140: who signs in without a password of the app's.
TEST(ExternalSignIn) {
    sqc::ConnectionProfile p;
    p.engine = sqc::EngineKind::Oracle;
    p.user = L"scott";
    CHECK(!p.ExternalSignIn());
    p.user = L" / ";
    CHECK(p.ExternalSignIn());
    p.user = L"/ AS SYSDBA";
    CHECK(p.ExternalSignIn());
    p.user = L"";
    CHECK(!p.ExternalSignIn());  // Oracle needs a user; empty is not the external login
    p.engine = sqc::EngineKind::SqlServer;
    CHECK(p.ExternalSignIn());  // Windows sign-in (issue #115)
    p.engine = sqc::EngineKind::MySql;
    CHECK(!p.ExternalSignIn());
}