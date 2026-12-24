#include "Assistant.h"

#include <algorithm>
#include <cctype>
#include <cwctype>

#include "Text.h"

namespace sqc::assistant {

// ----------------------------------------------------------------------------------------
// Server-sent events

void SseParser::Feed(std::string_view bytes, const Handler& onEvent) {
    buffer_.append(bytes);
    size_t start = 0;
    for (;;) {
        const size_t nl = buffer_.find('\n', start);
        if (nl == std::string::npos) break;
        std::string_view line(buffer_.data() + start, nl - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        Line(line, onEvent);
        start = nl + 1;
    }
    buffer_.erase(0, start);
}

void SseParser::Line(std::string_view line, const Handler& onEvent) {
    if (line.empty()) {
        if (hasData_) onEvent(event_.empty() ? std::string("message") : event_, data_);
        event_.clear();
        data_.clear();
        hasData_ = false;
        return;
    }
    if (line.front() == ':') return;  // a comment (keep-alive)
    const size_t colon = line.find(':');
    const std::string_view field = line.substr(0, colon);
    std::string_view value = colon == std::string_view::npos ? std::string_view() : line.substr(colon + 1);
    if (!value.empty() && value.front() == ' ') value.remove_prefix(1);
    if (field == "event") {
        event_ = value;
    } else if (field == "data") {
        if (hasData_) data_ += '\n';
        data_ += value;
        hasData_ = true;
    }
}

// ----------------------------------------------------------------------------------------
// One streamed reply

namespace {

void ReadUsage(const json::Value& u, Usage& usage) {
    if (!u.IsObject()) return;
    if (const auto* v = u.Find("input_tokens"); v && v->IsNumber()) usage.input = v->AsInt();
    if (const auto* v = u.Find("output_tokens"); v && v->IsNumber()) usage.output = v->AsInt();
    if (const auto* v = u.Find("cache_read_input_tokens"); v && v->IsNumber()) usage.cacheRead = v->AsInt();
    if (const auto* v = u.Find("cache_creation_input_tokens"); v && v->IsNumber()) usage.cacheWrite = v->AsInt();
}

}  // namespace

void StreamAccumulator::OnEvent(const std::string& event, const std::string& data) {
    json::Value d;
    try {
        d = json::Parse(data);
    } catch (const json::ParseError&) {
        return;  // nothing the reply depends on is ever malformed; skip rather than fail
    }
    const std::string type = d.Get("type").IsString() ? d.Get("type").AsString() : event;

    if (type == "message_start") {
        const json::Value& m = d.Get("message");
        model = m.Get("model").AsString();
        ReadUsage(m.Get("usage"), usage);
        started = true;
    } else if (type == "content_block_start") {
        const size_t i = static_cast<size_t>(d.Get("index").AsInt());
        while (content.Size() <= i) content.Push(json::Value());
        content.At(i) = d.Get("content_block");
        if (partialJson_.size() <= i) partialJson_.resize(i + 1);
        partialJson_[i].clear();
        if (content.At(i).Get("type").AsString() == "fallback") fellBack = true;
    } else if (type == "content_block_delta") {
        const size_t i = static_cast<size_t>(d.Get("index").AsInt());
        if (i >= content.Size()) return;
        json::Value& block = content.At(i);
        const json::Value& delta = d.Get("delta");
        const std::string& dt = delta.Get("type").AsString();
        if (dt == "text_delta") {
            block["text"] = block.Get("text").AsString() + delta.Get("text").AsString();
        } else if (dt == "thinking_delta") {
            block["thinking"] = block.Get("thinking").AsString() + delta.Get("thinking").AsString();
        } else if (dt == "signature_delta") {
            block["signature"] = delta.Get("signature").AsString();
        } else if (dt == "input_json_delta") {
            if (partialJson_.size() <= i) partialJson_.resize(i + 1);
            partialJson_[i] += delta.Get("partial_json").AsString();
        }
    } else if (type == "content_block_stop") {
        const size_t i = static_cast<size_t>(d.Get("index").AsInt());
        if (i >= content.Size()) return;
        json::Value& block = content.At(i);
        if (block.Get("type").AsString() == "tool_use" && i < partialJson_.size()) {
            // Eager input streaming means nothing validated these fragments on the way:
            // parse strictly, and let ValidateToolInput report an unusable input to Claude.
            json::Value input = json::Value::MakeObject();
            if (!partialJson_[i].empty()) {
                try {
                    json::Value parsed = json::Parse(partialJson_[i]);
                    if (parsed.IsObject()) input = std::move(parsed);
                } catch (const json::ParseError&) {
                }
            }
            block["input"] = std::move(input);
        }
    } else if (type == "message_delta") {
        const json::Value& delta = d.Get("delta");
        if (delta.Get("stop_reason").IsString()) stopReason = delta.Get("stop_reason").AsString();
        const json::Value& details = delta.Get("stop_details");
        if (details.IsObject()) refusalCategory = details.Get("category").AsString();
        ReadUsage(d.Get("usage"), usage);
    } else if (type == "message_stop") {
        finished = true;
    } else if (type == "error") {
        errorType = d.Get("error").Get("type").AsString();
        errorMessage = d.Get("error").Get("message").AsString();
    }
    changed_ = true;
}

std::string StreamAccumulator::Text() const {
    std::string out;
    for (const auto& block : content.Items()) {
        if (block.Get("type").AsString() != "text") continue;
        const std::string& t = block.Get("text").AsString();
        if (t.empty()) continue;
        if (!out.empty()) out += "\n\n";
        out += t;
    }
    return out;
}

json::Value EchoContent(const json::Value& content) {
    size_t boundary = 0;
    bool hasFallback = false;
    for (size_t i = 0; i < content.Size(); ++i)
        if (content.At(i).Get("type").AsString() == "fallback") {
            boundary = i;
            hasFallback = true;
        }
    json::Value out = json::Value::MakeArray();
    for (size_t i = 0; i < content.Size(); ++i) {
        const json::Value& block = content.At(i);
        const std::string& type = block.Get("type").AsString();
        if (block.IsNull()) continue;
        // An empty text block is rejected by the API; a reply can end with one when it
        // stops right after starting a paragraph.
        if (type == "text" && block.Get("text").AsString().empty()) continue;
        if (hasFallback && i < boundary && type != "text" && type != "fallback") continue;
        out.Push(block);
    }
    return out;
}

std::vector<ToolCall> ToolCalls(const json::Value& content) {
    size_t from = 0;
    for (size_t i = 0; i < content.Size(); ++i)
        if (content.At(i).Get("type").AsString() == "fallback") from = i + 1;
    std::vector<ToolCall> calls;
    for (size_t i = from; i < content.Size(); ++i) {
        const json::Value& b = content.At(i);
        if (b.Get("type").AsString() != "tool_use") continue;
        calls.push_back({b.Get("id").AsString(), b.Get("name").AsString(), b.Get("input")});
    }
    return calls;
}

// ----------------------------------------------------------------------------------------
// Tools

Access EffectiveAccess(const ConnectionProfile& p) {
    if (p.assistantAccess >= 0 && p.assistantAccess <= 3) {
        const Access chosen = static_cast<Access>(p.assistantAccess);
        // Issue #70: the assistant never changes Production. Changes reach it only through
        // change-request scripts that the user's own DevOps runner deploys (issue #71). A
        // connection marked Production after Full access was chosen keeps reading, as Schema
        // and data, and becomes Full again if it stops being Production.
        if (chosen == Access::Full && p.environment == Environment::Production) return Access::SchemaAndData;
        return chosen;
    }
    // The defaults issue #15 chose: nothing leaves a production server unless someone says so.
    return p.environment == Environment::Production ? Access::Off : Access::SchemaOnly;
}

const wchar_t* AccessName(Access a) {
    switch (a) {
        case Access::Off: return L"Off";
        case Access::SchemaOnly: return L"Schema only";
        case Access::SchemaAndData: return L"Schema and data";
        case Access::Full: return L"Full access";
    }
    return L"";
}

Mode EffectiveMode(const ConnectionProfile& p) {
    return p.assistantMode >= 0 && p.assistantMode <= 3 ? static_cast<Mode>(p.assistantMode) : Mode::Ask;
}

const wchar_t* ModeName(Mode m) {
    switch (m) {
        case Mode::ReadOnly: return L"Read only";
        case Mode::Ask: return L"Ask";
        case Mode::AutoData: return L"Auto data";
        case Mode::Auto: return L"Auto";
    }
    return L"";
}

const wchar_t* ModeDescription(Mode m) {
    switch (m) {
        case Mode::ReadOnly: return L"Reads and suggests SQL; changes nothing";
        case Mode::Ask: return L"Asks before every change";
        case Mode::AutoData: return L"Changes data without asking; asks for DDL and code";
        case Mode::Auto: return L"Runs changes without asking; drops and commits still ask";
    }
    return L"";
}

namespace {

// The statement's words, upper case: keywords, names and function names, without comments,
// strings and quoted names, so a DROP in a comment or a literal doesn't count.
std::vector<std::wstring> Words(std::wstring_view statement, Dialect dialect) {
    std::vector<std::wstring> words;
    for (const Token& t : Lex(statement, dialect))
        if (t.kind == TokenKind::Keyword || t.kind == TokenKind::Identifier || t.kind == TokenKind::Function) {
            std::wstring w(statement.substr(t.begin, t.end - t.begin));
            for (auto& ch : w) ch = static_cast<wchar_t>(std::towupper(ch));
            words.push_back(std::move(w));
        }
    return words;
}

bool Has(const std::vector<std::wstring>& words, std::wstring_view w) {
    return std::find(words.begin(), words.end(), w) != words.end();
}

}  // namespace

bool CheckStatement(std::wstring_view sql, Dialect dialect, StatementCheck& check, std::string& error) {
    check = {};
    const auto statements = SplitStatements(sql, dialect);
    if (statements.empty()) {
        error = "No statement was given.";
        return false;
    }
    if (statements.size() > 1) {
        error = "Only one statement per call; this has " + std::to_string(statements.size()) +
                ". Run them one at a time, so each is checked (and, where the mode asks, approved) on its own.";
        return false;
    }
    check.statement = std::wstring(sql.substr(statements[0].begin, statements[0].end - statements[0].begin));
    const std::wstring& s = check.statement;
    // The whole input, not just the statement: one before it would be dropped, but no executable
    // comment is sent anywhere near the server.
    for (const Token& t : Lex(sql, dialect))
        if (dialect == Dialect::MySql && t.kind == TokenKind::Comment && sql.substr(t.begin, 3) == L"/*!") {
            error = "MySQL executable comments (/*! ... */) are not allowed: they run on the server but read as comments.";
            return false;
        }
    const std::vector<std::wstring> words = Words(s, dialect);
    const std::wstring first = words.empty() ? std::wstring() : words[0];
    const StatementKind kind = Classify(s);
    if (kind == StatementKind::Transaction) {
        error = "Transaction statements are not run through run_statement: use the commit or rollback tool (commit "
                "asks the user), and leave starting transactions to the app.";
        return false;
    }
    if (Has(words, L"AUTOCOMMIT")) {
        error = "Autocommit is the user's setting in the editor; it is not changed by the assistant.";
        return false;
    }
    switch (kind) {
        case StatementKind::Query:
            if (Has(words, L"INTO")) {
                check.change = Change::Data;
                check.risk = L"SELECT ... INTO writes to a file or variables";
            } else {
                check.change = HoldsLocks(s, dialect) ? Change::Data : Change::Read;
            }
            break;
        case StatementKind::Dml:
            if (first == L"CALL" || first == L"EXEC" || first == L"EXECUTE" || first == L"DECLARE" || first == L"BEGIN") {
                // Code can do anything. The words that can be seen are checked; what a called
                // procedure does inside can't be, which the README says.
                check.change = Change::Code;
                if (Has(words, L"COMMIT") || Has(words, L"ROLLBACK"))
                    check.risk = L"the code commits or rolls back";
                else if (Has(words, L"DROP") || Has(words, L"TRUNCATE"))
                    check.risk = L"the code drops or truncates something";
                else if (Has(words, L"IMMEDIATE") || Has(words, L"DBMS_SQL"))
                    check.risk = L"the code runs dynamic SQL, which can't be checked before it runs";
            } else {
                check.change = Change::Data;
                if ((first == L"DELETE" || first == L"UPDATE") && !Has(words, L"WHERE")) {
                    check.change = Change::Destructive;
                    check.risk = L"it has no WHERE clause, so it changes every row";
                }
            }
            break;
        case StatementKind::Ddl: {
            check.change = Change::Structure;
            // SQLite's DDL is transactional; Oracle and MySQL commit before (and after) it.
            check.commitsFirst = dialect != Dialect::Sqlite && dialect != Dialect::SqlServer;  // their DDL is transactional (#115)
            const bool replaceTable = words.size() >= 4 && first == L"CREATE" && words[1] == L"OR" && words[2] == L"REPLACE" &&
                                      words[3] == L"TABLE";
            if (first == L"DROP" || first == L"TRUNCATE" || first == L"PURGE") {
                check.change = Change::Destructive;
                check.risk = L"it removes something that can't simply be put back";
            } else if (first == L"ALTER" && Has(words, L"DROP")) {
                check.change = Change::Destructive;
                check.risk = L"it drops part of an object";
            } else if (replaceTable) {
                check.change = Change::Destructive;
                check.risk = L"CREATE OR REPLACE TABLE throws away the table's rows";
            }
            break;
        }
        default:  // session settings and anything unrecognised: asked about unless in Auto
            check.change = Change::Structure;
            break;
    }
    return true;
}

std::wstring ApprovalReason(const StatementCheck& c, Mode mode, bool production, bool pendingChanges, bool autocommit) {
    if (c.change == Change::Read) return {};
    if (production) return L"This is a Production connection: every change is shown to you first.";
    if (!c.risk.empty()) return L"Always asked: " + c.risk + L".";
    if (c.commitsFirst && pendingChanges)
        return L"Always asked: it commits your uncommitted changes before it runs, as DDL does on this engine.";
    if (autocommit && (c.change == Change::Data || c.change == Change::Code))
        return L"Always asked: autocommit is on, so it would be committed as it runs.";
    switch (mode) {
        case Mode::ReadOnly: return L"Read only mode: nothing changes without you.";
        case Mode::Ask: return L"Ask mode: every change is shown to you first.";
        case Mode::AutoData:
            if (c.change == Change::Data) return {};
            return c.change == Change::Code ? L"Auto data mode runs data changes only; this runs code."
                                            : L"Auto data mode runs data changes only; this changes structure.";
        case Mode::Auto: return {};
    }
    return L"Every change is shown to you first.";
}

bool CheckScript(const std::vector<std::wstring>& statements, Dialect dialect, StatementCheck& all, std::string& error) {
    all = {};
    if (statements.empty()) {
        error = "The step has no statements.";
        return false;
    }
    std::vector<std::wstring> risks;
    for (size_t i = 0; i < statements.size(); ++i) {
        const std::wstring& s = statements[i];
        const std::string where = "Statement " + std::to_string(i + 1) + ": ";
        StatementCheck c;
        const StatementKind kind = Classify(s);
        const std::wstring first = FirstKeyword(s);
        if (kind == StatementKind::Transaction) {
            if (first == L"COMMIT")
                c.risk = L"the step commits";
            else if (first == L"ROLLBACK")
                c.risk = L"the step rolls back";
            else if (first != L"SAVEPOINT") {
                error = where + Narrow(first) + " is not allowed in a step.";
                return false;
            }
            c.change = Change::Data;
        } else if (kind == StatementKind::Session && ToUpperAscii(s).find(L"CURRENT_SCHEMA") != std::wstring::npos) {
            c.change = Change::Read;  // where unqualified names land; changes nothing
        } else if (!CheckStatement(s, dialect, c, error)) {
            error = where + error;
            return false;
        }
        if (c.change > all.change) all.change = c.change;
        all.commitsFirst = all.commitsFirst || c.commitsFirst;
        if (!c.risk.empty() && std::find(risks.begin(), risks.end(), c.risk) == risks.end()) risks.push_back(c.risk);
    }
    for (const auto& r : risks) all.risk += (all.risk.empty() ? L"" : L"; ") + r;
    return true;
}

namespace {

struct Param {
    const char* name;
    const char* description;
    bool mayBeEmpty = false;  // strict schemas list every field as required, so "optional" is ""
};

struct ToolSpec {
    const char* name;
    const char* description;
    std::vector<Param> params;
    bool needsData;
    ToolGroup group = ToolGroup::Database;
};

const std::vector<ToolSpec>& Specs() {
    static const std::vector<ToolSpec> specs = {
        {"list_schemas", "List the schemas (databases) on the connection the user has open.", {}, false},
        {"list_objects",
         "List the tables, views, routines, triggers, indexes, packages and sequences in a schema. Each line is "
         "type, name, and detail (for an index or trigger, its table).",
         {{"schema", "The schema to list."},
          {"name_filter", "Only objects whose name contains this text, case-insensitive; empty for all.", true}},
         false},
        {"describe_table",
         "Describe a table or view: its columns (type, nullability, default, key) and, for a table, its indexes.",
         {{"schema", "The table's schema."}, {"table", "The table or view name, as list_objects gives it."}},
         false},
        {"get_ddl", "Get the CREATE statement for a table, view, routine, trigger, index, package or sequence.",
         {{"schema", "The object's schema."}, {"name", "The object name, as list_objects gives it."}},
         false},
        {"explain",
         "Show the database's execution plan for one query, without running it. Only a single read-only query "
         "(SELECT, WITH ... SELECT) is accepted.",
         {{"sql", "The query to explain, in the connection's SQL dialect, without a trailing semicolon."}},
         false},
        {"run_read_only_query",
         "Run one read-only query and return up to 50 rows and the column types. Only a single SELECT, SHOW, "
         "DESCRIBE or WITH ... SELECT is accepted, inside a read-only transaction; anything else is refused. "
         "Use it to check data shapes and values, not to read whole tables.",
         {{"sql", "The query, in the connection's SQL dialect, without a trailing semicolon."}},
         true},

        // Git (issue #63), offered only when the connection's instance has a usable git folder.
        // Paths are relative to that folder, which is all Claude sees of the repository. Reading
        // runs at once. Changing the repository waits for the user to approve it in a dialog.
        {"git_status",
         "Show the instance's git folder: its branch, how far it is ahead of or behind its remote, and the files "
         "changed since the last commit.",
         {},
         false,
         ToolGroup::GitRead},
        {"git_log",
         "Show the last 30 commits on the current branch (short hash, date, subject), optionally only those that "
         "touched one file or folder.",
         {{"path", "A file or folder relative to the git folder; empty for the whole folder.", true}},
         false,
         ToolGroup::GitRead},
        {"git_diff",
         "Show a unified diff, up to 16,000 characters. With from and to empty: uncommitted changes against the last "
         "commit (new files that were never committed are not included; git_status lists them). With only from: "
         "that commit against the working folder. With both: from against to.",
         {{"from", "A commit hash, branch or tag (HEAD~1 works); empty for the last commit.", true},
          {"to", "A commit hash, branch or tag; empty for the working folder.", true},
          {"path", "A file or folder relative to the git folder; empty for the whole folder.", true}},
         false,
         ToolGroup::GitRead},
        {"git_show_file",
         "Show a file as it was at a commit, or as it is in the folder now (also a new file that was never "
         "committed), up to 16,000 characters.",
         {{"revision", "A commit hash, branch or tag, such as HEAD or HEAD~3; empty for the file as it is now.", true},
          {"path", "The file, relative to the git folder."}},
         false,
         ToolGroup::GitRead},
        {"git_fetch",
         "Fetch from the remote, so that git_status shows what is new there. Changes no files and nothing on the "
         "remote, so it runs without asking.",
         {},
         false,
         ToolGroup::GitRead},
        // Issue #67: both sides at once, by the rules the code tabs and the Database export
        // page use, so Claude never pieces a comparison together from get_ddl and
        // git_show_file and disagrees with the app about what differs.
        {"git_compare_database",
         "Compare the code in one schema of the database (views, procedures, functions, triggers, packages, types, "
         "events) with the files committed on the git folder's current branch, using the same rules as the app: the "
         "CREATE header, DEFINER clauses, line endings and trailing blanks don't count. Lists every object that "
         "differs, is only in the database or only in git, and files with uncommitted edits (and whether the "
         "edited copy matches the database). Given one object, also shows a line diff. Changes nothing; to make them "
         "match, the user syncs from the object's code tab or the Database export page.",
         {{"schema", "The schema, as list_schemas gives it; empty for the connection's default schema.", true},
          {"object", "Only this object (its specification and body, for a package or type); empty for the whole schema.", true}},
         false,
         ToolGroup::GitRead},
        {"git_commit",
         "Commit changed files. The user sees the message and the files and must approve; they can also take the "
         "message to the Source control panel to edit it and commit themselves.",
         {{"message", "The commit message: a short subject line, then a blank line and detail if it helps."},
          {"paths",
           "The files to commit, one per line, relative to the git folder, as git_status lists them; empty for every "
           "changed file.",
           true}},
         false,
         ToolGroup::GitWrite},
        {"git_push",
         "Push the current branch to its remote (a branch that tracks nothing is published to origin). Needs the "
         "user's approval.",
         {},
         false,
         ToolGroup::GitWrite},
        {"git_pull",
         "Pull the current branch from its remote, fast-forward only: if the branches have diverged it fails, and "
         "merging is left to the user. Needs the user's approval.",
         {},
         false,
         ToolGroup::GitWrite},
        {"git_create_branch",
         "Create a branch from the current commit and switch to it. Needs the user's approval.",
         {{"name", "The new branch's name."}},
         false,
         ToolGroup::GitWrite},
        {"git_switch_branch",
         "Switch to a local branch, or to a remote one such as origin/feature (which creates a local branch tracking "
         "it). Fails if uncommitted changes would be overwritten. Needs the user's approval.",
         {{"name", "The branch, as git_status or git_log names it."}},
         false,
         ToolGroup::GitWrite},

        // Changing the database (issue #69): offered on a Full access connection in a mode
        // other than Read only. They run in the editor's session and transaction; the app
        // decides from the mode and the statement whether the user is asked first.
        {"run_statement",
         "Run one SQL statement in the user's editor session: a query, a data change, DDL, or a PL/SQL unit such as "
         "CREATE OR REPLACE FUNCTION. It runs in the user's transaction, so with autocommit off a data change stays "
         "uncommitted until committed. Depending on the mode the user may be asked first, and may decline. Returns "
         "up to 50 rows, the rows affected, or the error (with compile errors for Oracle PL/SQL).",
         {{"sql", "One statement in the connection's dialect. A PL/SQL unit ends with END; and has no trailing slash."}},
         false,
         ToolGroup::DatabaseWrite},
        {"commit", "Commit the editor session's open transaction. The user is always asked first.", {}, false,
         ToolGroup::DatabaseWrite},
        {"rollback",
         "Roll back the editor session's open transaction, discarding its uncommitted changes (the user's own too).", {},
         false, ToolGroup::DatabaseWrite},

        // Change-request scripts (issue #71): on an Oracle or SQL Server (issue #124) connection
        // whose instance has a git folder, every change is a file in git first. The user's own
        // pipeline deploys the same files to Production with SQL*Plus or sqlcmd. The system
        // prompt gives the engine's own rules; these say both.
        {"set_change_request",
         "Set the change request the following changes belong to, by the ID the user gave. Its steps live in "
         "_Scripts/<year>/<id>/. An ID used before resumes that change request.",
         {{"id", "The change request ID exactly as the user gave it: letters, digits, '-' or '_'."}},
         false, ToolGroup::ChangeScripts},
        {"write_object_file",
         "Write a code object's whole CREATE statement into its file in the git folder (e.g. "
         "SALES/function/X.fnc). Oracle: CREATE OR REPLACE with the name unqualified; the app adds the closing / "
         "line. SQL Server: CREATE OR ALTER with the schema in the name (sales.x); the app adds GO. Code is never "
         "put in a step file. Returns the line that runs it (@@ or :r), for a DDL step. Doesn't change the database.",
         {{"schema", "The schema whose folder holds the file."},
          {"type", "view, procedure, function or trigger; on Oracle also package_spec, package_body, type_spec or "
                   "type_body."},
          {"name", "The object's name, as in the CREATE statement, without the schema."},
          {"code", "The full statement: CREATE OR REPLACE, unqualified (Oracle), or CREATE OR ALTER schema.name "
                   "(SQL Server)."}},
         false, ToolGroup::ChangeScripts},
        {"write_step",
         "Write (or rewrite) a step file of the active change request: NN_<SCHEMA>_DDL.sql or NN_<SCHEMA>_DML.sql. "
         "DDL steps hold DDL and the lines that run code files; DML steps hold data changes. The app adds the "
         "session lines: on Oracle ALTER SESSION SET CURRENT_SCHEMA and, for DML, a final COMMIT; on SQL Server SET "
         "ANSI_NULLS / QUOTED_IDENTIFIER ON and, for DML, BEGIN and COMMIT TRANSACTION around it. Doesn't change the "
         "database.",
         {{"number", "The step's number, 1 to 99: steps run in this order, across schemas."},
          {"schema", "The schema the step works in."},
          {"kind", "DDL or DML."},
          {"content", "The step's statements as the runner reads them. Oracle, SQL*Plus: each ends with ; and code is "
                      "run with @@ lines. SQL Server, sqlcmd: batches ended by GO lines, and code run with :r lines."}},
         false, ToolGroup::ChangeScripts},
        {"run_step",
         "Run one step file of the active change request on this connection, as SQL*Plus or sqlcmd would "
         "(following its @@ or :r lines). Depending on the mode the user may be asked first. Returns each statement's outcome, with Oracle "
         "compile errors; fix the object file or step and run it again.",
         {{"file", "The step's file name, e.g. 01_SALES_DDL.sql."}},
         false, ToolGroup::ChangeScripts},
    };
    return specs;
}

const ToolSpec* FindSpec(std::string_view name) {
    for (const auto& s : Specs())
        if (name == s.name) return &s;
    return nullptr;
}

}  // namespace

ToolGroup GroupOf(std::string_view name) {
    const ToolSpec* spec = FindSpec(name);
    return spec ? spec->group : ToolGroup::Database;
}

namespace {

bool Offered(const ToolSpec& s, Access access, bool git, Mode mode, bool scripts) {
    if (access == Access::Off) return false;
    if (s.needsData && access < Access::SchemaAndData) return false;
    const bool changes = access == Access::Full && mode != Mode::ReadOnly;
    if (s.group == ToolGroup::ChangeScripts) return changes && scripts;
    // With change-request scripts, nothing reaches the database except through a step file.
    if (s.group == ToolGroup::DatabaseWrite) return changes && !(scripts && std::string_view(s.name) == "run_statement");
    if (s.group != ToolGroup::Database && !git) return false;
    return true;
}

}  // namespace

json::Value ToolDefinitions(Access access, bool git, Mode mode, bool scripts) {
    json::Value tools = json::Value::MakeArray();
    if (access == Access::Off) return tools;
    for (const auto& s : Specs()) {
        if (!Offered(s, access, git, mode, scripts)) continue;
        json::Value schema = json::Value::MakeObject();
        schema["type"] = "object";
        json::Value props = json::Value::MakeObject();
        json::Value required = json::Value::MakeArray();
        for (const auto& p : s.params) {
            json::Value prop = json::Value::MakeObject();
            prop["type"] = "string";
            prop["description"] = p.description;
            props[p.name] = std::move(prop);
            required.Push(p.name);
        }
        schema["properties"] = std::move(props);
        schema["required"] = std::move(required);
        schema["additionalProperties"] = false;
        json::Value tool = json::Value::MakeObject();
        tool["name"] = s.name;
        tool["description"] = s.description;
        tool["input_schema"] = std::move(schema);
        // Strict where an input that doesn't match its schema matters most: the database and
        // anything that writes. Not the read-only git tools: the API takes at most 20 strict
        // tools, and with the change-request tools (issue #71) the full set is 23 - found when
        // the first screen test was rejected with a 400. ValidateToolInput checks every call's
        // input in the app anyway, strict or not.
        if (s.group != ToolGroup::GitRead) tool["strict"] = true;
        tool["eager_input_streaming"] = true;
        tools.Push(std::move(tool));
    }
    return tools;
}

bool ValidateToolInput(const ToolCall& call, Access access, std::string& error, bool git, Mode mode, bool scripts) {
    const ToolSpec* spec = FindSpec(call.name);
    if (!spec) {
        error = "Unknown tool: " + call.name + ".";
        return false;
    }
    if (access == Access::Off || (spec->needsData && access < Access::SchemaAndData)) {
        error = "This connection doesn't allow " + call.name + " (the user's assistant setting for it).";
        return false;
    }
    if ((spec->group == ToolGroup::DatabaseWrite || spec->group == ToolGroup::ChangeScripts) &&
        !Offered(*spec, access, git, mode, scripts)) {
        error = access != Access::Full       ? "This connection doesn't let the assistant change the database (the user's setting)."
                : mode == Mode::ReadOnly     ? "The chat is in Read only mode; the user can change the mode in the assistant panel."
                : scripts                    ? "Changes on this connection go through change-request scripts: write_object_file, "
                                               "write_step and run_step."
                                             : "Change-request scripts need an Oracle or SQL Server connection whose instance has a git folder.";
        return false;
    }
    if (spec->group == ToolGroup::GitRead || spec->group == ToolGroup::GitWrite) {
        if (!git) {
            error = "This connection's instance has no usable git folder.";
            return false;
        }
    }
    if (!call.input.IsObject()) {
        error = "The input must be a JSON object.";
        return false;
    }
    for (const auto& key : call.input.Keys()) {
        const bool known = std::any_of(spec->params.begin(), spec->params.end(), [&](const Param& p) { return key == p.name; });
        if (!known) {
            error = "Unexpected input field \"" + key + "\".";
            return false;
        }
    }
    for (const auto& p : spec->params) {
        const json::Value* v = call.input.Find(p.name);
        if (!v || !v->IsString()) {
            error = std::string("The input needs \"") + p.name + "\" as a string.";
            return false;
        }
        const std::string_view name = p.name;
        // A package body run through run_statement can be long; a query to read stays short.
        const size_t limit = name == "sql" ? (spec->group == ToolGroup::DatabaseWrite ? 400000 : 20000)
                             : name == "code" || name == "content" ? 400000
                             : name == "message" ? 5000 : name == "paths" ? 20000 : 512;
        if (v->AsString().size() > limit) {
            error = std::string("\"") + p.name + "\" is too long.";
            return false;
        }
        if (!p.mayBeEmpty && IsBlank(Widen(v->AsString()))) {
            error = std::string("\"") + p.name + "\" is empty.";
            return false;
        }
        if (spec->group != ToolGroup::GitRead && spec->group != ToolGroup::GitWrite) continue;
        if (v->AsString().empty()) continue;
        // Git arguments reach git.exe as arguments, so each one is checked to be what its field
        // says it is, and never an option ("--upload-pack=...") or a path out of the folder.
        std::string why;
        bool ok = true;
        if (name == "path") {
            std::string path = v->AsString();
            ok = CheckRepoPath(path, why);
        } else if (name == "paths") {
            for (std::string path : SplitPaths(v->AsString()))
                if (!(ok = CheckRepoPath(path, why))) break;
        } else if (name == "from" || name == "to" || name == "revision" || name == "name") {
            ok = CheckGitRevision(v->AsString(), why);
        }
        if (!ok) {
            error = std::string("\"") + p.name + "\": " + why;
            return false;
        }
    }
    return true;
}

std::vector<std::string> SplitPaths(const std::string& paths) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= paths.size()) {
        size_t end = paths.find('\n', start);
        if (end == std::string::npos) end = paths.size();
        std::string line = paths.substr(start, end - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t lead = 0;
        while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) ++lead;
        if (lead < line.size()) out.push_back(line.substr(lead));
        start = end + 1;
    }
    return out;
}

