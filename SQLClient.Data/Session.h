#pragma once

// One open database session: the user's connection and everything that talks to it.
//
// Two worker threads, each with its own Connection:
//   * the query worker runs what the user executes, so a long query never freezes the UI;
//   * the metadata worker serves the object tree, the schema browser and the search box on
//     a second connection, so browsing still works while a query runs (as Toad does).
// The UI never touches a Connection. It queues work here and is told, through the notify
// callback (which posts a window message), that events are waiting; it drains them on its
// own thread with TakeEvents.

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Assistant.h"
#include "Code.h"
#include "Engine.h"
#include "Import.h"
#include "TableDesign.h"

namespace sqc {

struct SessionEvent {
    enum class Type {
        Connected,          // message = server version
        ConnectFailed,      // message = error
        StatementStarted,   // statement
        ResultStarted,      // statement, columns
        Rows,               // statement, rows
        ResultFinished,     // statement, count, limited
        StatementFinished,  // statement, error?, message, affected, elapsed
        RunFinished,        // cancelled, pendingChanges, schema
        TransactionEnded,   // after Commit / Rollback: error?, message
        Schemas,            // names
        Databases,          // names = the databases the login can open, database = the current one (issue #117)
        Objects,            // schema, objects
        TableDetails,       // object, tableColumns, indexes, ddl
        Members,            // object, members (issue #22)
        Detail,             // object, tab, detail: one tab of the schema browser (issue #34)
        Monitor,            // monitor, detail: a Monitor page's grid (issue #48)
        Killed,             // monitor, summary = the statement run, error?, message (issue #59)
        SearchResults,      // message = the text searched, objects
        MetadataFailed,     // message
        ToolResult,         // run = the tool call's number, message = result for Claude, summary, error?
        SourceLoaded,       // run = the request's number, object, body, ddl = source (empty: none), error?
        ExportProgress,     // run = the export's number, count = objects done, affected = total, message = object
        ExportFinished,     // run, count = files written, names = failures ("SCHEMA.NAME: why"), cancelled, error?, message
        QueryResult,        // run = the request's number, columns, rows, error?, message (issue #51)
        Columns,            // object, tableColumns, error? - for code completion (issue #84)
        Value,              // run = the request's number, rows = one row of one cell, raw; error?, message (issue #97)
        ImportProgress,     // run = the import's number, count = rows done, affected = rows in all (issue #91)
        Designs,            // run = the request's number, schema, designs; error?, message (issue #95)
        ImportFinished,     // run, count = rows loaded, affected = rows refused, names = the first reasons
                            // ("row N: why"), cancelled, error?, message, pendingChanges
    };
    Type type = Type::Connected;
    uint64_t run = 0;    // the Run() this belongs to
    int statement = -1;  // index into that run's statements
    std::vector<Column> columns;
    std::vector<Row> rows;
    bool error = false, limited = false, cancelled = false, pendingChanges = false;
    // With pendingChanges: the open transaction holds locks (LOCK TABLE, SELECT ... FOR UPDATE) but has
    // changed nothing, so the UI says "holding locks" rather than "uncommitted changes" (issue #54).
    bool locksOnly = false;
    int64_t affected = -1;
    uint64_t count = 0;
    double elapsed = 0;
    std::string message, schema;
    // Connected, RunFinished, Databases: the database the connection is in (SQL Server; empty
    // for the engines with one catalog per connection). Issue #117.
    std::string database;
    std::vector<std::string> names;
    std::vector<ObjectInfo> objects;
    ObjectInfo object;
    std::vector<ColumnInfo> tableColumns;
    std::vector<IndexInfo> indexes;
    std::vector<ObjectMember> members;
    std::string ddl;
    std::string summary;  // ToolResult: the chat panel's line for it
    bool body = false;    // SourceLoaded: a package's or type's body, not its specification
    DetailTab tab = DetailTab::Columns;  // Detail
    ObjectDetail detail;                 // Detail, Monitor
    MonitorView monitor = MonitorView::Sessions;  // Monitor
    // StatementFinished, with RunOptions::serverOutput: the DBMS_OUTPUT lines the statement
    // wrote (issue #86), and whether there were more than were read (the rest was dropped).
    std::vector<std::string> output;
    bool outputCut = false;
    std::vector<design::Table> designs;  // Designs: every table of the schema (issue #95)
};

struct RunOptions {
    size_t fetchLimit = 10000;  // rows per result set before fetching stops
    // Issue #121: past the limit, read on to the end and drop the rows, rather than abandon the
    // cursor - SQL Server's STATISTICS PROFILE comes as a result set after the last row, and
    // abandoning throws the rest of the batch away. The server has to produce every row anyway
    // for the counts to be true.
    bool drainPastLimit = false;
    bool stopOnError = true;
    // Collect what each statement wrote with DBMS_OUTPUT into StatementFinished's output (issue
    // #86). Oracle only; the others have no such output and ignore it.
    bool serverOutput = false;
    // Bind variables' values, statement by statement (issue #87): binds[i] goes with statement
    // i. Shorter than the statements, or empty, is no binds for the rest.
    std::vector<std::vector<BindValue>> binds;
};

class Session {
public:
    Session(ConnectionProfile profile, std::function<void()> notify);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    const ConnectionProfile& Profile() const { return profile_; }
    Dialect SqlDialect() const { return DialectOf(profile_.engine); }

