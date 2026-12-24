#pragma once

// Bind and substitution variables in a run (issue #87): finding them before the run, so the
// editor can ask for their values in one dialog, and putting the values in.
//
// Two different things, kept apart because they work differently:
//   - Bind variables (:name on Oracle and SQLite, ? on MySQL and SQLite) go to the server as
//     values, bound by the driver (BindValue, Connection::Execute). Never pasted into the
//     text: a value is data, so quotes in it cannot change the statement.
//   - Substitution variables (&name, &&name; Oracle, as SQL*Plus) are text, put into the
//     statement before it is sent - which is the point of them: a table name, a whole clause.
//     SET DEFINE OFF / ON in the script turns them off and on, as in SQL*Plus.
// MySQL's @var user variables are neither: the script sets them itself (SET @x = 1), so asking
// for them would override what it set. They are left alone.

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"
#include "Sql.h"

namespace sqc::vars {

// A bind in one statement: the dialog's key for its value, and the name the driver binds
// it by (Oracle: without the colon; SQLite: as written; empty: by position, in order).
struct Bind {
    std::wstring key, driverName;
};

struct Statement {
    std::wstring text;  // as given, less any SET DEFINE lines (which never reach the server)
    std::vector<Bind> binds;
    bool define = true;  // &name substitution applies (Oracle, under SET DEFINE ON)
};

// One row of the dialog: a variable, however many times and in however many statements it
// appears. The key is what values are remembered under; the name is as first written.
struct Variable {
    std::wstring key, name;
    bool bind = false;  // false: substitution, text put into the statement
};

struct Scan {
    std::vector<Statement> statements;
    std::vector<Variable> variables;  // in the order first seen
    bool definesOnly = false;         // every statement was a SET DEFINE line: nothing to run
};

// binds false finds substitution variables only: an explain plan needs the text, never values.
Scan Find(const std::vector<std::wstring>& statements, Dialect dialect, bool binds = true);

// The statement with each &name / &&name replaced by its value (keyed as Variable::key). A
// "." straight after the name ends it and is dropped, as in SQL*Plus ("&prefix._log").
std::wstring Substitute(const Statement& statement, Dialect dialect, const std::map<std::wstring, std::wstring>& values);

// For the dialog: a value the engines will take as a number or date, or why not. Empty: fine.
std::wstring CheckValue(BindValue::Type type, std::wstring_view text);
// "2024-02-29", "2024-02-29 13:45" or "2024-02-29 13:45:10" (a "T" between works too).
bool ParseDate(std::wstring_view text, int& year, int& month, int& day, int& hour, int& minute, int& second);

}  // namespace sqc::vars