bool CheckRepoPath(std::string& path, std::string& error) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.rfind("./", 0) == 0) path.erase(0, 2);
    while (!path.empty() && path.back() == '/') path.pop_back();
    if (path.empty() || path == ".") {
        path = ".";
        return true;
    }
    if (path[0] == '/' || path[0] == '-' || path.find(':') != std::string::npos) {
        error = "must be a path relative to the git folder.";
        return false;
    }
    // Pathspec magic (":(top)", "*") would reach outside the instance folder in a shared repo.
    if (path.find_first_of("*?[") != std::string::npos) {
        error = "wildcards are not accepted; name a file or folder.";
        return false;
    }
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        if (end == std::string::npos) end = path.size();
        if (path.compare(start, end - start, "..") == 0) {
            error = "must stay inside the git folder (no \"..\").";
            return false;
        }
        start = end + 1;
    }
    for (unsigned char ch : path)
        if (ch < 0x20) {
            error = "has a control character in it.";
            return false;
        }
    return true;
}

bool CheckGitRevision(std::string_view rev, std::string& error) {
    if (rev.empty() || rev.size() > 200) {
        error = "must be a commit hash, branch or tag.";
        return false;
    }
    if (rev[0] == '-') {
        error = "must not start with \"-\".";
        return false;
    }
    for (unsigned char ch : rev)
        if (ch <= 0x20 || ch == ':' || ch == '\\' || ch == '*' || ch == '?' || ch == '[' || ch == 0x7f) {
            error = "has a character a commit, branch or tag name cannot contain.";
            return false;
        }
    if (rev.find("..") != std::string_view::npos) {
        error = "is a range; give from and to separately.";
        return false;
    }
    return true;
}