    void Connect(bool autocommit);
    // Runs statements (UTF-8) in order on the query worker; returns the run id events carry.
    uint64_t Run(std::vector<std::string> statements, RunOptions options);
    void Cancel();  // stops the running statement; returns at once
    void Commit();
    void Rollback();
    void SetAutocommit(bool on);
    bool Busy() const { return busy_; }

    void LoadSchemas();
    // Issue #117: the databases this login can open, as a Databases event (SQL Server).
    void LoadDatabases();
    // Moves both connections into `database` (USE), and answers with a Databases event once
    // the metadata connection is there, for the tree to reload. The saved profile is not
    // changed: it is this session's, and a reconnect after a drop goes back to the same one.
    void UseDatabase(std::string database);
    void LoadObjects(const std::string& schema);
    void LoadTableDetails(const ObjectInfo& object);
    void LoadMembers(const ObjectInfo& object);  // a package's or type's parts, for the tree
    // A table's or view's columns alone, for code completion (issue #84): LoadTableDetails
    // also builds the DDL, which on Oracle is DBMS_METADATA and far slower than a keystroke.
    // Always answers with a Columns event; a failure is an empty list with error set.
    void LoadColumns(const ObjectInfo& object);
    // Issue #85: the columns and the keys (indexes) of a table whose rows are to be edited,
    // as a Columns event carrying `request` in run (completion's requests carry 0).
    void LoadEditInfo(const ObjectInfo& object, uint64_t request);
    // Issue #97: one whole value - the first column of the first row of `sql`, a binary one as
    // its bytes - for the value viewer, when the grid has only the start of it. Read on the
    // query connection, so it sees the open transaction.
    void LoadValue(const std::string& sql, uint64_t request);
    // Issue #91: loads `table` by `plan` on the query connection - a run of its own, so Busy()
    // and Cancel() apply - answering with ImportProgress events and one ImportFinished.
    uint64_t Import(import::Plan plan, std::shared_ptr<const import::Table> table, Dialect dialect);
    // Issue #95: every table of a schema as the table designer models it - columns, indexes,
    // foreign keys, checks (SQLite: its CREATE and triggers) - for schema compare, in one
    // Designs event. On the metadata connection.
    void LoadDesigns(uint64_t request, const std::string& schema);
    // One tab of the schema browser's object panel (issue #34). Always answers with a Detail
    // event: a server error (no privilege, an older server's missing view) is in its
    // detail.error, not a MetadataFailed, so one unreadable tab never blanks the others.
    void LoadDetail(const ObjectInfo& object, DetailTab tab, size_t rowLimit);
    // A Monitor page (issue #48), on the metadata connection so it still answers while a
    // user's query is the thing stuck on a lock. Always answers with a Monitor event.
    void LoadMonitor(MonitorView view, size_t rowLimit);
    // Issue #59: runs a KillStatement against session 	arget on the metadata connection -
    // the user's own query may be the one blocked - and answers with a Killed event carrying
    // iew, so the page that asked can refresh. Refuses when target is the metadata
    // connection itself: the page would kill the connection it reads through.
    void KillSession(MonitorView view, std::string target, std::string sql);
    void Search(const std::string& text);
    // Runs one of the assistant's tools (issue #14) on the metadata connection - so it works
    // while a user query runs and never touches the user's transaction - and answers with a
    // ToolResult event carrying `call`. A statement still running after timeoutSeconds is
    // cancelled through the same path as the Stop button.
    void AssistantTool(uint64_t call, assistant::ToolCall tool, assistant::Access access, int timeoutSeconds = 30);

