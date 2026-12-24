#pragma once

// Change-request scripts (issue #71): how the assistant changes a database whose instance has
// a git folder. Pure logic - names, paths, and reading scripts the way SQL*Plus does - so the
// tests drive it without a server, a repository or a window.
//
// Under the instance root, next to the schema folders:
//
//     _Scripts\<Year>\<ChangeRequestID>\01_ACME_DDL.sql   DDL, and @@ lines that pull in code files
//     _Scripts\<Year>\<ChangeRequestID>\02_ACME_DML.sql   data changes, ending in COMMIT
//
// Code (views, procedures, functions, packages, types, triggers) is never written into a step:
// it lives only in its object file (ACME\function\X.fnc, see Code.h), and the DDL step names it
// with "@@../../../ACME/function/X.fnc". So a step can't drift from the code in the repository.
// The user's own DevOps runner deploys the same files to Production with SQL*Plus, completely
// independent of Harborfell (which never changes Production: issue #70). That is why the steps
// are read here exactly as SQL*Plus would read them, and anything SQL*Plus would do
// differently (a lone "/" running a statement twice, a blank line cutting a statement short, a
// statement never terminated) is refused rather than quietly run another way.
//
// SQL Server (issue #124): the runner is sqlcmd, so steps are read as sqlcmd reads them:
// batches ended by GO lines, sent whole. Two things differ from SQL*Plus, both found by trying
// sqlcmd 15: ":r path" resolves against sqlcmd's working directory, not the including file's
// folder - there is no @@ - so include lines are relative to the instance root, and the runner
// starts sqlcmd there ("cd <root>; sqlcmd -b -i _Scripts/2026/CR/01_sales_DDL.sql"); and T-SQL
// has no session schema to set, so object files name their schema (CREATE OR ALTER PROCEDURE
// sales.p) and steps open with SET ANSI_NULLS ON / SET QUOTED_IDENTIFIER ON instead: SQL
// Server stores both with every procedure, view and function, and sqlcmd without -I has
// QUOTED_IDENTIFIER OFF, so what the runner made would otherwise differ from what ran here.

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "Code.h"
#include "Sql.h"