bool CheckReadOnlyQuery(std::wstring_view sql, Dialect dialect, std::wstring& statement, std::string& error) {
    const auto statements = SplitStatements(sql, dialect);
    if (statements.empty()) {
        error = "No statement was given.";
        return false;
    }
    if (statements.size() > 1) {
        error = "Only one statement is allowed; this has " + std::to_string(statements.size()) + ".";
        return false;
    }
    statement = std::wstring(sql.substr(statements[0].begin, statements[0].end - statements[0].begin));
    const StatementKind kind = Classify(statement);
    if (kind != StatementKind::Query) {
        error = "Only a read-only query is allowed (SELECT, WITH ... SELECT, SHOW, DESCRIBE, EXPLAIN); this is a " +
                Narrow(FirstKeyword(statement)) + " statement, which the app does not send.";
        return false;
    }
    for (const Token& t : Lex(statement, dialect)) {
        const std::wstring_view text = std::wstring_view(statement).substr(t.begin, t.end - t.begin);
        if (dialect == Dialect::MySql && t.kind == TokenKind::Comment && text.substr(0, 3) == L"/*!") {
            error = "MySQL executable comments (/*! ... */) are not allowed.";
            return false;
        }
        if ((t.kind == TokenKind::Keyword || t.kind == TokenKind::Identifier) && EqualsNoCase(text, L"INTO")) {
            error = "SELECT ... INTO is not allowed: it writes to a file or variables.";
            return false;
        }
    }
    return true;
}

