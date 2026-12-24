#pragma once

// The PL/SQL debugger (issue #49): Oracle's DBMS_DEBUG, spoken as PL/SQL blocks.
//
// Two sessions. The target runs the code: DBMS_DEBUG.INITIALIZE gives it a debug session id,
// DEBUG_ON makes the next call run under the debugger, and that call then waits whenever the
// code is stopped. The debugger session ATTACHes to the id and drives it: SYNCHRONIZE waits
// for the target to stop, CONTINUE runs it on to the next stop (a breakpoint, the next line,
// into or out of a call), GET_VALUE reads a variable, PRINT_BACKTRACE gives the call stack.
//
// Why DBMS_DEBUG and not DBMS_DEBUG_JDWP, which Oracle now recommends: JDWP has the database
// connect back to the client and speak the Java Debug Wire Protocol to it. The app would have
// to be a JDWP server, and a DBA would have to grant the database a network ACL to each
// user's machine before anyone could debug. DBMS_DEBUG is two ordinary connections. It is
// deprecated since 12.2 but still shipped and valid (checked on the test server, 19c), and it is what
// Toad still uses. Everything above this layer talks in Stop and Step, so JDWP could be
// added underneath later if Oracle ever removes DBMS_DEBUG.
//
// DBMS_DEBUG answers in OUT parameters and PL/SQL records, which no client can bind. Each call
// is therefore wrapped in an anonymous block that unpacks the answer into VARCHAR2 out-binds
// :o1, :o2... (OracleConnection::RunBlock). The constants are referred to by name
// (dbms_debug.reason_breakpoint), never by number, so a reason or a unit type is turned into
// a word inside the block. Pure text here, so the tests check every block without a server.

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Engine.h"

