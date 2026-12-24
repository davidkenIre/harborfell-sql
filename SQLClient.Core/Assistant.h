#pragma once

// The Claude assistant's logic that needs no network and no window (issues #13, #14, #15):
// reading the Messages API's server-sent events into a reply, the rules for echoing a reply
// back as history, the tool definitions and their input checks, the read-only guard every
// query from Claude passes through, Markdown for the chat panel, and the request body.
//
// There is no official C++ SDK for the Claude API, so the app speaks HTTP to POST
// /v1/messages itself (SQLClient.Data/ClaudeClient). Everything protocol-shaped lives here so
// the tests can feed it canned event streams; Docs/engineering-notes.md records the request
// shape and why each field is there.

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"
#include "Json.h"
#include "Sql.h"

namespace sqc::assistant {

// --- Server-sent events --------------------------------------------------------------------

// Splits a byte stream into events. Bytes arrive in arbitrary chunks (a line, or an event,
// can be cut anywhere), so the parser buffers until a blank line ends each event.
class SseParser {
public:
    using Handler = std::function<void(const std::string& event, const std::string& data)>;
    void Feed(std::string_view bytes, const Handler& onEvent);

private:
    void Line(std::string_view line, const Handler& onEvent);
    std::string buffer_, event_, data_;
    bool hasData_ = false;
};

// --- One streamed reply --------------------------------------------------------------------

struct Usage {
    uint64_t input = 0, output = 0, cacheRead = 0, cacheWrite = 0;
    Usage& operator+=(const Usage& o) {
        input += o.input;
        output += o.output;
        cacheRead += o.cacheRead;
        cacheWrite += o.cacheWrite;
        return *this;
    }
    uint64_t Total() const { return input + output + cacheRead + cacheWrite; }
};

// Builds the assistant message from the stream's events, block by block, exactly as the API
// would have returned it whole - thinking blocks with their signatures included, because
// they must be passed back unchanged on the next request of a tool loop.
class StreamAccumulator {
public:
    void OnEvent(const std::string& event, const std::string& data);

    json::Value content = json::Value::MakeArray();  // the message's content blocks
    std::string model, stopReason, refusalCategory;
    std::string errorType, errorMessage;  // an "error" event mid-stream (overloaded, ...)
    Usage usage;
    bool started = false;  // message_start seen
    bool finished = false;  // message_stop seen
    bool fellBack = false;  // a server-side fallback switched models during this reply