// ----------------------------------------------------------------------------------------
// Markdown

namespace {

std::vector<std::wstring_view> SplitLines(std::wstring_view text) {
    std::vector<std::wstring_view> lines;
    size_t start = 0;
    for (;;) {
        const size_t nl = text.find(L'\n', start);
        std::wstring_view line = text.substr(start, nl == std::wstring_view::npos ? std::wstring_view::npos : nl - start);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        lines.push_back(line);
        if (nl == std::wstring_view::npos) break;
        start = nl + 1;
    }
    return lines;
}

int Indent(std::wstring_view line) {
    int n = 0;
    for (wchar_t c : line) {
        if (c == L' ') ++n;
        else if (c == L'\t') n += 4;
        else break;
    }
    return n;
}

std::wstring_view LTrim(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.remove_prefix(1);
    return s;
}

std::wstring_view RTrim(std::wstring_view s) {
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.remove_suffix(1);
    return s;
}

}  // namespace

std::vector<MdBlock> ParseMarkdown(std::wstring_view text) {
    std::vector<MdBlock> blocks;
    const auto lines = SplitLines(text);
    std::wstring para;
    bool inList = false;  // the previous non-blank line was a list item or its continuation
    auto flush = [&] {
        if (!para.empty()) blocks.push_back({MdBlock::Kind::Paragraph, std::move(para)});
        para.clear();
    };
    auto appendTo = [](std::wstring& s, std::wstring_view more) {
        if (!s.empty()) s += L' ';
        s += more;
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::wstring_view raw = lines[i];
        const std::wstring_view line = RTrim(LTrim(raw));
        const int indent = Indent(raw);

        // Fenced code: everything up to the closing fence, verbatim. An unclosed fence runs to
        // the end - which is what a reply still streaming in looks like.
        if (line.substr(0, 3) == L"```" || line.substr(0, 3) == L"~~~") {
            flush();
            inList = false;
            const std::wstring fence(line.substr(0, 3));
            MdBlock code{MdBlock::Kind::Code};
            code.lang = std::wstring(LTrim(line.substr(3)));
            std::wstring body;
            for (++i; i < lines.size(); ++i) {
                if (LTrim(lines[i]).substr(0, 3) == fence) break;
                body += lines[i];
                body += L'\n';
            }
            if (!body.empty()) body.pop_back();
            code.text = std::move(body);
            blocks.push_back(std::move(code));
            continue;
        }
        if (line.empty()) {
            flush();
            inList = false;
            continue;
        }
        if (line.front() == L'#') {
            size_t level = 0;
            while (level < line.size() && line[level] == L'#') ++level;
            if (level <= 6 && level < line.size() && line[level] == L' ') {
                flush();
                inList = false;
                blocks.push_back({MdBlock::Kind::Heading, std::wstring(LTrim(line.substr(level)))});
                continue;
            }
        }
        if (line.size() >= 2 && (line[0] == L'-' || line[0] == L'*' || line[0] == L'+') && line[1] == L' ') {
            flush();
            MdBlock item{MdBlock::Kind::Bullet, std::wstring(LTrim(line.substr(2)))};
            item.indent = indent / 2;
            blocks.push_back(std::move(item));
            inList = true;
            continue;
        }
        {
            size_t digits = 0;
            while (digits < line.size() && digits < 9 && iswdigit(line[digits])) ++digits;
            if (digits > 0 && digits + 1 < line.size() && (line[digits] == L'.' || line[digits] == L')') &&
                line[digits + 1] == L' ') {
                flush();
                MdBlock item{MdBlock::Kind::Numbered, std::wstring(LTrim(line.substr(digits + 2)))};
                item.number = std::stoi(std::wstring(line.substr(0, digits)));
                item.indent = indent / 2;
                blocks.push_back(std::move(item));
                inList = true;
                continue;
            }
        }
        if (line.front() == L'|') {
            flush();
            inList = false;
            MdBlock table{MdBlock::Kind::Table};
            for (; i < lines.size() && !LTrim(lines[i]).empty() && LTrim(lines[i]).front() == L'|'; ++i) {
                if (!table.text.empty()) table.text += L'\n';
                table.text += RTrim(LTrim(lines[i]));
            }
            --i;
            blocks.push_back(std::move(table));
            continue;
        }
        if (line.front() == L'>') {
            flush();
            inList = false;
            const std::wstring_view quoted = LTrim(line.substr(1));
            if (!blocks.empty() && blocks.back().kind == MdBlock::Kind::Quote && i > 0 && LTrim(lines[i - 1]).substr(0, 1) == L">")
                appendTo(blocks.back().text, quoted);
            else
                blocks.push_back({MdBlock::Kind::Quote, std::wstring(quoted)});
            continue;
        }
        // A plain line: continues a list item directly above it, or a paragraph.
        if (inList && para.empty() && !blocks.empty()) {
            appendTo(blocks.back().text, line);
            continue;
        }
        appendTo(para, line);
    }
    flush();
    return blocks;
}