namespace sqc::debug {

// How to go on from a stop.
enum class Step {
    Run,       // to the next breakpoint, or the end
    Over,      // the next line in this frame or a caller (F10)
    Into,      // the next line anywhere, into a call (F11)
    Out,       // back to the caller (Shift+F11)
    Abort,     // end the run: the target's call fails with ORA-06510-style abort
};

// Where and why the target stopped, as SYNCHRONIZE or CONTINUE reported it.
struct Stop {
    int result = 0;            // DBMS_DEBUG's return code: 0 = success
    std::string reason;        // "breakpoint", "line", "exception", "finish", "exit"...
    bool terminated = false;   // the program has ended: nothing more to step
    std::string owner, name;   // the program unit stopped in; empty for an anonymous block
    std::string unitType;      // "PROCEDURE", "PACKAGE BODY", "TRIGGER", "TYPE BODY"...
    int line = 0;
    int depth = 0;             // frames on the stack
    int breakpoint = 0;        // the breakpoint's number, when stopped at one
    int oer = 0;               // the Oracle error being raised, when stopped on an exception
    // In a package's or type's body rather than its specification (or a standalone unit). From
    // the program's namespace: DBMS_DEBUG leaves libunittype empty in a stop (found on the test server),
    // so unitType is filled in afterwards from ALL_OBJECTS (OracleDebugger::Wait).
    bool body = false;
    // Ended: the target is no longer running code (it finished, failed or was aborted).
    bool Ended() const { return terminated || reason == "exit" || reason == "knl_exit" || reason == "abort"; }
};

// One frame of the call stack, innermost first.
struct Frame {
    std::string owner, name, unitType;  // unitType empty: DBMS_DEBUG left it out (fill it in)
    int line = 0;
    bool body = false;  // a package's or type's body (from the namespace, as for a Stop)
};

// A breakpoint's place: a stored program unit and a line of its source.
struct Location {
    std::string owner, name;
    ObjectType type = ObjectType::Procedure;
    bool body = false;  // a package's or type's body rather than its specification
    int line = 0;
};

// A PL/SQL string literal: in quotes, quotes doubled.
std::string Quote(const std::string& text);

// --- The target session ---
// The id the debugger attaches with, then DEBUG_ON: out :o1 = the id. There is no DEBUG_OFF
// block: under DEBUG_ON that call would itself wait for the debugger. The target session is
// closed instead (OracleDebugger::Finish).
std::string InitializeBlock();

// --- The debugger session ---
std::string AttachBlock(const std::string& sessionId);
std::string DetachBlock();
// SYNCHRONIZE waits for the target to stop; CONTINUE runs it on, as step says. Both answer
// with StopOutputs out-binds, read back with ParseStop.
std::string SynchronizeBlock();
std::string ContinueBlock(Step step, bool stopOnExceptions);
constexpr int kStopOutputs = 11;
Stop ParseStop(const std::vector<std::optional<std::string>>& outs);

// SET_BREAKPOINT: out :o1 = the result, :o2 = the breakpoint's number.
std::string SetBreakpointBlock(const Location& at);
std::string DeleteBreakpointBlock(int number);
// GET_VALUE of a variable in frame (0 = where it is stopped): :o1 = the result, :o2 = the value.
std::string GetValueBlock(const std::string& variable, int frame);
// The call stack, one frame a line "owner|name|type|line": :o1.
std::string BacktraceBlock();
std::vector<Frame> ParseBacktrace(const std::string& text);

// What a DBMS_DEBUG return code means, for the message when a call does not succeed.
std::string ResultText(int code);

// --- The editor's side (issue #50) ---

// The program unit a stop or a frame is in, as the object to open: "PACKAGE BODY" is the
// package's body. False for an anonymous block, which has no object.
bool UnitObject(const std::string& unitType, ObjectType& type, bool& body);

// The tab line (0-based) where a code tab's CREATE starts: ALL_SOURCE's line 1, the line
// numbering DBMS_DEBUG speaks. Blank lines and comments above it are skipped. 0 when there is none.
int SourceStartLine(const std::wstring& text);

// The statement as a PL/SQL block to debug: a BEGIN or DECLARE block as it is, EXEC and CALL
// wrapped as SQL*Plus does. Empty when it is not PL/SQL (a SELECT cannot be stepped through).
std::wstring AsBlock(const std::wstring& statement);

// Breakpoints, kept per connection and object between runs and restarts, by source line.
// When a breakpoint stops (issue #77): from its hitCount-th hit on, and only when condition (a
// PL/SQL boolean expression over the variables in scope) is true. Neither set: every hit.
struct BreakpointOptions {
    std::wstring condition;
    int hitCount = 0;
    bool Any() const { return !condition.empty() || hitCount > 1; }
};

struct ObjectBreakpoints {
    std::wstring profileId;
    std::string owner, name;
    ObjectType type = ObjectType::Procedure;
    bool body = false;
    std::vector<int> lines;  // ALL_SOURCE line numbers, ascending
    std::map<int, BreakpointOptions> options;  // by line, for the lines that have any
};
// One object a line: profile, owner, name, type, body, lines - tab-separated - then a field
// per line with options, "line:hitCount:condition" (the condition escaped as SaveValues does).
// Older saves have no such fields and load as before.
std::wstring SaveBreakpoints(const std::vector<ObjectBreakpoints>& all);
std::vector<ObjectBreakpoints> LoadBreakpoints(const std::wstring& text);

// What to check before a run (issue #49): the session's privileges, as a query giving one
// row per privilege held of DEBUG CONNECT SESSION and DEBUG ANY PROCEDURE.
std::string PrivilegesQuery();
// Whether a program unit was compiled with debug information: one row, Y or N, from
// ALL_PLSQL_OBJECT_SETTINGS.
std::string DebugInfoQuery(const std::string& owner, const std::string& name, const std::string& catalogType);
// ALTER ... COMPILE DEBUG for a code object, or empty when the type has no code.
std::string CompileDebugStatement(const ObjectInfo& object, bool body);

// --- Inspecting a stop (issue #52) ---
//
// DBMS_DEBUG reads a variable by name (GET_VALUE) but has no call that lists the names in
// scope. So the names come from the unit's source: ScopeAt scans it for the parameters and
// declarations of the blocks open at the stopped line, and GET_VALUE is asked for each. A name
// the scan gets wrong - or one not yet in scope, a FOR loop's index outside its loop - is
// answered "no such variable" and simply left out. That makes a forgiving scan the right one:
// it may offer too many names, never too few.

struct Variable {
    std::string name, value;
    int result = 0;  // GET_VALUE's: 0 has a value, 32 is NULL, anything else is ResultText's
    bool Readable() const { return result == 0 || result == 32; }
    std::string Shown() const { return result == 0 ? value : "(" + ResultText(result) + ")"; }
    // Issue #78: records and collections, which GET_VALUE cannot read whole, expand into their
    // fields and elements - rows after this one, a level deeper.
    enum class Kind { Scalar, Record, Collection } kind = Kind::Scalar;
    std::string type;  // as declared ("T_REC", "EMP%ROWTYPE", "NUMBER"); empty when not known
    int depth = 0;     // 0 for a local; its fields and elements 1, theirs 2...
    bool more = false;  // not a variable: the row saying how many elements were left out
    bool Expandable() const { return kind != Kind::Scalar && !more && result == 0; }
};

// A package's variables at a stop (OracleDebugger::Packages).
struct PackageValues {
    std::string owner, name;
    std::vector<Variable> values;
};

struct Scope {
    std::vector<std::string> locals;   // innermost block's last: parameters, variables, loop indexes
    std::vector<std::string> package;  // the package's own variables, when the unit is a package
    // Issue #78: each name's type as declared, upper-cased, spaces only between words
    // ("VARCHAR2(10)", "EMP%ROWTYPE", "PKG.T_REC"). A loop index has none.
    std::map<std::string, std::string> types;
};
// The names in scope at line (1-based, the source's own numbering - ALL_SOURCE's for stored
// code, the block's for an anonymous block). Upper-cased, as GET_VALUE wants unquoted names.
Scope ScopeAt(const std::wstring& source, int line);
// A package specification's or body's own variables: declared outside every routine.
std::vector<std::string> PackageVariables(const std::wstring& source);

// GET_VALUE for each name in a frame: name i's answer in :o(i+1), as its result, chr(31) and
// the value, cut to kValueMax characters so it fits its out-bind (ParseValues).
constexpr int kValueMax = 3900;
std::string ValuesBlock(const std::vector<std::string>& names, int frame);
// The same for a package's variables, which live in the package, not in a frame.
std::string PackageValuesBlock(const std::string& owner, const std::string& package, bool body,
                               const std::vector<std::string>& names);
std::vector<Variable> ParseValues(const std::vector<std::string>& names, const std::vector<std::optional<std::string>>& outs);
// SET_VALUE: runs "name := value;" in a frame. :o1 = its result, 0 when it took.
std::string SetValueBlock(int frame, const std::string& assignment);
// The target's DBMS_OUTPUT so far, read in the target's own session while it is stopped
// (DBMS_DEBUG.EXECUTE): :o1 = the lines, :o2 = an error, :o3 = how many lines (at most
// kOutputLines a call, each cut to 300 characters, so the answer fits its 4000-byte out-bind;
// call again while it is that many).
constexpr int kOutputLines = 12;
std::string OutputBlock();
// After the run, in the target itself (OracleDebugger::FinalOutput): the rest of the buffer,
// kOutputLines lines in each of :o1 .. :o<kFinalOutputs>.
constexpr int kFinalOutputs = 10;
std::string FinalOutputBlock();
std::vector<std::string> SplitLines(const std::string& text);

// --- Conditional breakpoints (issue #77) ---
//
// GET_VALUE reads names, not expressions, and EXECUTE runs only in the target's global context,
// where the stopped frame's locals are out of sight. So a condition is evaluated on the
// debugger's own session, with the values put in: each name in it that the frame has is read
// with GET_VALUE and replaced by a literal - a number as it is, TRUE / FALSE, NULL, anything
// else quoted as text (a date compares as its text, in the session's format).

// The names a condition mentions: identifiers, dotted ones (rec.field, pkg.var) whole, not
// keywords and not function calls. Upper-cased unless quoted.
std::vector<std::string> ConditionNames(const std::wstring& condition);
// The condition with each readable value put in for its name.
std::wstring SubstituteCondition(const std::wstring& condition, const std::vector<Variable>& values);
// Evaluates an expression: :o1 = Y (true), N (false) or U (NULL).
std::string ConditionBlock(const std::wstring& expression);

// --- Records and collections (issue #78) ---
//
// GET_VALUE reads a scalar; a collection's elements are found with GET_INDEXES and then read
// as name(i). The indexes of a collection in a frame: :o1 = result chr(31) a comma list, at
// most kIndexMax of them, :o2 = how many there are in all.
constexpr int kIndexMax = 200;
std::string IndexesBlock(const std::string& name, int frame);
// Its answer: the indexes, and DBMS_DEBUG's result (0: they are there; else ResultText's).
std::vector<long long> ParseIndexes(const std::optional<std::string>& o1, int& result);

// What a type is, for expanding a variable of it.
struct TypeInfo {
    Variable::Kind kind = Variable::Kind::Scalar;
    std::vector<std::pair<std::string, std::string>> fields;  // a record's: name, type
    std::string element;      // a collection's element type
    bool indexBy = false;     // an associative array: GET_INDEXES gives its keys as they are
    bool stringKeys = false;  // INDEX BY VARCHAR2: GET_INDEXES cannot list them
};
// The TYPE ... IS RECORD / TABLE OF / VARRAY declarations in a source, by name. Where in it
// they are declared is not tracked: two blocks declaring one type name differently are rare.
std::map<std::string, TypeInfo> LocalTypes(const std::wstring& source);
// The names GET_VALUE reads a field and an element by. GET_INDEXES numbers a nested table's
// or varray's elements from 0 (found on the test server), where PL/SQL counts from 1; an associative
// array's indexes are its keys.
std::string FieldName(const std::string& parent, const std::string& field);
std::string ElementName(const std::string& parent, long long index, bool indexBy);

}  // namespace sqc::debug
