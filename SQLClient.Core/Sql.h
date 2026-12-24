#pragma once

// SQL text analysis that needs no server: tokens for syntax highlighting, splitting a script
// into statements, finding the statement under the caret, and classifying a statement (is it
// a query, does it change data?). Works on UTF-16 text because that is what the editor holds;
// offsets are indices into that text.
//
// One lexer drives both highlighting and splitting, so the editor can never colour something
// as a string that the splitter treats as code (or the other way round) - the usual way a
// Run-script splits a statement in the middle of a quoted semicolon.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sqc {

// SqlServer: T-SQL (issue #115).
enum class Dialect { MySql, Sqlite, Oracle, SqlServer };

enum class TokenKind : uint8_t {
    Whitespace,
    Newline,
    Comment,
    Keyword,
    Function,     // a known function name followed by "("
    Identifier,
    Quoted,       // `name`, or "name" (SQLite, Oracle) - a quoted identifier
    String,
    Number,
    Variable,     // @x, @@x, :x, ?x, Oracle :bind
    Operator,
    Punctuation,  // ( ) , ; .
    Delimiter,    // the current statement delimiter, a MySQL DELIMITER directive line, or
                  // Oracle's "/" alone on a line (SQL*Plus's end of a PL/SQL block)
};

struct Token {
    uint32_t begin = 0, end = 0;
    TokenKind kind = TokenKind::Whitespace;
};

// Lexes the whole text. Unterminated strings and comments run to the end of the text, which
// is what the editor should show while the user is still typing them.
std::vector<Token> Lex(std::wstring_view text, Dialect dialect);

struct Statement {
    uint32_t begin = 0, end = 0;  // the statement text, trimmed, without its delimiter
    // Blank lines inside the statement (offsets of the start of each blank line) that are not
    // inside a string or comment. Execute-at-caret treats them as statement ends, as Toad's
    // F9 does, so queries separated only by a blank line still run one at a time.
    std::vector<uint32_t> blankLines;
};

std::vector<Statement> SplitStatements(std::wstring_view text, Dialect dialect);

// The range F9 runs: the statement containing (or, between statements, just before) the
// caret, further narrowed to the blank-line-separated paragraph around the caret. Returns
// false if the text has no statements at all.
bool StatementAtCaret(std::wstring_view text, Dialect dialect, uint32_t caret, uint32_t& begin, uint32_t& end);

enum class StatementKind {
    Query,        // returns rows and changes nothing: SELECT, SHOW, DESCRIBE, EXPLAIN, WITH ... SELECT
    Dml,          // INSERT, UPDATE, DELETE, REPLACE, LOAD, CALL
    Ddl,          // CREATE, ALTER, DROP, TRUNCATE, RENAME, GRANT, REVOKE
    Transaction,  // BEGIN, START TRANSACTION, COMMIT, ROLLBACK, SAVEPOINT, RELEASE
    Session,      // USE, SET
    Other,
};

StatementKind Classify(std::wstring_view statement);
// Changes data or structure: the statements a production connection asks about first.
bool IsModifying(StatementKind kind);
// Takes locks that last until COMMIT or ROLLBACK, without changing anything (issue #54):
// Oracle's LOCK TABLE, and a query with FOR UPDATE, or MySQL's FOR SHARE and LOCK IN SHARE
// MODE. With autocommit off they open a transaction that blocks other sessions, so the editor
// must offer Commit and Rollback and ask before a disconnect, as for uncommitted changes.
// MySQL's LOCK TABLES is deliberately not one: those locks aren't transactional (COMMIT
// doesn't release them, UNLOCK TABLES does), so offering Commit would mislead.
bool HoldsLocks(std::wstring_view statement, Dialect dialect);
std::wstring FirstKeyword(std::wstring_view statement);

bool IsKeyword(std::wstring_view word);
bool IsFunctionName(std::wstring_view word);
// The tables themselves, upper case and sorted: code completion offers them (issue #84).
std::span<const std::wstring_view> KeywordList();
std::span<const std::wstring_view> FunctionList();

// Quote an identifier for the dialect: `a``b` for MySQL, "a""b" for SQLite and Oracle.
std::wstring QuoteIdentifier(std::wstring_view name, Dialect dialect);

// Oracle: does this statement start a PL/SQL block - an anonymous DECLARE/BEGIN block, or
// CREATE [OR REPLACE] PROCEDURE / FUNCTION / PACKAGE [BODY] / TRIGGER / TYPE? Its semicolons
// are part of it, so it ends only at a "/" line (or the end of the script), and its final
// ";" after END must reach the server - where a plain SQL statement's ";" is ORA-00911.
bool IsPlSqlBlock(std::wstring_view statement);

// "SELECT * FROM t" limited to n rows, in the dialect's syntax (LIMIT / FETCH FIRST).
std::wstring TopRowsQuery(std::wstring_view qualifiedName, int rows, Dialect dialect);
// The statements that show the plan for sql. One for MySQL and SQLite; Oracle needs two
// (EXPLAIN PLAN FOR fills PLAN_TABLE, DBMS_XPLAN.DISPLAY reads it back).
std::vector<std::wstring> ExplainStatements(std::wstring_view sql, Dialect dialect);

bool KeywordTablesSorted();  // for the tests: the lookups binary-search these tables

}  // namespace sqc
