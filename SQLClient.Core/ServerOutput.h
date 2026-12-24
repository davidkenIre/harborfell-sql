#pragma once

// Oracle's DBMS_OUTPUT after an ordinary run (issue #86). Until now only the debugger read it
// (issue #52), so PUT_LINE from a script or an anonymous block went nowhere unless it was
// debugged - where Toad, PL/SQL Developer, DataGrip and DBeaver all show it after any run.
//
// The session turns DBMS_OUTPUT on (ENABLE(NULL): no buffer limit) and, after each statement,
// reads what it wrote with OutputBlock. Pure here: the block and the reading of its answer, so
// the tests check both without a database.
//
// Why a block of its own rather than the debugger's (Debugger.h, FinalOutputBlock): that one
// cuts every line to 300 characters, to fit a fixed number of lines in each out-bind, which is
// fine for a peek while stepping but not for a script's report. This one fills each out-bind
// with whole lines until the next might not fit, and only a line over kLineBytes is cut.

#include <optional>
#include <string>
#include <vector>

namespace sqc::output {

// Out-binds a call: kBinds of 4000 bytes each (RunBlock's size: a larger VARCHAR2 bind goes to
// the server as a LONG), then one more saying whether lines are still waiting.
constexpr int kBinds = 10;
// A longer line is cut to this many bytes, "..." included, so any line fits an empty bind.
constexpr int kLineBytes = 2000;
// Calls made after one statement before the rest is let go, so a loop that printed a million
// lines does not hold the run: 25 calls carry at least 250 full-length lines, and many
// thousands of short ones.
constexpr int kMaxCalls = 25;

std::string OutputBlock();

// The lines in one call's answer (kBinds + 1 values); more = the buffer had more to give.
std::vector<std::string> ReadOutput(const std::vector<std::optional<std::string>>& answer, bool& more);

}  // namespace sqc::output