    std::string Text() const;      // the text blocks, joined: what the panel shows
    bool Changed() { const bool c = changed_; changed_ = false; return c; }

private:
    std::vector<std::string> partialJson_;  // tool_use input fragments, by block index
    bool changed_ = false;
};

// The content to send back as this reply's history entry. After a server-side fallback
// mid-reply the API requires the thinking and tool_use blocks before the last "fallback"
// block to be left out (they belong to the model that declined), and the fallback block
// itself kept in place; everything after it echoes as is.
json::Value EchoContent(const json::Value& content);

struct ToolCall {
    std::string id, name;
    json::Value input;
};
// The tool_use blocks Claude wants answered: those after the last fallback block.
std::vector<ToolCall> ToolCalls(const json::Value& content);

// --- Tools (issue #14) ---------------------------------------------------------------------

// What a connection lets the assistant see (issue #15). Stored per profile. Full (issue #69)
// adds changing the database, as far as the chat's Mode allows: the connection is the ceiling,
// the mode the everyday choice, so a connection never raised to Full can't be changed
// whatever mode a chat is in.
enum class Access { Off = 0, SchemaOnly = 1, SchemaAndData = 2, Full = 3 };
Access EffectiveAccess(const ConnectionProfile& profile);
const wchar_t* AccessName(Access access);

// --- Changing the database (issue #69) -----------------------------------------------------

// How much the assistant may change without asking, on a Full access connection. Modelled on
// Claude Code's modes. Each saved connection remembers its own; new ones start in Ask.
enum class Mode { ReadOnly = 0, Ask = 1, AutoData = 2, Auto = 3 };
Mode EffectiveMode(const ConnectionProfile& profile);
const wchar_t* ModeName(Mode mode);
const wchar_t* ModeDescription(Mode mode);  // one line, for the mode menu

// What a statement does, from its words alone (the lexer's tokens, not a parse).
enum class Change {
    Read,         // a query that changes nothing and holds no locks
    Data,         // INSERT, UPDATE, DELETE, MERGE; a query that locks rows or writes INTO
    Structure,    // CREATE, ALTER, GRANT, ...; session settings
    Code,         // a PL/SQL block, CALL or EXEC: whatever the code does
    Destructive,  // DROP, TRUNCATE, ALTER ... DROP, CREATE OR REPLACE TABLE, DELETE/UPDATE without WHERE
};
struct StatementCheck {
    std::wstring statement;  // the one statement, without its delimiter
    Change change = Change::Read;
    std::wstring risk;            // why it is always asked about, whatever the mode; empty if nothing
    bool commitsFirst = false;    // DDL on Oracle and MySQL commits the open transaction first
};
// Accepts exactly one statement. Refused: none or several (one per call, so each is checked
// and approved on its own), transaction control (the commit and rollback tools do that, so
// COMMIT can't arrive unasked inside run_statement), and MySQL executable comments, which run
// on the server but read as comments here.
bool CheckStatement(std::wstring_view sql, Dialect dialect, StatementCheck& check, std::string& error);
// Why the user must be asked before it runs, or empty when the mode lets it run at once.
// Always asked: anything that changes something on Production; risk; DDL that would commit
// the user's uncommitted changes; a change with autocommit on, which would commit it - Auto
// never commits by itself.
std::wstring ApprovalReason(const StatementCheck& check, Mode mode, bool production, bool pendingChanges, bool autocommit);
// A change-request step's statements, as one (issue #71): the most far-reaching change among
// them, every risk, and whether any commits first. COMMIT and ROLLBACK are allowed in a step
// (a DML step ends with COMMIT) and count as risks, so a step that commits always asks: the
// commit stays the user's. ALTER SESSION SET CURRENT_SCHEMA is harmless and counts as a read.
bool CheckScript(const std::vector<std::wstring>& statements, Dialect dialect, StatementCheck& combined, std::string& error);

// The tool definitions for the request: strict schemas (additionalProperties false) so
// Claude's arguments match, and eager input streaming, which streams tool input unbuffered -
// so each input is checked here (ValidateToolInput) rather than trusted.
// git adds the git tools (issue #63): only when the instance has a usable git folder.
// mode: the database-changing tools (run_statement, commit, rollback) are offered only on a
// Full access connection in a mode other than Read only (issue #69).
// scripts: the connection changes only through change-request scripts (issue #71: an Oracle
// connection whose instance has a git folder). Then the ChangeScripts tools are offered and
// run_statement is not.
json::Value ToolDefinitions(Access access, bool git = false, Mode mode = Mode::ReadOnly, bool scripts = false);
bool ValidateToolInput(const ToolCall& call, Access access, std::string& error, bool git = false, Mode mode = Mode::ReadOnly,
                       bool scripts = false);

// Which tools run where (issue #63). Database tools run on the session's metadata connection;
// git tools on the git worker, and GitWrite ones only after the user approves them.
// DatabaseWrite tools (issue #69) run on the editor's session, in its transaction, after the
// mode's approval.
// ChangeScripts tools (issue #71) write object and step files and run steps; they queue with
// the DatabaseWrite ones.
enum class ToolGroup { Database, GitRead, GitWrite, DatabaseWrite, ChangeScripts };
ToolGroup GroupOf(std::string_view name);

// The git tools' argument checks, also applied by ValidateToolInput. A path is made relative to
// the git folder with forward slashes ("." for the folder itself), and must stay inside it. A
// revision (or branch name) must not be able to pass as a git option or a range.
bool CheckRepoPath(std::string& path, std::string& error);
bool CheckGitRevision(std::string_view revision, std::string& error);
std::vector<std::string> SplitPaths(const std::string& paths);  // git_commit's "paths": one per line

// The read-only guard (issue #14). Accepts exactly one statement that the lexer classifies as
// a query, and returns it without its delimiter. Rejected besides: MySQL's executable
// comments (/*! ... */ runs on the server but is a comment to the lexer, and MySQL DDL
// commits implicitly, so a READ ONLY transaction alone would not stop a DROP hidden in one),
// and SELECT ... INTO (writes a file or variables). The engines add their own read-only
// mode on top (AssistantTools.cpp); this check is what keeps anything else from reaching
// the server at all.
bool CheckReadOnlyQuery(std::wstring_view sql, Dialect dialect, std::wstring& statement, std::string& error);

// --- Markdown for the chat panel -----------------------------------------------------------

struct MdBlock {
    enum class Kind { Paragraph, Heading, Bullet, Numbered, Code, Table, Quote } kind = Kind::Paragraph;
    std::wstring text;  // inline Markdown still in it, except for Code and Table
    std::wstring lang;  // a code block's info string ("sql")
    int number = 0;     // a numbered item's number
    int indent = 0;     // list nesting, 0 = top
};
std::vector<MdBlock> ParseMarkdown(std::wstring_view text);

struct MdSpan {
    std::wstring text;
    bool code = false, bold = false;
};
std::vector<MdSpan> ParseInline(std::wstring_view text);  // `code` and **bold**

// --- The request ---------------------------------------------------------------------------

struct Context {
    bool connected = false;
    EngineKind engine = EngineKind::MySql;
    std::string serverVersion, defaultSchema, connectionName;
    Environment environment = Environment::None;
    Access access = Access::Off;
    bool git = false;  // the git tools are offered (issue #63)
    // Which git changes run without the user's approval (issue #64): 0 none, 1 commit and
    // branches, 2 all. The app decides; this only tells Claude, so it can say what will happen.
    int gitApproval = 0;
    Mode mode = Mode::ReadOnly;  // with Access::Full, what may change without asking (issue #69)
    bool autocommit = false;      // the editor session's setting
    bool scripts = false;         // changes go through change-request scripts (issue #71)
    std::string changeRequest;    // the active one's ID, empty if none
};
std::string SystemPrompt(const Context& context);

struct RequestSettings {
    std::string model = "claude-opus-5-5";
    std::string effort = "medium";
    int maxTokens = 32000;
};
// The model ids offered in Settings (issue #15), by index.
const char* ModelId(int index);
const wchar_t* ModelName(int index);
const char* EffortId(int index);

std::string BuildRequestBody(const RequestSettings& settings, const std::string& system, const json::Value& tools,
                             const json::Value& messages);

// A one-line, user-facing reading of an HTTP failure (status and the API's error body).
std::wstring DescribeHttpError(int status, const std::string& body);

// Where to fix an HTTP failure, if there is somewhere to send the user: a button label and a
// URL. Empty when the failure isn't something they can fix in a browser. Issue #62.
struct ErrorAction {
    std::wstring label, url;
};
ErrorAction HttpErrorAction(int status, const std::string& body);

// The Claude Console's front page. It is the root on purpose: the Console has moved billing
// out of Settings (credit is bought with "Add funds" in the top bar), and a deep link that
// has moved again lands on a 404, while the root always works.
inline constexpr wchar_t kClaudeConsoleUrl[] = L"https://console.anthropic.com/";

}  // namespace sqc::assistant