    // A code object's source (Connection::Source) for comparing with its file in git (issue
    // #17), on the metadata connection. Always answers with a SourceLoaded event carrying
    // `request`, failures included.
    void LoadSource(uint64_t request, const ObjectInfo& object, bool body);
    // A small catalog query of the app's own (the Execute dialog's arguments, issue #51), on the
    // metadata connection; read whole, up to rowLimit rows. Always answers with a QueryResult
    // event carrying request, failures included.
    void Query(uint64_t request, std::string sql, size_t rowLimit = 5000);
    // Writes every code object in `schemas` to its file under `folder` (the connection's git
    // folder), in the layout and with the extensions Code.h describes (issue #17: "create a
    // git repo and export all current code into the repo"). An existing file for an object -
    // any of its extensions - is overwritten with the database's version; others are created.
    // On the metadata connection, so the editor stays usable; progress comes back as
    // ExportProgress events and the end as ExportFinished. Setting *cancel stops it between
    // objects.
    //
    // lookIn, when given, is where an object's existing file is looked for instead of folder.
    // The Database export page (issue #28) exports into a temporary folder and compares it
    // with the git folder: each file has to come out under the name and extension the git
    // folder already uses for it (a hand-made .sql rather than the default .prc), or every
    // such object would look new in one place and missing from the other.
    //
    // tables: each table's CREATE TABLE too, as <SCHEMA>\table\<NAME>.sql (issue #111), for
    // schema compare to set the schema against. Only the Database export page asks: the
    // assistant's git_compare_database is about code.
    void ExportCode(uint64_t request, std::vector<std::string> schemas, std::wstring folder, code::Extensions extensions,
                    std::shared_ptr<std::atomic<bool>> cancel, std::wstring lookIn = {}, bool tables = false);

    std::vector<SessionEvent> TakeEvents();

private:
    struct Worker {
        std::thread thread;
        std::mutex lock;
        std::condition_variable wake;
        std::deque<std::function<void()>> jobs;
        bool stop = false;
        void Start();
        void Post(std::function<void()> job);
        void Stop();
    };

    void Emit(SessionEvent event);
    void RunJob(uint64_t id, const std::vector<std::string>& statements, const RunOptions& options);
    bool RunStatement(uint64_t id, int index, const std::string& sql, const RunOptions& options);
    void MetaJob(const std::function<void(Connection&)>& job);
    bool PendingChanges();
    std::unique_ptr<Connection> OpenMeta();  // metadata worker: opened, and in metaDatabase_

    ConnectionProfile profile_;
    std::function<void()> notify_;
    std::shared_ptr<Connection> conn_;  // query worker only (shared so a cancel can outlive the session)
    std::unique_ptr<Connection> meta_;  // metadata worker only, opened on first use
    // Connection::Cancel is thread-safe, but the pointer itself is swapped by the query
    // worker; the UI reads it under this lock.
    std::mutex connLock_;
    Worker query_, metadata_;
    std::mutex eventLock_;
    std::vector<SessionEvent> events_;
    // Run ids are unique for the life of the process, not per session: the UI keeps a tab's
    // last run id across a reconnect, and a per-session counter restarting at 1 sent a new
    // run's events to an old tab while the new one showed "Running..." for ever (issue #12).
    static inline std::atomic<uint64_t> nextRun_{1};
    std::atomic<bool> busy_{false};
    std::atomic<bool> cancelRequested_{false};
    bool dirty_ = false;  // a data change has run since the last commit/rollback (query worker)
    bool locked_ = false;  // a statement that holds locks until commit has run since then (issue #54)
    bool serverOutput_ = false;  // DBMS_OUTPUT is on for conn_ (issue #86; query worker)
    // Issue #117: the database each connection was moved to, kept by its own worker - not on
    // profile_, which the UI reads - so one reopened after a drop goes back into it.
    std::string queryDatabase_;  // query worker only
    std::string metaDatabase_;   // metadata worker only
};

}  // namespace sqc
