#pragma once

// Code completion (issue #84): what the word at the caret is, and what fits there. The editor
// asks Analyze on each keystroke while its list is open; the names themselves (schemas,
// tables, columns, package members) come from the UI's object cache, so this stays pure and
// is tested without a server.

#include <string>
#include <string_view>
#include <vector>

#include "Sql.h"

namespace sqc::complete {

// A table the statement reads or writes, with the alias it goes by there, if any.
struct TableRef {
    std::wstring schema, name, alias;  // unquoted, as written
};

enum class Kind {
    None,     // in a string or comment: nothing to offer
    Keyword,  // keywords and functions
    Object,   // after FROM, JOIN, UPDATE, INTO, TABLE, DESCRIBE, CALL, EXEC: schemas and objects
    Column,   // in a select list, WHERE, ON, BY, SET...: the statement's tables' columns, then keywords
    Member,   // after "qualifier.": an alias's or table's columns, a schema's objects, a package's members
};

struct Context {
    Kind kind = Kind::None;
    size_t wordBegin = 0;    // where the word being typed starts (it ends at the caret)
    std::wstring prefix;     // the word so far
    std::wstring qualifier;  // Member: the name before the dot, unquoted
    std::wstring outer;      // Member, "a.b.<word>": a, the schema of b
    std::vector<TableRef> tables;
};

// text is the statement around the caret (caret an offset into it).
Context Analyze(std::wstring_view text, size_t caret, Dialect dialect);

// The tables a statement names after FROM, JOIN, UPDATE and INTO, with their aliases.
std::vector<TableRef> StatementTables(std::wstring_view text, Dialect dialect);

// The table an alias or a table name in the statement stands for (case aside), or nullptr.
const TableRef* Resolve(const std::vector<TableRef>& tables, std::wstring_view name);

// The candidates that fit what has been typed, best first: names starting with it (case
// aside), then names containing it. Indices into names; at most max of them.
std::vector<size_t> Match(const std::vector<std::wstring>& names, std::wstring_view prefix, size_t max);

// The text to insert for a name: quoted when it must be, and an Oracle name stored in upper
// case typed in lower case stays lower case (Oracle folds it back), so the completion does not
// shout halfway through a lower-case statement. Keywords follow the case typed.
std::wstring InsertText(std::wstring_view name, std::wstring_view typed, Dialect dialect, bool keyword);

}  // namespace sqc::complete