std::vector<MdSpan> ParseInline(std::wstring_view text) {
    std::vector<MdSpan> spans;
    std::wstring current;
    bool bold = false;
    auto emit = [&] {
        if (!current.empty()) spans.push_back({std::move(current), false, bold});
        current.clear();
    };
    for (size_t i = 0; i < text.size();) {
        if (text[i] == L'`') {
            const size_t close = text.find(L'`', i + 1);
            if (close != std::wstring_view::npos) {
                emit();
                spans.push_back({std::wstring(text.substr(i + 1, close - i - 1)), true, bold});
                i = close + 1;
                continue;
            }
        }
        if (text.substr(i, 2) == L"**" && (bold || text.find(L"**", i + 2) != std::wstring_view::npos)) {
            emit();
            bold = !bold;
            i += 2;
            continue;
        }
        current += text[i++];
    }
    emit();
    return spans;
}

// ----------------------------------------------------------------------------------------
// The request

std::string SystemPrompt(const Context& c) {
    std::string s =
        "You are the assistant inside Harborfell SQL, a desktop SQL editor in the style of Toad, for MySQL, SQLite "
        "and Oracle. You help the user write, understand, debug and tune SQL for the database they are connected to.\n\n";
    if (!c.connected) {
        s += "The user is not connected to a database at the moment, so you cannot look at any schema. Answer from "
             "general knowledge and say when an answer depends on their schema.\n\n";
    } else {
        const std::string engine = Narrow(EngineName(c.engine));
        s += "The connection: \"" + c.connectionName + "\", " + engine + " (" + c.serverVersion + ")";
        if (!c.defaultSchema.empty()) s += ", default schema " + c.defaultSchema;
        if (c.environment == Environment::Production) s += ", marked Production";
        s += ". Write SQL in " + engine + "'s dialect.\n\n";
        if (c.access == Access::SchemaOnly)
            s += "You can read the schema (names, columns, indexes, DDL and query plans) through the tools, but not row "
                 "data: the user has not allowed data to be sent from this connection.\n\n";
        else if (c.access >= Access::SchemaAndData)
            s += "You can read the schema through the tools, and run single read-only queries that return up to 50 "
                 "rows.\n\n";
        s += "Look at the real schema with the tools before writing SQL that depends on it, rather than guessing "
             "table or column names. ";
        if (c.access == Access::Full && c.mode != Mode::ReadOnly && c.scripts) {
            // Issue #71: the change-request workflow. The rules are the app's; this explains them.
            s += "Changes to this database go through change-request scripts kept in the instance's git folder; the "
                 "user's own pipeline later deploys the same files to Production with " +
                 std::string(c.engine == EngineKind::SqlServer ? "sqlcmd" : "SQL*Plus") + ". Work like this:\n"
                 "1. Every change belongs to a change request. ";
            s += c.changeRequest.empty()
                     ? "None is active: ask the user for its ID before changing anything, then call set_change_request."
                     : "The active one is " + c.changeRequest + ".";
            s += " The app may offer the user a branch of its own for it (cr/<id>); leave branches for a change request "
                 "to that, and don't create or switch one yourself.";
            s += "\n2. Code (views, procedures, functions, packages, types, triggers) lives only in its object file: write "
                 + std::string(c.engine == EngineKind::SqlServer
                                   ? "the whole CREATE OR ALTER, with the schema in the name (sales.x), with write_object_file. "
                                   : "the whole unqualified CREATE OR REPLACE with write_object_file. ") +
                 "Never put code in a step file.\n"
                 "3. Write steps with write_step. A DDL step holds DDL and the " +
                 std::string(c.engine == EngineKind::SqlServer ? ":r line" : "@@ line") +
                 " write_object_file gave for each code file; a DML step holds data changes." +
                 std::string(c.engine == EngineKind::SqlServer
                                 ? " Steps are read as sqlcmd reads them: end each batch with a GO line, and leave out USE "
                                   "(the runner chooses the database)."
                                 : "") +
                 " Number them in the order they must run (01, 02, ...). To fix a "
                 "step, rewrite the same file rather than adding another.\n"
                 "4. Run each step with run_step, in order. If it fails (compile errors included), fix the object file or "
                 "the step and run it again, so the files end up as the version that works.\n"
                 "5. When it works, and the user wants it, commit the step and object files with git_commit, with a message "
                 "starting \"CR <id>: \".\n"
                 "The chat is in " + Narrow(ModeName(c.mode)) + " mode, which decides whether a step asks the user before it "
                 "runs; a step that commits, drops or truncates always asks. If the user declines, nothing ran: don't try "
                 "again unless they ask. Never claim something ran or changed unless run_step's result says so. Use "
                 "run_read_only_query for reading data.\n\n";
        } else if (c.access == Access::Full && c.mode != Mode::ReadOnly) {
            // Issue #69. The rules are the app's, enforced there; this says what will happen so
            // Claude can tell the user, and so it doesn't treat a decline as an error to retry.
            s += "You can change the database: run_statement runs one statement at a time in the user's editor session "
                 "and transaction, and commit and rollback end the transaction. The chat is in " +
                 Narrow(ModeName(c.mode)) + " mode: ";
            if (c.mode == Mode::Ask)
                s += "every change is shown to the user, who approves or declines it.";
            else if (c.mode == Mode::AutoData)
                s += "data changes (INSERT, UPDATE, DELETE, MERGE) run without asking; structure changes and code ask "
                     "the user first.";
            else
                s += "changes run without asking.";
            s += " Whatever the mode, the user is asked before DROP, TRUNCATE, ALTER ... DROP, DELETE or UPDATE without "
                 "WHERE, DDL that would commit their uncommitted changes, any change while autocommit is on, and every "
                 "COMMIT";
            if (c.environment == Environment::Production) s += ", and on this Production connection before every change";
            s += ". Autocommit is " + std::string(c.autocommit ? "on." : "off, so data changes stay uncommitted until "
                                                                         "committed; don't commit unless the user asks you to.");
            s += " Say in a sentence what you are about to change before you change it. If the user declines, nothing "
                 "ran: don't try again unless they ask. Never claim something ran or changed unless run_statement's result "
                 "says so. Use run_read_only_query for reading data.";
            if (c.engine == EngineKind::Oracle)
                s += " Send a PL/SQL unit (CREATE OR REPLACE FUNCTION, PROCEDURE, PACKAGE, TRIGGER) as one statement "
                     "ending in END; with no trailing slash; if the result has compile errors, fix them and run it again.";
            s += "\n\n";
        } else {
            s += "The database tools are read-only and you cannot change the database: nothing you write runs until the "
                 "user puts it in the editor and presses Execute, so never claim to have run or changed anything there.";
            if (c.environment == Environment::Production)
                s += " This is a Production database, which the assistant never changes: changes reach it only through "
                     "the user's change-request scripts and their deployment pipeline.";
            if (c.access == Access::Full)
                s += " (The chat is in Read only mode; the user can switch modes in the assistant panel's header, or with "
                     "Shift+Tab in the chat box, to let you run statements.)";
            s += "\n\n";
        }
        if (c.git)
            s += "The connection's instance also has a git folder holding its code (one file per object), which the "
                 "user manages in the app's Source control panel. You can read it with git_status, git_log, git_diff "
                 "and git_show_file, and fetch. git_compare_database compares a schema's code in the database with "
                 "the branch; use it rather than comparing get_ddl with git_show_file yourself. git_commit, git_push, git_pull, git_create_branch and "
                 "git_switch_branch change the repository. " +
                 std::string(c.gitApproval >= 2   ? "The user has chosen to let them run without asking"
                             : c.gitApproval == 1 ? "The user has chosen to let commits and branch changes run without asking; "
                                                    "push and pull are shown to them to approve or decline"
                                                  : "Each one is shown to the user, who approves or declines it") +
                 " (on a Production connection the user is always asked), so only call one when the user has asked "
                 "for it or agreed to it. If they decline, do not try again unless they ask. "
                 "Look at git_status before committing, and commit only the files the "
                 "user's request is about. Force-push, reset, rebase, merge and deleting branches are not available; "
                 "tell the user to do those themselves.\n\n";
    }
    s += "Put each statement you suggest in a fenced ```sql block; the user can insert a block into the editor with one "
         "click, so keep each block to SQL that runs as it stands. ";
    if (c.environment == Environment::Production)
        s += "This is a production database: call out any statement that changes data or structure, and prefer "
             "statements that touch only the intended rows. ";
    s += "The chat panel is narrow (about 60 characters): keep answers short and practical, prefer short paragraphs and "
         "lists to wide tables, and skip preamble.";
    return s;
}