namespace sqc::scripts {

inline constexpr const wchar_t* kFolder = code::kScriptsFolder;

// A change request's ID, as the user supplies it: 1-40 letters, digits, '-' and '_', so it is
// always a single safe folder name.
bool CheckChangeRequestId(std::wstring_view id, std::string& error);

enum class StepKind { Ddl, Dml };
// "01_ACME_DDL.sql". The number (1-99) orders the steps across schemas.
std::wstring StepFileName(int number, std::wstring_view schema, StepKind kind);
bool ParseStepFileName(std::wstring_view name, int& number, std::wstring& schema, StepKind& kind);
// "cr/1234": the branch a change request is offered (issue #72).
std::wstring BranchName(std::wstring_view id);
// "_Scripts\2026\1234", relative to the instance root.
std::wstring ChangeRequestFolder(int year, std::wstring_view id);
// The line a step in a change request's folder uses to run an object file (relative to the
// instance root, either slash): "@@../../../ACME/function/X.fnc".
std::wstring IncludeLine(std::wstring_view objectRelative);
// SQL Server: ':r "sales/procedure/x.sql"', relative to the instance root (see above).
std::wstring IncludeLine(std::wstring_view objectRelative, Dialect dialect);
// "ALTER SESSION SET CURRENT_SCHEMA = ACME;": the object files are unqualified, so this is
// what makes them land in the step's schema whoever the runner connects as.
std::wstring SchemaLine(std::wstring_view schema);
// SQL Server's first batch of every step: SET ANSI_NULLS ON; SET QUOTED_IDENTIFIER ON; GO.
std::wstring SqlServerPreamble();
// A SQL Server step's whole text from what write_step was given: the preamble (unless the
// content sets QUOTED_IDENTIFIER itself), the content ending in a GO line, and a DML step
// wrapped in BEGIN / COMMIT TRANSACTION unless it handles its own transaction. sqlcmd -b ends
// the session at an error, which rolls the transaction back.
std::wstring SqlServerStep(std::wstring_view content, StepKind kind, bool ownTransaction);

// An object file's text as SQL*Plus needs it: a PL/SQL unit ends with a "/" line, a view with
// ";" (or "/"). Line feeds only; the file writer picks the line endings.
std::wstring ObjectFileText(std::wstring_view code, code::Kind kind);
// SQL Server: the statement and a GO line, since CREATE PROCEDURE and the rest must each be
// alone in a batch.
std::wstring ObjectFileText(std::wstring_view code, code::Kind kind, Dialect dialect);

// --- Reading a script as SQL*Plus does (Oracle) ----------------------------------------------

struct Item {
    enum class Type { Statement, Include, Skipped, Exit } type = Type::Statement;
    std::wstring text;  // Statement: the SQL (a PL/SQL unit with its final ";"); Include: the path;
                        // Skipped: the SQL*Plus command
    bool relativeToScript = false;  // Include: @@ (the script's folder) rather than @ (the instance root)
    int line = 0;                   // 1-based, where it starts
};
// Statements end with ";" or a "/" line; PL/SQL units (CREATE PROCEDURE ..., BEGIN ...) only
// with "/". Between statements, a line may be a SQL*Plus command:
//   @file, @@file, START file       Include (".sql" added when the name has no extension)
//   SET, PROMPT, WHENEVER, SHOW, SPOOL, REM, DEFINE, COLUMN, ...   Skipped (they change only
//                                   SQL*Plus's own behaviour)
//   EXEC[UTE] proc(...)             the statement BEGIN proc(...); END;
//   EXIT, QUIT                      Exit: nothing after it runs
//   CONNECT, HOST, !, DISCONNECT    refused: a script never changes the connection or runs
//                                   programs on the machine
// SET TRANSACTION / ROLE / CONSTRAINTS are SQL, not SQL*Plus. Refused as SQL*Plus would
// misread them: a "/" straight after a statement that ended with ";" (SQL*Plus runs it
// again), a blank line inside a SQL statement (SQL*Plus stops reading it there, unless the
// script SETs SQLBLANKLINES ON), and a statement left unterminated at the end of the file.
bool ParseSqlPlus(std::wstring_view script, std::vector<Item>& items, std::string& error);
// sqlcmd (issue #124): a Statement is a whole batch, up to a GO line (or the end of the file,
// which sqlcmd runs too). Between batches:
//   :r file                         Include, relative to the instance root
//   :on error, :out, :error, :xml, :perftrace, :help, :list, :listvar, :serverlist   Skipped
//   EXIT, QUIT, :exit, :quit        Exit (with no query in brackets)
//   :connect, !!, :ed, :reset       refused, as CONNECT and HOST are
//   :setvar, and $( in a batch      refused: the app runs the text as written, and sqlcmd
//                                   would substitute variables into it first
// Refused as sqlcmd would misread them: GO n (runs the batch n times), :r inside a batch
// (sqlcmd splices the file in there), a GO line inside a string or block comment (sqlcmd
// ends the batch there anyway).
bool ParseSqlcmd(std::wstring_view script, std::vector<Item>& items, std::string& error);
// The reader for the dialect: sqlcmd's for SQL Server, SQL*Plus's otherwise.
bool ParseScript(std::wstring_view script, Dialect dialect, std::vector<Item>& items, std::string& error);

// A script with every include expanded, in the order SQL*Plus would run it.
struct ExpandedStatement {
    std::wstring sql;
    std::wstring file;  // relative to the instance root, backslashes
    int line = 0;
};
// Reads a file relative to the instance root (backslashes).
using Reader = std::function<bool(const std::wstring& relative, std::wstring& text, std::string& error)>;
// files receives every file read, the script first. Includes must stay inside the instance
// root; nesting is limited to 8 and a file including itself is refused.
bool ExpandScript(const std::wstring& scriptRelative, const Reader& read, std::vector<ExpandedStatement>& out,
                  std::vector<std::wstring>& files, std::string& error, Dialect dialect = Dialect::Oracle);
// "_Scripts\2026\1" + "../../../ACME/f.fnc" -> "ACME\f.fnc". False when it leaves the root or is absolute.
bool ResolveInclude(std::wstring_view baseFolder, std::wstring_view path, std::wstring& resolved);

}  // namespace sqc::scripts
