// The Claude assistant's protocol and safety logic (issues #13, #14, #15), without a network:
// canned server-sent event streams stand in for the API.

#include <algorithm>
#include <string>

#include "Assistant.h"
#include "Copilot.h"
#include "Json.h"
#include "TestFramework.h"
#include "Text.h"

using namespace sqc;
using namespace sqc::assistant;

namespace {

// Feeds an SSE transcript through the parser into an accumulator, in awkward chunk sizes.
StreamAccumulator Replay(const std::string& transcript, size_t chunk) {
    StreamAccumulator acc;
    SseParser parser;
    for (size_t i = 0; i < transcript.size(); i += chunk)
        parser.Feed(std::string_view(transcript).substr(i, chunk),
                    [&](const std::string& e, const std::string& d) { acc.OnEvent(e, d); });
    return acc;
}

std::string Ev(const std::string& name, const std::string& data) { return "event: " + name + "\ndata: " + data + "\n\n"; }

}  // namespace

TEST(JsonRoundTripsExactly) {
    // A thinking signature must go back byte for byte, and numbers keep their digits.
    const std::string text =
        R"({"type":"thinking","thinking":"","signature":"EqQBCkgIAhABGAIiQ+/=","n":12345678901234567,"f":0.1,"a":[true,false,null],"o":{}})";
    CHECK_EQ(json::Dump(json::Parse(text)), text);
}

TEST(JsonParsesEscapesAndSurrogates) {
    const json::Value v = json::Parse(R"({"s":"a\"b\\c\n\u00e9\ud83d\ude00\t"})");
    CHECK_EQ(v.Get("s").AsString(), std::string("a\"b\\c\n\xC3\xA9\xF0\x9F\x98\x80\t"));
    CHECK_EQ(json::Dump(v), std::string("{\"s\":\"a\\\"b\\\\c\\n\xC3\xA9\xF0\x9F\x98\x80\\t\"}"));
    bool threw = false;
    try {
        json::Parse("{\"a\":1,}");
    } catch (const json::ParseError&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(json::Parse("[]").IsArray());
}

TEST(SseParserHandlesAnyChunking) {
    const std::string transcript = ": keep-alive\r\nevent: ping\r\ndata: {\"type\":\"ping\"}\r\n\r\n" +
                                   Ev("message_stop", R"({"type":"message_stop"})");
    for (size_t chunk : {1, 2, 7, 1000}) {
        std::vector<std::string> names;
        SseParser parser;
        for (size_t i = 0; i < transcript.size(); i += chunk)
            parser.Feed(std::string_view(transcript).substr(i, chunk),
                        [&](const std::string& e, const std::string&) { names.push_back(e); });
        CHECK_EQ(names.size(), 2u);
        CHECK_EQ(names[0], std::string("ping"));
        CHECK_EQ(names[1], std::string("message_stop"));
    }
}

TEST(StreamBuildsTextThinkingAndToolUse) {
    const std::string t =
        Ev("message_start",
           R"({"type":"message_start","message":{"model":"claude-opus-5-5","usage":{"input_tokens":120,"cache_read_input_tokens":40,"output_tokens":1}}})") +
        Ev("content_block_start", R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}})") +
        Ev("content_block_delta", R"({"type":"content_block_delta","index":0,"delta":{"type":"signature_delta","signature":"sig=="}})") +
        Ev("content_block_stop", R"({"type":"content_block_stop","index":0})") +
        Ev("content_block_start", R"({"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}})") +
        Ev("content_block_delta", R"({"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"Let me "}})") +
        Ev("content_block_delta", R"({"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"look."}})") +
        Ev("content_block_stop", R"({"type":"content_block_stop","index":1})") +
        Ev("content_block_start",
           R"({"type":"content_block_start","index":2,"content_block":{"type":"tool_use","id":"toolu_1","name":"describe_table","input":{}}})") +
        Ev("content_block_delta",
           R"({"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"{\"schema\": \"mi"}})") +
        Ev("content_block_delta",
           R"({"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"sc\", \"table\": \"items\"}"}})") +
        Ev("content_block_stop", R"({"type":"content_block_stop","index":2})") +
        Ev("message_delta", R"({"type":"message_delta","delta":{"stop_reason":"tool_use"},"usage":{"output_tokens":57}})") +
        Ev("message_stop", R"({"type":"message_stop"})");
    for (size_t chunk : {3, 64, 100000}) {
        StreamAccumulator acc = Replay(t, chunk);
        CHECK(acc.started && acc.finished);
        CHECK_EQ(acc.model, std::string("claude-opus-5-5"));
        CHECK_EQ(acc.stopReason, std::string("tool_use"));
        CHECK_EQ(acc.usage.input, 120u);
        CHECK_EQ(acc.usage.cacheRead, 40u);
        CHECK_EQ(acc.usage.output, 57u);
        CHECK_EQ(acc.Text(), std::string("Let me look."));
        CHECK_EQ(acc.content.Size(), 3u);
        CHECK_EQ(acc.content.At(0).Get("signature").AsString(), std::string("sig=="));
        const auto calls = ToolCalls(acc.content);
        CHECK_EQ(calls.size(), 1u);
        CHECK_EQ(calls[0].id, std::string("toolu_1"));
        CHECK_EQ(calls[0].input.Get("schema").AsString(), std::string("misc"));
        CHECK_EQ(calls[0].input.Get("table").AsString(), std::string("items"));
        // Echoed unchanged when there was no fallback.
        CHECK(EchoContent(acc.content) == acc.content);
    }
}