const char* ModelId(int index) { return index == 1 ? "claude-sonnet-5-5" : "claude-opus-5-5"; }
const wchar_t* ModelName(int index) { return index == 1 ? L"Claude Sonnet 5.5" : L"Claude Opus 5.5"; }
const char* EffortId(int index) { return index <= 0 ? "low" : index == 1 ? "medium" : "high"; }

std::string BuildRequestBody(const RequestSettings& s, const std::string& system, const json::Value& tools,
                             const json::Value& messages) {
    json::Value body = json::Value::MakeObject();
    body["model"] = s.model;
    body["max_tokens"] = s.maxTokens;
    body["stream"] = true;
    // Adaptive thinking is the only mode these models offer; effort is the cost/depth control
    // Settings exposes (issue #15).
    json::Value thinking = json::Value::MakeObject();
    thinking["type"] = "adaptive";
    body["thinking"] = std::move(thinking);
    json::Value output = json::Value::MakeObject();
    output["effort"] = s.effort;
    body["output_config"] = std::move(output);
    // Server-side refusal fallback (beta header in ClaudeClient): if a safety classifier
    // declines - benign database work can occasionally trip one - the API retries on the model
    // Anthropic recommends for that case inside the same call, instead of the user seeing a
    // refusal. "default" rather than a named model, so a retired model never needs a release.
    body["fallbacks"] = "default";
    // Automatic prompt caching: a tool loop re-sends the whole conversation each round, so
    // caching the prefix makes every round after the first mostly cache reads.
    json::Value cache = json::Value::MakeObject();
    cache["type"] = "ephemeral";
    body["cache_control"] = std::move(cache);
    body["system"] = system;
    if (tools.IsArray() && tools.Size() > 0) body["tools"] = tools;
    body["messages"] = messages;
    return json::Dump(body);
}

