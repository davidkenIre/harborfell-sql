#pragma once

// Editing a result's rows in the grid (issue #85): whether a result can be edited, and the
// UPDATE, INSERT and DELETE statements that save the edits. Pure, so the tests check the SQL
// exactly; the UI keeps the edits and runs the statements in the tab's own session.

#include <string>
#include <string_view>
#include <vector>

#include "Completion.h"
#include "Engine.h"
#include "ResultData.h"
#include "Sql.h"
#include "ValueView.h"

namespace sqc::edit {

// The one table a SELECT reads, if it reads exactly one in a way whose rows map back to it:
// no joins, GROUP BY, DISTINCT, set operators or CTEs. Otherwise false, with why in words.
bool SingleTable(std::wstring_view sql, Dialect dialect, complete::TableRef& table, std::wstring& why);

// Where the edits go: the table's name as it appears in SQL, and for each result column its
// quoted table column (empty: not a column of the table - an expression, or ROWID - so not
// editable), whether it is numeric, and which result columns identify a row.
struct Target {
    std::wstring table;
    std::vector<std::wstring> columns;
    std::vector<bool> numeric;
    std::vector<int> key;
    std::vector<std::wstring> keyNames;  // as the WHERE names them: the quoted column, or ROWID / rowid
    std::wstring keyLabel;               // for the UI: "primary key (ID)", "ROWID"
};

// Builds the target from the result's columns and the table's: a result column is the table
// column of the same name (case aside; a name that appears twice is neither). The key is the
// primary key, else a unique key on NOT NULL columns, else Oracle's ROWID or SQLite's rowid if
// the result has it - each only if every column of it is in the result. False, with why, when
// there is none.
bool MakeTarget(const ResultData& result, const std::wstring& quotedTable, const std::vector<ColumnInfo>& tableColumns,
                const std::vector<IndexInfo>& indexes, Dialect dialect, Target& target, std::wstring& why);

struct Change {
    enum class Kind { Update, Insert, Delete };
    Kind kind = Kind::Update;
    Row original;           // the row as fetched (Update, Delete): its key values find it
    Row values;             // the row now (Update, Insert)
    std::vector<bool> set;  // which of values were edited: an UPDATE sets those, an INSERT names those
};

// One statement per change, in order: deletes, then updates, then inserts (so a row deleted
// and another inserted with its key do not collide).
std::vector<std::wstring> Statements(const Target& target, const std::vector<Change>& changes, Dialect dialect);

// A cell as a literal for these statements: a number only when it is one ("12", "-1.5e3"),
// so a numeric column holding text (SQLite allows it) cannot put that text into the SQL; bytes
// (Cell::binary) as a hex literal (issue #97).
std::string Literal(const Cell& cell, bool numeric, Dialect dialect);

// Whether a fetched row's key values can find it again: not if a key value is the start of a
// longer binary value (issue #97). KeyWhere is the WHERE condition that finds it.
bool KeyUsable(const Target& target, const Row& original);
std::wstring KeyWhere(const Target& target, const Row& original, Dialect dialect);

// The statement that reads one whole value of a fetched row (issue #97: the value viewer, when
// the grid has only the start of it). Empty when the column is not the table's or the key
// cannot find the row.
std::wstring ValueQuery(const Target& target, int column, const Row& original, Dialect dialect);

}  // namespace sqc::edit