TEST(StreamRecordsErrorsAndRefusals) {
    StreamAccumulator acc = Replay(
        Ev("error", R"({"type":"error","error":{"type":"overloaded_error","message":"Overloaded"}})"), 5);
    CHECK_EQ(acc.errorType, std::string("overloaded_error"));
    StreamAccumulator refused = Replay(
        Ev("message_start", R"({"type":"message_start","message":{"model":"claude-opus-5-5","usage":{"input_tokens":5}}})") +
            Ev("message_delta", R"({"type":"message_delta","delta":{"stop_reason":"refusal","stop_details":{"category":"cyber"}}})") +
            Ev("message_stop", R"({"type":"message_stop"})"),
        9);
    CHECK_EQ(refused.stopReason, std::string("refusal"));
    CHECK_EQ(refused.refusalCategory, std::string("cyber"));
}

TEST(EchoLeavesOutWhatCameBeforeAFallback) {
    const json::Value content = json::Parse(R"([
        {"type":"thinking","thinking":"","signature":"a"},
        {"type":"text","text":"Partial"},
        {"type":"tool_use","id":"t0","name":"list_schemas","input":{}},
        {"type":"fallback","from":{"model":"claude-opus-5-5"},"to":{"model":"claude-opus-5"}},
        {"type":"thinking","thinking":"","signature":"b"},
        {"type":"text","text":""},
        {"type":"tool_use","id":"t1","name":"list_schemas","input":{}}])");
    const json::Value echo = EchoContent(content);
    CHECK_EQ(echo.Size(), 4u);  // text, fallback, thinking b, tool_use t1 - the empty text dropped
    CHECK_EQ(echo.At(0).Get("type").AsString(), std::string("text"));
    CHECK_EQ(echo.At(1).Get("type").AsString(), std::string("fallback"));
    CHECK_EQ(echo.At(2).Get("signature").AsString(), std::string("b"));
    const auto calls = ToolCalls(content);
    CHECK_EQ(calls.size(), 1u);
    CHECK_EQ(calls[0].id, std::string("t1"));
}

TEST(ReadOnlyGuardAcceptsOnlyOneQuery) {
    std::wstring stmt;
    std::string error;
    CHECK(CheckReadOnlyQuery(L"  SELECT * FROM t WHERE a = ';' ; ", Dialect::MySql, stmt, error));
    CHECK_EQ(stmt, std::wstring(L"SELECT * FROM t WHERE a = ';'"));
    CHECK(CheckReadOnlyQuery(L"WITH x AS (SELECT 1 AS n) SELECT n FROM x", Dialect::Sqlite, stmt, error));
    CHECK(CheckReadOnlyQuery(L"SHOW TABLES", Dialect::MySql, stmt, error));
    CHECK(CheckReadOnlyQuery(L"-- comment\nselect 1 from dual", Dialect::Oracle, stmt, error));

    const wchar_t* refused[] = {
        L"DELETE FROM t",
        L"SELECT 1; DROP TABLE t",
        L"UPDATE t SET a = 1",
        L"WITH x AS (SELECT 1) DELETE FROM t",
        L"DROP TABLE t",
        L"SET autocommit = 1",
        L"BEGIN NULL; END;",
        L"CALL p()",
        L"",
    };
    for (const wchar_t* sql : refused) {
        error.clear();
        CHECK(!CheckReadOnlyQuery(sql, Dialect::MySql, stmt, error));
        CHECK(!error.empty());
    }
    // MySQL runs the inside of /*! */ - the lexer sees a comment - so it is refused outright.
    CHECK(!CheckReadOnlyQuery(L"SELECT 1 /*!50000 , (SELECT 2) */", Dialect::MySql, stmt, error));
    CHECK(!CheckReadOnlyQuery(L"SELECT * FROM t INTO OUTFILE 'x'", Dialect::MySql, stmt, error));
    CHECK(!CheckReadOnlyQuery(L"SELECT a INTO @v FROM t", Dialect::MySql, stmt, error));
}

