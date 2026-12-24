#pragma once

// Execute and Debug a routine (issue #51): what its arguments are, and the anonymous block that
// calls it with values the user typed. Oracle only, like the debugger it feeds.
//
// The block declares a variable per argument, calls the routine in named notation (so an
// argument left at its declared default is simply not passed), then shows what came back:
// OUT values and the return value as one row - DBMS_SQL.RETURN_RESULT of a SELECT from dual -
// and each ref cursor as a result of its own. The editor already shows implicit results
// (issue #16), so Execute is the block run in a SQL tab, and Debug is the same block under the
// debugger. Either way the block is in a tab, to read, edit or keep.
//
// What SQL cannot hold is converted in PL/SQL first: a BOOLEAN becomes 'TRUE' / 'FALSE'. A
// record or collection cannot be typed into a box or selected from dual; it is declared (when
// its type can be named) and left out of the output with a comment saying so.
//
// SQL Server (issue #122): the arguments come from sys.parameters, and the call is a T-SQL
// batch - a DECLARE per argument, then EXEC with @name = @name [OUTPUT] for a procedure, its
// return code and OUTPUT values SELECTed as one row after whatever it returns itself; a scalar
// function is SELECTed, a table-valued one SELECTed FROM. An argument left to its default is
// left out of an EXEC, and is DEFAULT in a function's call (which takes no names). There is
// no T-SQL debugger, so the dialog offers Execute and Open in editor only.

#include <map>
#include <string>
#include <vector>

#include "Engine.h"

namespace sqc::call {

// How an argument's value is typed and shown.
enum class Kind {
    Number,   // typed as is: 42, -1.5, or an expression
    Text,     // quoted for you: strings, dates and timestamps (in the session's ISO format), LOBs
    Boolean,  // TRUE / FALSE / NULL
    Cursor,   // SYS_REFCURSOR: only ever an output
    Complex,  // a record, collection or object: declared, not typed or shown
};

struct Argument {
    std::string name;      // as ALL_ARGUMENTS has it, upper case
    std::string mode;      // "IN", "OUT", "IN/OUT"; T-SQL's "OUTPUT", which is passed in as well
    std::string dataType;  // ALL_ARGUMENTS.DATA_TYPE: "NUMBER", "PL/SQL BOOLEAN", "REF CURSOR"...
    std::string declared;  // the type for a variable of it: "VARCHAR2(32767)", "ACME.PKG.T_REC"; empty: can't be named
    bool defaulted = false;
    Kind kind = Kind::Text;
    bool In() const { return mode == "IN" || mode == "IN/OUT" || mode == "OUTPUT"; }
    bool Out() const { return mode == "OUT" || mode == "IN/OUT" || mode == "OUTPUT"; }
};

struct Routine {
    std::string owner, package, name;  // package empty for a standalone routine
    std::string overload;              // empty unless the name is overloaded
    bool function = false;
    bool table = false;                // a SQL Server table-valued function: SELECT * FROM it
    Dialect dialect = Dialect::Oracle;
    Argument result;                   // a function's return type (name empty)
    std::vector<Argument> args;
    std::wstring Label() const;        // "TOTAL(p_id NUMBER) RETURN NUMBER", for choosing an overload
    std::wstring Qualified() const;    // "ACME"."PKG"."TOTAL"; [dbo].[total]
};

// The query for a routine's arguments, or every routine of a package when member is empty.
// Columns, in order: object_name, overload, position, argument_name, in_out, data_type,
// pls_type, type_owner, type_name, type_subname, defaulted. SQL Server's are its own (see the
// query); member is ignored there, having no packages.
std::string ArgumentsQuery(const ObjectInfo& object, const std::string& member, Dialect dialect = Dialect::Oracle);
// Its rows, as text (a NULL as empty), into routines in the query's order.
std::vector<Routine> ParseArguments(const ObjectInfo& object, const std::vector<std::vector<std::string>>& rows,
                                    Dialect dialect = Dialect::Oracle);
// Whether a T-SQL routine's header gives the parameter a default ("@x int = 5"): sys.parameters
// says so only for CLR routines, so the definition itself is read.
bool TsqlHasDefault(std::wstring_view definition, std::wstring_view parameter);

// What the user gave for one argument.
struct Value {
    enum class Use { Given, Null, Default } use = Use::Given;
    std::wstring text;  // Given: the value; for Text a leading "=" makes it an expression (=SYSDATE)
};

// The block calling r with values (one per argument, in order; missing ones are NULL).
std::wstring CallBlock(const Routine& r, const std::vector<Value>& values);

// The last values given per routine, kept between sessions (issue #51). key: RoutineKey.
using SavedValues = std::map<std::wstring, std::map<std::string, Value>>;
std::wstring RoutineKey(const std::wstring& profileId, const Routine& r);
std::wstring SaveValues(const SavedValues& all);
SavedValues LoadValues(const std::wstring& text);

}  // namespace sqc::call
