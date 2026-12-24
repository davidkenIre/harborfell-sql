#pragma once

// Query plans (issue #96): the statements that ask each engine for a statement's plan - the
// optimizer's estimate, or what really happened when it ran - and the rows they answer with,
// read into one tree the editor draws.
//
// The plan comes back as ordinary result rows, so an explain stays an ordinary run of the
// session (a tab's run, with Stop, the elapsed time and the Messages tab); only the drawing
// differs. Where the rows cannot be read as a tree, the editor shows them as a grid, as before.
//
//   Oracle    EXPLAIN PLAN SET STATEMENT_ID ... FOR, then PLAN_TABLE's own columns (not
//             DBMS_XPLAN's text, which would have to be parsed back out of its ASCII table).
//             With statistics: the query is run to its last row with the gather_plan_statistics
//             hint, then V$SQL_PLAN_STATISTICS_ALL is read for it. Not V$SQL_MONITOR, nor
//             DBMS_SQLTUNE: those are the Tuning Pack, a separate licence the user may not have.
//   MySQL     8.0.16+: EXPLAIN FORMAT=TREE; with statistics (8.0.18+) EXPLAIN ANALYZE. Both
//             answer with one text cell, an indented tree. Older servers: classic EXPLAIN.
//   MariaDB   EXPLAIN; with statistics ANALYZE, which adds r_rows. One row per table, flat.
//   SQLite    EXPLAIN QUERY PLAN: id/parent rows. It keeps no run statistics.
//   SQL Server SET SHOWPLAN_ALL ON: a row per operator (NodeId/Parent, estimated rows, subtree
//             cost) instead of running it. With statistics (issue #121): SET STATISTICS PROFILE
//             ON, which runs it and adds Rows and Executes - actual counts - to the same rows,
//             as a result set after the query's own. Its rows are read to the end and dropped
//             past the fetch limit (RunOptions::drainPastLimit): the profile comes only once
//             the last row has been sent. Tabular rather than STATISTICS XML, which would need
//             an XML reader for what these columns already say; it gives no time per operator.
//
// "With statistics" runs the statement, so it is offered for plain queries only: a DML
// statement would really change data (EXPLAIN ANALYZE and ANALYZE execute UPDATE and DELETE),
// and SELECT ... FOR UPDATE would really take its locks.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"
#include "ResultData.h"
#include "Sql.h"

namespace sqc::plan {

// What the statements depend on: the engine and, for MySQL, which kind and version.
struct Server {
    Dialect dialect = Dialect::MySql;
    bool mariadb = false;
    int major = 0, minor = 0, patch = 0;
};
// From the server's version string ("8.0.36", "10.11.6-MariaDB-log", "Oracle Database 19c...").
Server ParseServer(Dialect dialect, std::string_view version);

struct Request {
    std::vector<std::wstring> statements;  // the last one answers with the plan's rows
    std::wstring error;                    // why it cannot be done; statements empty
};
// tag: a number unique to this explain, so its rows are told from earlier ones (Oracle's
// PLAN_TABLE keeps every explain of the session; V$SQL every statement of the server).
Request Statements(std::wstring_view sql, const Server& server, bool actual, uint64_t tag);
// Whether "with statistics" can be had at all on this server (the editor greys it out).
bool CanRunWithStatistics(const Server& server);

struct Node {
    int id = 0;
    int parent = -1;  // the parent's id; -1 for a root
    int depth = 0;
    std::string operation, object, predicates;
    // -1: the engine does not say.
    double cost = -1, rows = -1, bytes = -1;
    double actualRows = -1, timeMs = -1, starts = -1, buffers = -1;
};

struct Plan {
    std::vector<Node> nodes;  // in the order drawn: each parent before its children
    bool actual = false;      // has run statistics
    bool costs = false;       // has costs
};
// The plan in the rows an explain answered with; empty nodes when they are not one it knows.
Plan Parse(const ResultData& data, Dialect dialect);
// Each node's share of the whole (0..1): of the time it took itself, when the plan was run,
// else of its own cost - the engines give both as totals that include the children's.
std::vector<double> Shares(const Plan& plan);

}  // namespace sqc::plan