TEST(ToolInputsAreCheckedAgainstTheirSchema) {
    std::string error;
    auto call = [](const char* name, const char* input) { return ToolCall{"id", name, json::Parse(input)}; };
    CHECK(ValidateToolInput(call("describe_table", R"({"schema":"misc","table":"items"})"), Access::SchemaOnly, error));
    CHECK(ValidateToolInput(call("list_objects", R"({"schema":"misc","name_filter":""})"), Access::SchemaOnly, error));
    CHECK(ValidateToolInput(call("list_schemas", R"({})"), Access::SchemaOnly, error));
    CHECK(!ValidateToolInput(call("describe_table", R"({"schema":"misc"})"), Access::SchemaOnly, error));
    CHECK(!ValidateToolInput(call("describe_table", R"({"schema":"misc","table":"x","extra":1})"), Access::SchemaOnly, error));
    CHECK(!ValidateToolInput(call("describe_table", R"({"schema":"misc","table":5})"), Access::SchemaOnly, error));
    CHECK(!ValidateToolInput(call("drop_everything", R"({})"), Access::SchemaAndData, error));
    // Row data needs the connection's "Schema and data" level, whatever Claude asks for.
    CHECK(!ValidateToolInput(call("run_read_only_query", R"({"sql":"SELECT 1"})"), Access::SchemaOnly, error));
    CHECK(ValidateToolInput(call("run_read_only_query", R"({"sql":"SELECT 1"})"), Access::SchemaAndData, error));
    CHECK(!ValidateToolInput(call("list_schemas", R"({})"), Access::Off, error));

    CHECK_EQ(ToolDefinitions(Access::Off).Size(), 0u);
    CHECK_EQ(ToolDefinitions(Access::SchemaOnly).Size(), 5u);
    const json::Value all = ToolDefinitions(Access::SchemaAndData);
    CHECK_EQ(all.Size(), 6u);
    for (const auto& tool : all.Items()) {
        CHECK(tool.Get("strict").AsBool());
        CHECK(tool.Get("input_schema").Get("additionalProperties") == json::Value(false));
    }
}