namespace {

struct ApiError {
    std::string type, message;
};

ApiError ParseApiError(const std::string& body) {
    ApiError e;
    try {
        const json::Value v = json::Parse(body);
        e.message = v.Get("error").Get("message").AsString();
        e.type = v.Get("error").Get("type").AsString();
    } catch (const json::ParseError&) {
    }
    return e;
}

// An account with no API credit gets a 400 invalid_request_error, not a 402 or an error type
// of its own. Only the message tells it apart ("Your credit balance is too low to access the
// Anthropic API..."). It is matched loosely on "credit balance", so a reworded message still
// matches. Issue #62.
bool IsCreditBalanceError(int status, const ApiError& e) {
    if (status != 400) return false;
    std::string m = e.message;
    std::transform(m.begin(), m.end(), m.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return m.find("credit balance") != std::string::npos;
}

}  // namespace

ErrorAction HttpErrorAction(int status, const std::string& body) {
    if (status == 401 || IsCreditBalanceError(status, ParseApiError(body))) return {L"Open the Claude Console", kClaudeConsoleUrl};
    return {};
}

std::wstring DescribeHttpError(int status, const std::string& body) {
    const ApiError api = ParseApiError(body);
    // The API's own wording points at "Plans & Billing". That reads as the claude.ai
    // subscription page, which sells usage credits the API does not use. A user bought those
    // and still got this error, so say plainly which account is meant. Issue #62.
    if (IsCreditBalanceError(status, api))
        return L"Your Anthropic API account is out of credit. API credit is separate from a Claude Pro or Max "
               L"subscription. Add it with \u201CAdd funds\u201D in the Claude Console, in the organization that "
               L"owns this key. Your question is still in the box; send it again once the balance shows.";
    const std::wstring detail = api.message.empty() ? std::wstring() : L" " + Widen(api.message);
    switch (status) {
        case 401:
            return L"The API key was not accepted (401). Create a key in the Claude Console and paste it into "
                   L"Settings \u2192 Assistant.";
        case 403: return L"This API key isn't allowed to do that (403)." + detail;
        case 404: return L"The model or endpoint wasn't found (404)." + detail;
        case 413: return L"The conversation is too large to send (413). Start a new chat.";
        case 429: return L"Rate limited (429): wait a moment and try again." + detail;
        case 529: return L"Claude is overloaded right now (529). Try again shortly.";
        default: break;
    }
    if (status >= 500) return L"The Claude API had a server error (" + std::to_wstring(status) + L"). Try again shortly.";
    if (status == 400) return L"The request was rejected (400)." + detail;
    return L"HTTP " + std::to_wstring(status) + L"." + detail;
}

}  // namespace sqc::assistant
