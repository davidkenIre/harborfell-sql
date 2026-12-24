#pragma once

// The PL/SQL debugger's engine (issue #49): DBMS_DEBUG over two Oracle sessions. Core's
// Debugger.h has the protocol and the reasons for it; this holds the sessions and the thread.
//
// The target session runs the user's block on a thread of its own, because the call blocks for
// as long as the code is stopped. The debugger session is driven by the caller - Synchronize,
// Continue, SetBreakpoint, Value, Stack - one call at a time, each of which waits for the
// target to stop again; call them off the UI thread. Finish ends the run: the target's work is
// committed or rolled back as the user chooses, never left open, and never committed unasked.
//
// Both sessions are opened from the same profile, so they are the same user: DBMS_DEBUG lets a
// session attach only to a target of its own user unless it holds DEBUG ANY PROCEDURE.

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "Debugger.h"
#include "Engine.h"

namespace sqc {

class OracleConnection;

class OracleDebugger {
public:
    // Opens the two sessions. Throws DbError when either cannot connect.
    explicit OracleDebugger(const ConnectionProfile& profile);
    ~OracleDebugger();  // aborts a run still going, and rolls back
    OracleDebugger(const OracleDebugger&) = delete;
    OracleDebugger& operator=(const OracleDebugger&) = delete;

    // What stops this user debugging, in words for a message, or empty when nothing does.
    // DEBUG CONNECT SESSION is the one privilege it needs; without it INITIALIZE fails with
    // ORA-01031, which says nothing about which privilege is missing.
    static std::string MissingPrerequisites(Connection& connection);
    std::string MissingPrerequisites();  // on the debugger's own session, before Start

    // Of these objects, the ones compiled without debug information: breakpoints in them are
    // refused and their variables cannot be read. Before Start, on the debugger's session.
    std::vector<debug::ObjectBreakpoints> WithoutDebugInfo(const std::vector<debug::ObjectBreakpoints>& objects);
    // ALTER ... COMPILE DEBUG, on the debugger's session (DDL commits, and must not commit the
    // target's work). Throws DbError with the compile errors when it no longer compiles.
    void CompileWithDebug(const debug::ObjectBreakpoints& object);
    // After the run: whether the target's work is still open, so Commit / Roll back is worth
    // asking. True when the client cannot say: asking needlessly beats losing work silently.
    bool TargetHasTransaction() const;

    // Starts block (an anonymous PL/SQL block, usually a call of the program to debug) under the
    // debugger, and waits for it to stop at its first line. Set breakpoints then, and Continue.
    debug::Stop Start(const std::string& block);
    debug::Stop Continue(debug::Step step, bool stopOnExceptions = true);
    // The breakpoint's number, or the DBMS_DEBUG result when it could not be set (negative).
    int SetBreakpoint(const debug::Location& at);
    void DeleteBreakpoint(int number);
    // A variable's value where it is stopped (frame 0) or in a caller, or a note in brackets
    // saying why it has none: "(NULL)", "(no such variable or parameter)".
    std::string Value(const std::string& variable, int frame = 0);
    // Innermost first, unit types filled in (DBMS_DEBUG leaves them out for stored code).
    std::vector<debug::Frame> Stack();

    // Issue #52, all at a stop, on the debugger's session:
    // the variables in scope in a frame (debug::ScopeAt over the frame's source), read in one go;
    // Issue #78: a record or collection is kept (GET_VALUE cannot read it whole), and those
    // named in expanded - "R", "R.ITEMS", "R.ITEMS(3)" - are followed by their fields or
    // elements, read in the same go.
    std::vector<debug::Variable> Locals(int frame = 0, const std::set<std::string>& expanded = {});
    // any names - the watches - in a frame;
    std::vector<debug::Variable> Values(const std::vector<std::string>& names, int frame = 0);
    // the variables of each package on the stack, specification and body;
    std::vector<debug::PackageValues> Packages();
    // "name := value;" in a frame; DBMS_DEBUG's result, 0 when it took;
    int SetValue(int frame, const std::string& assignment);
    // and the DBMS_OUTPUT lines written since the last call, read in the target's session.
    std::vector<std::string> Output();
    // Once the run has ended (and before Finish): what it wrote after the last stop, which
    // Output can no longer reach - EXECUTE waits for good once the call is over.
    std::vector<std::string> FinalOutput();
    // A conditional breakpoint's condition where it is stopped (issue #77): true, false, or
    // nullopt with error set when it could not be evaluated - a typo should stop, not run on.
    std::optional<bool> Condition(const std::wstring& condition, std::string& error);
    // Continue, but run on past a stop at a breakpoint whose options say not yet (issue #77):
    // its condition false or NULL, or fewer hits than asked for. options are by breakpoint
    // number; hits counts, by number, the stops whose condition held - kept for the whole run.
    // Only a Run passes stops over: a step that lands on a breakpoint has done what was asked.
    // A condition that cannot be evaluated stops, with note saying why.
    // A collection's indexes in a frame (issue #78), first kIndexMax of them; total is how many
    // it has. result is GET_INDEXES': non-zero when the name is not a collection, or is NULL.
    std::vector<long long> Indexes(const std::string& name, int frame, int& result, int& total);
    debug::Stop ContinueWith(debug::Step step, const std::map<int, debug::BreakpointOptions>& options,
                             std::map<int, int>& hits, std::string& note);

    // Ends the run: aborts it if it has not ended, waits for the target, commits or rolls back
    // the target session's work and closes that session. One OracleDebugger, one run.
    void Finish(bool commit);
    // The error the user's block ended with, if it failed; empty when it ran to the end.
    std::string TargetError() const;
    // From any thread: breaks the target's call, for a run that will not stop by itself (a
    // loop with no breakpoint in it) while a Continue waits for it. The waiting call returns
    // with the end.
    void Interrupt();
    bool Running() const { return running_; }

private:
    debug::Stop Wait(const std::string& block);
    void FillUnitType(debug::Stop& stop);
    std::map<std::string, std::string> unitTypes_;  // "OWNER.NAME[.body]" -> object type
    std::string UnitType(const std::string& owner, const std::string& name, bool body);
    // A frame's source, by ALL_SOURCE's lines; the run's own block for an anonymous one.
    const std::wstring& SourceOf(const debug::Frame& f);
    std::map<std::string, std::wstring> sources_;
    // Issue #78: what a declared type is - from the source's own TYPE declarations, else the
    // dictionary (a table's %ROWTYPE, a package's types, schema object and collection types).
    struct TypeScope {
        std::map<std::string, debug::TypeInfo> local;   // the unit's, and its package spec's
        std::map<std::string, std::string> declared;    // the variables' declared types
        std::string owner, package;                     // the unit's; package empty outside one
    };
    TypeScope TypesFor(const debug::Frame& f);
    debug::TypeInfo Resolve(const std::string& type, const TypeScope& scope, int depth = 0);
    debug::TypeInfo DictionaryType(const std::string& type, const TypeScope& scope);
    void Classify(debug::Variable& v, const TypeScope& scope, int frame);
    void Expand(const debug::Variable& v, const TypeScope& scope, int frame, const std::set<std::string>& expanded,
                std::vector<debug::Variable>& out);
    std::map<std::string, debug::TypeInfo> dictionaryTypes_;
    std::string user_;  // the session's user: an anonymous block's types are its
    std::string block_;

    std::unique_ptr<OracleConnection> target_, debugger_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    mutable std::mutex mutex_;
    std::string targetError_;
    bool attached_ = false;
};

}  // namespace sqc