// Issue #63: git tools only with a git folder, and no argument that git could take as an
// option or a way out of the instance folder.
TEST(GitToolInputsCannotEscapeTheFolder) {
    std::string error;
    auto call = [](const char* name, const char* input) { return ToolCall{"id", name, json::Parse(input)}; };
    CHECK_EQ(ToolDefinitions(Access::SchemaOnly, true).Size(), 16u);
    CHECK_EQ(ToolDefinitions(Access::Off, true).Size(), 0u);
    CHECK(!ValidateToolInput(call("git_status", "{}"), Access::SchemaOnly, error, false));  // no git folder
    CHECK(ValidateToolInput(call("git_status", "{}"), Access::SchemaOnly, error, true));
    CHECK(GroupOf("git_push") == ToolGroup::GitWrite && GroupOf("git_diff") == ToolGroup::GitRead &&
          GroupOf("get_ddl") == ToolGroup::Database);

    CHECK(ValidateToolInput(call("git_diff", R"({"from":"HEAD~2","to":"main","path":"HR/procedure"})"), Access::SchemaOnly, error, true));
    CHECK(ValidateToolInput(call("git_diff", R"({"from":"","to":"","path":""})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_diff", R"({"from":"--output=x","to":"","path":""})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_diff", R"({"from":"a..b","to":"","path":""})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_log", R"({"path":"../other"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_log", R"({"path":"C:/Windows"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_log", R"j({"path":":(top)"})j"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_log", R"({"path":"*"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_show_file", R"({"revision":"HEAD:x","path":"a.sql"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_create_branch", R"({"name":"-f"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_commit", R"({"message":"","paths":""})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_commit", R"({"message":"Fix","paths":"a.sql\n../b.sql"})"), Access::SchemaOnly, error, true));
    CHECK(ValidateToolInput(call("git_commit", R"({"message":"Fix","paths":" a.sql \r\nHR\\b.sql\n"})"), Access::SchemaOnly, error, true));

    // git_compare_database (issue #67): both fields may be empty; an object name is not a revision.
    CHECK(ValidateToolInput(call("git_compare_database", R"({"schema":"","object":""})"), Access::SchemaOnly, error, true));
    CHECK(ValidateToolInput(call("git_compare_database", R"({"schema":"ACME","object":"My Proc"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_compare_database", R"({"schema":"ACME"})"), Access::SchemaOnly, error, true));
    CHECK(!ValidateToolInput(call("git_compare_database", R"({"schema":"","object":""})"), Access::SchemaOnly, error, false));
    CHECK(GroupOf("git_compare_database") == ToolGroup::GitRead);

    std::string path = R"(.\HR\procedure\)";
    CHECK(CheckRepoPath(path, error) && path == "HR/procedure");
    path = "";
    CHECK(CheckRepoPath(path, error) && path == ".");
    const auto paths = SplitPaths(" a.sql \r\n\nHR/b.sql");
    CHECK(paths.size() == 2 && paths[0] == "a.sql" && paths[1] == "HR/b.sql");
}

TEST(AccessDefaultsFollowTheEnvironment) {
    ConnectionProfile p;
    p.environment = Environment::Development;
    CHECK(EffectiveAccess(p) == Access::SchemaOnly);
    p.environment = Environment::Production;
    CHECK(EffectiveAccess(p) == Access::Off);
    p.assistantAccess = 2;
    CHECK(EffectiveAccess(p) == Access::SchemaAndData);
}

// Issue #69: the database-changing tools are offered only at Full access, outside Read only
// mode, and the app's own checks say what each statement does and when the user is asked.
TEST(AssistantWriteToolsNeedFullAccessAndAMode) {
    std::string error;
    auto call = [](const char* name, const char* input) { return ToolCall{"id", name, json::Parse(input)}; };
    CHECK_EQ(ToolDefinitions(Access::SchemaAndData, false, Mode::Auto).Size(), 6u);  // not Full: none
    CHECK_EQ(ToolDefinitions(Access::Full, false, Mode::ReadOnly).Size(), 6u);
    CHECK_EQ(ToolDefinitions(Access::Full, false, Mode::Ask).Size(), 9u);
    CHECK(GroupOf("run_statement") == ToolGroup::DatabaseWrite && GroupOf("commit") == ToolGroup::DatabaseWrite);
    const auto stmt = call("run_statement", R"({"sql":"DELETE FROM t WHERE id = 1"})");
    CHECK(!ValidateToolInput(stmt, Access::SchemaAndData, error, false, Mode::Auto));
    CHECK(!ValidateToolInput(stmt, Access::Full, error, false, Mode::ReadOnly));
    CHECK(ValidateToolInput(stmt, Access::Full, error, false, Mode::Ask));
    CHECK(ValidateToolInput(call("commit", "{}"), Access::Full, error, false, Mode::Auto));
    // Full access reads data too.
    CHECK(ValidateToolInput(call("run_read_only_query", R"({"sql":"SELECT 1"})"), Access::Full, error));

    ConnectionProfile p;
    CHECK(EffectiveMode(p) == Mode::Ask);
    p.assistantMode = 3;
    CHECK(EffectiveMode(p) == Mode::Auto);
    p.assistantAccess = 3;
    CHECK(EffectiveAccess(p) == Access::Full);
    // Issue #70: never Full on Production, so the change tools are never offered there.
    p.environment = Environment::Production;
    CHECK(EffectiveAccess(p) == Access::SchemaAndData);
    CHECK_EQ(ToolDefinitions(EffectiveAccess(p), false, Mode::Auto).Size(), 6u);
    p.environment = Environment::Test;
    CHECK(EffectiveAccess(p) == Access::Full);
}

TEST(AssistantStatementsAreClassified) {
    StatementCheck c;
    std::string error;
    auto check = [&](const wchar_t* sql, Dialect d = Dialect::Oracle) { return CheckStatement(sql, d, c, error); };

    CHECK(check(L"SELECT * FROM t") && c.change == Change::Read);
    CHECK(check(L"SELECT * FROM t FOR UPDATE") && c.change == Change::Data);
    CHECK(check(L"INSERT INTO t VALUES (1);") && c.change == Change::Data && c.risk.empty() && c.statement.find(L';') == std::wstring::npos);
    CHECK(check(L"UPDATE t SET a = 1 WHERE id = 2") && c.change == Change::Data);
    CHECK(check(L"UPDATE t SET a = 1") && c.change == Change::Destructive && !c.risk.empty());
    CHECK(check(L"delete from t") && c.change == Change::Destructive);
    CHECK(check(L"DELETE FROM t -- WHERE id = 1") && c.change == Change::Destructive);  // a WHERE in a comment is none
    CHECK(check(L"CREATE TABLE x (id NUMBER)") && c.change == Change::Structure && c.commitsFirst && c.risk.empty());
    CHECK(check(L"CREATE TABLE x (id INTEGER)", Dialect::Sqlite) && !c.commitsFirst);
    CHECK(check(L"DROP TABLE x") && c.change == Change::Destructive);
    CHECK(check(L"TRUNCATE TABLE x") && c.change == Change::Destructive);
    CHECK(check(L"ALTER TABLE x DROP COLUMN y") && c.change == Change::Destructive);
    CHECK(check(L"ALTER TABLE x ADD (y NUMBER)") && c.change == Change::Structure);
    CHECK(check(L"CREATE OR REPLACE TABLE x (id INT)", Dialect::MySql) && c.change == Change::Destructive);
    CHECK(check(L"CREATE OR REPLACE VIEW v AS SELECT 1 AS n FROM dual") && c.change == Change::Structure);

    // A PL/SQL unit is one statement, its inner semicolons and all, with or without the slash.
    CHECK(check(L"CREATE OR REPLACE FUNCTION f RETURN NUMBER IS\nBEGIN\n  COMMIT;\n  RETURN 1;\nEND;\n/") &&
          c.change == Change::Structure && c.risk.empty());  // creating code doesn't run its COMMIT
    CHECK(check(L"BEGIN\n  p;\nEND;") && c.change == Change::Code && c.risk.empty());
    CHECK(check(L"BEGIN\n  DELETE FROM t WHERE 1 = 1;\n  COMMIT;\nEND;") && c.change == Change::Code && !c.risk.empty());
    CHECK(check(L"BEGIN EXECUTE IMMEDIATE 'DROP TABLE t'; END;") && !c.risk.empty());
    CHECK(check(L"CALL p(1)", Dialect::MySql) && c.change == Change::Code);

    CHECK(!check(L""));
    CHECK(!check(L"INSERT INTO t VALUES (1); INSERT INTO t VALUES (2)"));
    CHECK(!check(L"COMMIT"));
    CHECK(!check(L"ROLLBACK"));
    CHECK(!check(L"SET autocommit = 1", Dialect::MySql));
    CHECK(!check(L"/*! DROP TABLE t */ SELECT 1", Dialect::MySql));
}

TEST(AssistantApprovalFollowsTheMode) {
    StatementCheck data, ddl, drop, read, code;
    std::string error;
    CHECK(CheckStatement(L"UPDATE t SET a = 1 WHERE id = 2", Dialect::Oracle, data, error));
    CHECK(CheckStatement(L"CREATE TABLE x (id NUMBER)", Dialect::Oracle, ddl, error));
    CHECK(CheckStatement(L"DROP TABLE x", Dialect::Oracle, drop, error));
    CHECK(CheckStatement(L"SELECT 1 FROM dual", Dialect::Oracle, read, error));
    CHECK(CheckStatement(L"BEGIN p; END;", Dialect::Oracle, code, error));
    auto asks = [](const StatementCheck& c, Mode m, bool production = false, bool pending = false, bool autocommit = false) {
        return !ApprovalReason(c, m, production, pending, autocommit).empty();
    };
    // Reads never ask; Ask asks for every change.
    CHECK(!asks(read, Mode::Ask) && !asks(read, Mode::Auto, true));
    CHECK(asks(data, Mode::Ask) && asks(ddl, Mode::Ask) && asks(code, Mode::Ask));
    // Auto data runs data changes only.
    CHECK(!asks(data, Mode::AutoData) && asks(ddl, Mode::AutoData) && asks(code, Mode::AutoData));
    // Auto runs the rest, but not a drop, nor anything on Production.
    CHECK(!asks(data, Mode::Auto) && !asks(ddl, Mode::Auto) && !asks(code, Mode::Auto));
    CHECK(asks(drop, Mode::Auto));
    CHECK(asks(data, Mode::Auto, true) && asks(ddl, Mode::Auto, true));
    // DDL that would commit the user's pending changes, and a change with autocommit on, ask.
    CHECK(asks(ddl, Mode::Auto, false, true));
    CHECK(!asks(data, Mode::Auto, false, true));
    CHECK(asks(data, Mode::Auto, false, false, true) && asks(code, Mode::Auto, false, false, true));
}

TEST(MarkdownBlocksAndInlineSpans) {
    const auto blocks = ParseMarkdown(
        L"# Plan\nFirst line\nsame paragraph.\n\n- one\n  more of one\n- two\n1. first\n\n```sql\nSELECT 1;\n\nSELECT 2;\n```\n| a | b |\n|---|---|\n> quoted");
    CHECK_EQ(blocks.size(), 8u);
    CHECK(blocks[0].kind == MdBlock::Kind::Heading);
    CHECK_EQ(blocks[1].text, std::wstring(L"First line same paragraph."));
    CHECK(blocks[2].kind == MdBlock::Kind::Bullet);
    CHECK_EQ(blocks[2].text, std::wstring(L"one more of one"));
    CHECK(blocks[4].kind == MdBlock::Kind::Numbered);
    CHECK_EQ(blocks[4].number, 1);
    CHECK(blocks[5].kind == MdBlock::Kind::Code);
    CHECK_EQ(blocks[5].lang, std::wstring(L"sql"));
    CHECK_EQ(blocks[5].text, std::wstring(L"SELECT 1;\n\nSELECT 2;"));
    CHECK(blocks[6].kind == MdBlock::Kind::Table);
    CHECK(blocks[7].kind == MdBlock::Kind::Quote);

    // A reply still streaming: the open fence runs to the end.
    const auto partial = ParseMarkdown(L"Try:\n```sql\nSELECT *");
    CHECK_EQ(partial.size(), 2u);
    CHECK_EQ(partial[1].text, std::wstring(L"SELECT *"));

    const auto spans = ParseInline(L"Use **an index** on `items.id`, not SELECT *.");
    CHECK_EQ(spans.size(), 5u);
    CHECK(spans[1].bold && spans[1].text == L"an index");
    CHECK(spans[3].code && spans[3].text == L"items.id");
    CHECK_EQ(spans[4].text, std::wstring(L", not SELECT *."));
}

TEST(RequestBodyCarriesModelToolsAndFallback) {
    RequestSettings s;
    s.model = ModelId(1);
    s.effort = EffortId(2);
    json::Value messages = json::Value::MakeArray();
    json::Value m = json::Value::MakeObject();
    m["role"] = "user";
    m["content"] = "hi";
    messages.Push(m);
    const json::Value body = json::Parse(BuildRequestBody(s, "system text", ToolDefinitions(Access::SchemaOnly), messages));
    CHECK_EQ(body.Get("model").AsString(), std::string("claude-sonnet-5-5"));
    CHECK(body.Get("stream").AsBool());
    CHECK_EQ(body.Get("thinking").Get("type").AsString(), std::string("adaptive"));
    CHECK_EQ(body.Get("output_config").Get("effort").AsString(), std::string("high"));
    CHECK_EQ(body.Get("fallbacks").AsString(), std::string("default"));
    CHECK_EQ(body.Get("tools").Size(), 5u);
    CHECK_EQ(body.Get("messages").Size(), 1u);
    // No tools key at all when there are none (an empty array is a 400 waiting to happen).
    const json::Value bare = json::Parse(BuildRequestBody(s, "x", ToolDefinitions(Access::Off), messages));
    CHECK(bare.Find("tools") == nullptr);
    CHECK(DescribeHttpError(401, R"({"type":"error","error":{"type":"authentication_error","message":"invalid x-api-key"}})")
              .find(L"401") != std::wstring::npos);

    // Out of API credit is a plain 400; it is told apart by its message and explained, with a
    // button to the Console (issue #62). Any other 400 keeps the API's text and gets no button.
    const std::string noCredit =
        R"({"type":"error","error":{"type":"invalid_request_error","message":"Your credit balance is too low to access the Anthropic API. Please go to Plans & Billing to upgrade or purchase credits."}})";
    CHECK(DescribeHttpError(400, noCredit).find(L"separate from a Claude Pro") != std::wstring::npos);
    CHECK(HttpErrorAction(400, noCredit).url == kClaudeConsoleUrl);
    CHECK(!HttpErrorAction(401, "").url.empty());
    const std::string other = R"({"type":"error","error":{"type":"invalid_request_error","message":"max_tokens: too large"}})";
    CHECK(DescribeHttpError(400, other).find(L"max_tokens") != std::wstring::npos);
    CHECK(HttpErrorAction(400, other).url.empty());
    CHECK(HttpErrorAction(500, noCredit).url.empty());
}

// Issues #63 and #64: the prompt mentions git only with a git folder, and says truthfully which
// changes the user has let run without asking (the app enforces it; Claude only needs to know).
TEST(SystemPromptDescribesTheGitApprovalLevel) {
    Context c;
    c.connected = true;
    c.access = Access::SchemaOnly;
    CHECK(SystemPrompt(c).find("git_commit") == std::string::npos);
    c.git = true;
    CHECK(SystemPrompt(c).find("Each one is shown to the user") != std::string::npos);
    c.gitApproval = 1;
    CHECK(SystemPrompt(c).find("commits and branch changes run without asking") != std::string::npos);
    c.gitApproval = 2;
    CHECK(SystemPrompt(c).find("let them run without asking") != std::string::npos);
    CHECK(SystemPrompt(c).find("Production connection the user is always asked") != std::string::npos);
}

// --- GitHub Copilot as the provider (issue #105) ------------------------------------------------

TEST(CopilotSeesOnlyTheAppsTools) {
    const auto args = copilot::Arguments();
    CHECK(!args.empty() && args.front() == L"--acp");
    auto at = std::find(args.begin(), args.end(), L"--available-tools");
    CHECK(at != args.end());
    // Everything after it is one of the app's tools, by the name Copilot gives an MCP tool.
    size_t ours = 0;
    for (auto i = at + 1; i != args.end(); ++i, ++ours) CHECK(i->rfind(L"harborfell-chat-", 0) == 0);
    CHECK_EQ(ours, copilot::ToolNames().size());
    for (const wchar_t* name : {L"harborfell-chat-run_read_only_query", L"harborfell-chat-run_statement", L"harborfell-chat-write_step",
                                L"harborfell-chat-git_commit"})
        CHECK(std::find(args.begin(), args.end(), name) != args.end());
    CHECK(std::find(args.begin(), args.end(), L"--disable-builtin-mcps") != args.end());
    CHECK(std::find(args.begin(), args.end(), L"--no-custom-instructions") != args.end());
    // tools/list gives the same set, with MCP's inputSchema.
    const json::Value tools = copilot::ChatTools();
    CHECK_EQ(tools.Size(), copilot::ToolNames().size());
    CHECK(tools.At(0).Get("inputSchema").IsObject());
}

TEST(CopilotToolsOfferedAsClaudesAre) {
    Context c;
    std::string why;
    CHECK(!copilot::Offered("list_objects", c, why));  // not connected
    c.connected = true;
    c.access = Access::SchemaOnly;
    CHECK(copilot::Offered("list_objects", c, why));
    CHECK(!copilot::Offered("run_read_only_query", c, why));
    CHECK(why.find("schema only") != std::string::npos);
    c.access = Access::Full;
    c.mode = Mode::ReadOnly;
    CHECK(copilot::Offered("run_read_only_query", c, why));
    CHECK(!copilot::Offered("run_statement", c, why));
    CHECK(why.find("Read only") != std::string::npos);
    c.mode = Mode::Ask;
    CHECK(copilot::Offered("run_statement", c, why));
    CHECK(!copilot::Offered("git_status", c, why));  // no git folder
    c.git = true;
    CHECK(copilot::Offered("git_status", c, why));
    c.scripts = true;  // issue #71: steps, not run_statement
    CHECK(!copilot::Offered("run_statement", c, why));
    CHECK(copilot::Offered("write_step", c, why));
    CHECK(!copilot::Offered("powershell", c, why));
}

TEST(CopilotMessagesParse) {
    using Kind = copilot::Incoming::Kind;
    auto r = copilot::Parse(R"({"jsonrpc":"2.0","id":3,"result":{"stopReason":"end_turn"}})");
    CHECK(r.kind == Kind::Response);
    CHECK_EQ(r.result.Get("stopReason").AsString(), std::string("end_turn"));
    auto u = copilot::Parse(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s1","update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Hello"}}}})");
    CHECK(u.kind == Kind::Update);
    CHECK_EQ(u.session, std::string("s1"));
    CHECK_EQ(u.update, std::string("agent_message_chunk"));
    CHECK_EQ(u.text, std::string("Hello"));
    // As the CLI (1.0.129) sent them in the probe of issue #105.
    auto call = copilot::Parse(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s1","update":{"sessionUpdate":"tool_call","toolCallId":"call_1","title":"harborfell-chat-list_objects","kind":"read","status":"pending","rawInput":{}}}})");
    CHECK(call.kind == Kind::Update && copilot::IsOurToolCall(call));
    auto other = call;
    other.title = "powershell";
    CHECK(!copilot::IsOurToolCall(other));
    other.title = "harborfell-chat-powershell";  // our prefix, not our tool
    CHECK(!copilot::IsOurToolCall(other));
    auto perm = copilot::Parse(
        R"({"jsonrpc":"2.0","id":0,"method":"session/request_permission","params":{"sessionId":"s1","toolCall":{"toolCallId":"call_1","title":"list_objects","kind":"other"},"options":[{"optionId":"allow_once","kind":"allow_once","name":"Allow once"},{"optionId":"allow_always","kind":"allow_always","name":"Always allow"},{"optionId":"reject_once","kind":"reject_once","name":"Deny"}]}})");
    CHECK(perm.kind == Kind::Permission);
    CHECK_EQ(perm.toolCallId, std::string("call_1"));
    CHECK(copilot::Parse(R"({"jsonrpc":"2.0","id":9,"method":"fs/read_text_file","params":{"path":"C:\\x"}})").kind == Kind::Request);
    CHECK(copilot::Parse(R"({"jsonrpc":"2.0","method":"github.com/copilot/sessionEvent","params":{}})").kind == Kind::Notification);
    CHECK(copilot::Parse("not json").kind == Kind::Invalid);
}

TEST(CopilotPermissionsOnlyForTheAppsCalls) {
    auto perm = copilot::Parse(
        R"({"jsonrpc":"2.0","id":0,"method":"session/request_permission","params":{"sessionId":"s1","toolCall":{"toolCallId":"call_1","title":"list_objects"},"options":[{"optionId":"a1","kind":"allow_once"},{"optionId":"a2","kind":"allow_always"},{"optionId":"r1","kind":"reject_once"},{"optionId":"r2","kind":"reject_always"}]}})");
    CHECK_EQ(copilot::PermissionOption(perm, {"call_1"}), std::string("a1"));  // never "always"
    CHECK_EQ(copilot::PermissionOption(perm, {}), std::string("r1"));           // not a call we saw
    auto shell = perm;
    shell.title = "powershell";
    CHECK_EQ(copilot::PermissionOption(shell, {"call_1"}), std::string("r1"));  // our call id, not our tool
    auto noReject = copilot::Parse(
        R"({"jsonrpc":"2.0","id":0,"method":"session/request_permission","params":{"toolCall":{"toolCallId":"x","title":"view"},"options":[{"optionId":"a1","kind":"allow_once"}]}})");
    CHECK(copilot::PermissionOption(noReject, {}).empty());  // answered as cancelled
    const std::string reply = copilot::PermissionReply(json::Value(0), "");
    CHECK(reply.find("\"cancelled\"") != std::string::npos);
}

TEST(CopilotSessionCarriesTheTokenInTheEnvironment) {
    const std::string s = copilot::NewSession(2, L"C:\\work", L"C:\\app\\SQLClient.UI.exe", L"\\\\.\\pipe\\HarborfellSQL-chat-x", "secret123");
    const json::Value v = json::Parse(s);
    const json::Value& server = v.Get("params").Get("mcpServers").At(0);
    CHECK_EQ(server.Get("name").AsString(), std::string("harborfell-chat"));
    CHECK_EQ(server.Get("args").At(0).AsString(), std::string("--chat-tools"));
    CHECK_EQ(server.Get("env").At(0).Get("value").AsString(), std::string("secret123"));
    CHECK(json::Dump(server.Get("args")).find("secret123") == std::string::npos);
    CHECK_EQ(v.Get("params").Get("cwd").AsString(), std::string("C:\\work"));
}

TEST(CopilotPromptCarriesContextWhenItChanges) {
    CHECK_EQ(copilot::PromptText("ctx", "ctx", "Why is this slow?"), std::string("Why is this slow?"));
    const std::string first = copilot::PromptText("ctx", "", "Why?");
    CHECK(first.find("<harborfell-sql-context>\nctx\n</harborfell-sql-context>") == 0);
    CHECK(first.size() > 4 && first.substr(first.size() - 4) == "Why?");
}

TEST(CopilotErrorsSaySignIn) {
    bool signIn = false;
    json::Value e = json::Parse(R"({"code":-32000,"message":"Authentication required"})");
    copilot::DescribeError(e, signIn);
    CHECK(signIn);
    e = json::Parse(R"({"code":-32603,"message":"Internal error"})");
    const std::wstring m = copilot::DescribeError(e, signIn);
    CHECK(!signIn);
    CHECK(m.find(L"Internal error") != std::wstring::npos);
}

namespace {
struct FakeTools : copilot::ToolBackend {
    std::string name, input;
    copilot::ToolResult Call(const std::string& n, const json::Value& in) override {
        name = n;
        input = json::Dump(in);
        return {"3 tables", false};
    }
};
}  // namespace

TEST(CopilotToolHelperRelaysEveryCall) {
    FakeTools fake;
    const json::Value init = json::Parse(copilot::HandleToolMessage(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})", fake));
    CHECK_EQ(init.Get("result").Get("serverInfo").Get("name").AsString(), std::string("harborfell-chat"));
    CHECK(copilot::HandleToolMessage(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", fake).empty());
    const json::Value list = json::Parse(copilot::HandleToolMessage(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})", fake));
    CHECK_EQ(list.Get("result").Get("tools").Size(), copilot::ToolNames().size());
    const json::Value call = json::Parse(copilot::HandleToolMessage(
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"list_objects","arguments":{"schema":"shop"}}})", fake));
    CHECK_EQ(fake.name, std::string("list_objects"));
    CHECK(fake.input.find("shop") != std::string::npos);
    CHECK_EQ(call.Get("result").Get("content").At(0).Get("text").AsString(), std::string("3 tables"));
    CHECK(!call.Get("result").Get("isError").AsBool());
}