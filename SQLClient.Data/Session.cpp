#include "Session.h"

#include <chrono>
#include <filesystem>
#include <fstream>

#include "AssistantTools.h"
#include "Engines.h"
#include "ObjectDetails.h"
#include "SchemaCompare.h"
#include "Text.h"

namespace sqc {

namespace {

using Clock = std::chrono::steady_clock;

double Seconds(Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); }

// Rows go to the UI in batches: often enough that a slow query visibly fills in, rarely
// enough that a fast one is not thousands of window messages.
constexpr size_t kBatchRows = 500;
constexpr double kBatchSeconds = 0.1;

// One table as the designer models it, from the catalog: what schema compare compares (issue
// #95) and what a table's file in the git folder is written from (issue #111).
design::Table ReadDesign(Connection& c, const std::string& schema, const ObjectInfo& o, Dialect d) {
    auto rows = [&](const std::string& sql) {
        std::vector<Row> out;
        ExecResult r = c.Execute(sql);
        Row row;
        if (r.cursor)
            while (r.cursor->Fetch(row)) out.push_back(row);
        return out;
    };
    design::Table t = design::FromCatalog(o, c.TableColumns(schema, o.name), c.TableIndexes(schema, o.name), d);
    design::ReadForeignKeys(t, rows(design::ForeignKeysQuery(schema, o.name, d)), d);
    if (const std::string q = design::TableCommentQuery(schema, o.name, d); !q.empty())
        design::ReadTableComment(t, rows(q));  // issue #127
    if (d == Dialect::Sqlite) {
        design::ReadSqliteExtras(t, rows(design::SqliteExtrasQuery(schema, o.name)));
    } else {
        // A server too old for CHECK_CONSTRAINTS has none to compare.
        try {
            design::ReadChecks(t, rows(design::ChecksQuery(schema, o.name, d)), d);
        } catch (const DbError&) {
        }
    }
    return t;
}

}  // namespace

void Session::Worker::Start() {
    thread = std::thread([this] {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock l(lock);
                wake.wait(l, [this] { return stop || !jobs.empty(); });
                if (jobs.empty()) return;  // stop, and nothing left to do
                job = std::move(jobs.front());
                jobs.pop_front();
            }
            job();
        }
    });
}

void Session::Worker::Post(std::function<void()> job) {
    {
        std::lock_guard l(lock);
        jobs.push_back(std::move(job));
    }
    wake.notify_one();
}

void Session::Worker::Stop() {
    {
        std::lock_guard l(lock);
        stop = true;
    }
    wake.notify_one();
    if (thread.joinable()) thread.join();
}

Session::Session(ConnectionProfile profile, std::function<void()> notify)
    : profile_(std::move(profile)), notify_(std::move(notify)) {
    query_.Start();
    metadata_.Start();
}

Session::~Session() {
    Cancel();
    // Close each connection on the thread that used it, then stop the threads. Jobs still
    // queued behind these run first, which is fine - they finish quickly once cancelled.
    query_.Post([this] {
        std::lock_guard l(connLock_);
        conn_.reset();
    });
    metadata_.Post([this] { meta_.reset(); });
    query_.Stop();
    metadata_.Stop();
}

void Session::Emit(SessionEvent event) {
    bool wasEmpty = false;
    {
        std::lock_guard l(eventLock_);
        wasEmpty = events_.empty();
        events_.push_back(std::move(event));
    }
    // One wake-up per batch of events, not per event: the UI drains everything at once.
    if (wasEmpty && notify_) notify_();
}

std::vector<SessionEvent> Session::TakeEvents() {
    std::lock_guard l(eventLock_);
    std::vector<SessionEvent> out;
    out.swap(events_);
    return out;
}

void Session::Connect(bool autocommit) {
    busy_ = true;
    query_.Post([this, autocommit] {
        SessionEvent e;
        try {
            auto c = OpenConnection(profile_);
            if (!queryDatabase_.empty()) c->UseDatabase(queryDatabase_);  // issue #117
            c->SetAutocommit(autocommit);
            e.type = SessionEvent::Type::Connected;
            e.message = c->ServerVersion();
            e.schema = c->CurrentSchema();
            e.database = c->CurrentDatabase();
            std::lock_guard l(connLock_);
            conn_ = std::move(c);
            serverOutput_ = false;  // a new connection starts with DBMS_OUTPUT off
        } catch (const std::exception& ex) {
            e.type = SessionEvent::Type::ConnectFailed;
            e.error = true;
            e.message = ex.what();
        }
        busy_ = false;
        Emit(std::move(e));
    });
}

uint64_t Session::Run(std::vector<std::string> statements, RunOptions options) {
    const uint64_t id = nextRun_++;
    busy_ = true;
    cancelRequested_ = false;
    query_.Post([this, id, statements = std::move(statements), options] { RunJob(id, statements, options); });
    return id;
}

void Session::Cancel() {
    if (!busy_) return;
    cancelRequested_ = true;
    std::shared_ptr<Connection> c;
    {
        std::lock_guard l(connLock_);
        c = conn_;
    }
    // MySQL cancels by opening a side connection to send KILL QUERY, which can take a
    // moment on a slow network; never on the UI thread. The shared_ptr keeps the connection
    // alive even if the session closes before the kill lands.
    if (c) std::thread([c] { c->Cancel(); }).detach();
}

void Session::RunJob(uint64_t id, const std::vector<std::string>& statements, const RunOptions& options) {
    SessionEvent done;
    done.type = SessionEvent::Type::RunFinished;
    done.run = id;
    if (!conn_) {
        SessionEvent e;
        e.type = SessionEvent::Type::StatementFinished;
        e.run = id;
        e.statement = 0;
        e.error = true;
        e.message = "Not connected.";
        Emit(std::move(e));
    } else {
        // Issue #86: DBMS_OUTPUT on or off as this run asks. A failure here (a server without
        // the package) only means no output: the run goes ahead.
        if (options.serverOutput != serverOutput_) {
            try {
                conn_->SetServerOutput(options.serverOutput);
                serverOutput_ = options.serverOutput;
            } catch (...) {
            }
        }
        for (int i = 0; i < static_cast<int>(statements.size()); ++i) {
            if (cancelRequested_) break;
            SessionEvent started;
            started.type = SessionEvent::Type::StatementStarted;
            started.run = id;
            started.statement = i;
            Emit(std::move(started));
            if (!RunStatement(id, i, statements[i], options) && options.stopOnError) break;
        }
        try {
            done.pendingChanges = PendingChanges();
            done.locksOnly = locked_ && !dirty_;
            done.schema = conn_->CurrentSchema();
            // A USE typed in the editor moves the query connection; the UI moves the tree after it.
            done.database = conn_->CurrentDatabase();
            if (!done.database.empty()) queryDatabase_ = done.database;
        } catch (...) {
        }
    }
    done.cancelled = cancelRequested_;
    busy_ = false;
    Emit(std::move(done));
}

bool Session::RunStatement(uint64_t id, int index, const std::string& sql, const RunOptions& options) {
    const auto start = Clock::now();
    SessionEvent fin;
    fin.type = SessionEvent::Type::StatementFinished;
    fin.run = id;
    fin.statement = index;
    try {
        static const std::vector<BindValue> none;
        const size_t at = static_cast<size_t>(index);
        ExecResult r = conn_->Execute(sql, at < options.binds.size() ? options.binds[at] : none);  // issue #87
        int64_t affected = -1;
        std::string info;
        do {
            if (r.cursor) {
                Row row;
                // The first row before the columns: SQLite settles the numeric flag of
                // untyped expression columns from it (SqliteConnection.cpp).
                bool more = r.cursor->Fetch(row);
                SessionEvent head;
                head.type = SessionEvent::Type::ResultStarted;
                head.run = id;
                head.statement = index;
                head.columns = r.cursor->Columns();
                Emit(std::move(head));

                std::vector<Row> batch;
                uint64_t count = 0;
                bool limited = false;
                auto flushed = Clock::now();
                while (more) {
                    batch.push_back(std::move(row));
                    row = {};
                    ++count;
                    if (count >= options.fetchLimit) {
                        // Is there really more? Only then call it limited.
                        Row peek;
                        limited = r.cursor->Fetch(peek);
                        if (limited && options.drainPastLimit)
                            while (!cancelRequested_ && r.cursor->Fetch(peek)) {
                            }  // read, not kept; count stays the rows kept
                        break;
                    }
                    if (cancelRequested_) break;
                    if (batch.size() >= kBatchRows ||
                        std::chrono::duration<double>(Clock::now() - flushed).count() > kBatchSeconds) {
                        SessionEvent rows;
                        rows.type = SessionEvent::Type::Rows;
                        rows.run = id;
                        rows.statement = index;
                        rows.rows = std::move(batch);
                        Emit(std::move(rows));
                        batch.clear();
                        flushed = Clock::now();
                    }
                    more = r.cursor->Fetch(row);
                }
                if (!batch.empty()) {
                    SessionEvent rows;
                    rows.type = SessionEvent::Type::Rows;
                    rows.run = id;
                    rows.statement = index;
                    rows.rows = std::move(batch);
                    Emit(std::move(rows));
                }
                if ((limited && !options.drainPastLimit) || cancelRequested_) r.cursor->Abandon();
                SessionEvent tail;
                tail.type = SessionEvent::Type::ResultFinished;
                tail.run = id;
                tail.statement = index;
                tail.count = count;
                tail.limited = limited;
                Emit(std::move(tail));
                r.cursor.reset();
            } else if (r.affectedRows >= 0) {
                affected = (affected < 0 ? 0 : affected) + r.affectedRows;
            }
            if (!r.info.empty()) info = r.info;
        } while (!cancelRequested_ && conn_->NextResult(r));
        fin.affected = affected;
        fin.message = info;
        if (!conn_->Autocommit()) {
            const std::wstring text = Widen(sql);
            if (IsModifying(Classify(text))) dirty_ = true;
            // LOCK TABLE and SELECT ... FOR UPDATE change nothing, but their locks block other
            // sessions until COMMIT or ROLLBACK, so they count as an open transaction (issue #54).
            if (HoldsLocks(text, SqlDialect())) locked_ = true;
        }
    } catch (const DbError& e) {
        fin.error = true;
        fin.message = cancelRequested_ ? std::string("Cancelled.") : std::string(e.what());
    } catch (const std::exception& e) {
        fin.error = true;
        fin.message = e.what();
    }
    fin.elapsed = Seconds(start);
    // Issue #86: what the statement wrote, after it failed too - output up to the error is often
    // what says why. Outside elapsed, which is the statement's own time.
    if (serverOutput_ && options.serverOutput) {
        try {
            fin.output = conn_->TakeServerOutput(fin.outputCut);
        } catch (...) {
        }
    }
    Emit(std::move(fin));
    return !fin.error;
}

bool Session::PendingChanges() {
    // dirty_ alone over-reports (a MySQL DDL statement commits implicitly); the server's
    // in-transaction flag alone over-reports too (with autocommit off, a SELECT opens a
    // transaction). Both together mean "you changed something and have not committed".
    if (!conn_) return false;
    if (!conn_->InTransaction()) dirty_ = locked_ = false;
    return dirty_ || locked_;
}

void Session::Commit() {
    busy_ = true;
    query_.Post([this] {
        SessionEvent e;
        e.type = SessionEvent::Type::TransactionEnded;
        try {
            if (conn_) conn_->Commit();
            dirty_ = locked_ = false;
            e.message = "Committed.";
        } catch (const std::exception& ex) {
            e.error = true;
            e.message = ex.what();
        }
        e.pendingChanges = PendingChanges();
        e.locksOnly = locked_ && !dirty_;
        busy_ = false;
        Emit(std::move(e));
    });
}

void Session::Rollback() {
    busy_ = true;
    query_.Post([this] {
        SessionEvent e;
        e.type = SessionEvent::Type::TransactionEnded;
        try {
            if (conn_) conn_->Rollback();
            dirty_ = locked_ = false;
            e.message = "Rolled back.";
        } catch (const std::exception& ex) {
            e.error = true;
            e.message = ex.what();
        }
        e.pendingChanges = PendingChanges();
        e.locksOnly = locked_ && !dirty_;
        busy_ = false;
        Emit(std::move(e));
    });
}

void Session::SetAutocommit(bool on) {
    query_.Post([this, on] {
        SessionEvent e;
        e.type = SessionEvent::Type::TransactionEnded;
        try {
            if (conn_) conn_->SetAutocommit(on);
            // Turning autocommit on commits whatever was pending (MySQL does so itself; the
            // SQLite emulation needs telling).
            if (on && conn_ && conn_->InTransaction()) conn_->Commit();
            if (on) dirty_ = locked_ = false;
            e.message = on ? "Autocommit on." : "Autocommit off.";
        } catch (const std::exception& ex) {
            e.error = true;
            e.message = ex.what();
        }
        e.pendingChanges = PendingChanges();
        e.locksOnly = locked_ && !dirty_;
        Emit(std::move(e));
    });
}

void Session::MetaJob(const std::function<void(Connection&)>& job) {
    metadata_.Post([this, job] {
        try {
            if (!meta_) meta_ = OpenMeta();
            job(*meta_);
        } catch (const std::exception& ex) {
            // Reopen next time: the usual cause is a dropped connection.
            meta_.reset();
            SessionEvent e;
            e.type = SessionEvent::Type::MetadataFailed;
            e.error = true;
            e.message = ex.what();
            Emit(std::move(e));
        }
    });
}

std::unique_ptr<Connection> Session::OpenMeta() {
    auto c = OpenConnection(profile_);
    if (!metaDatabase_.empty()) c->UseDatabase(metaDatabase_);
    return c;
}

void Session::LoadDatabases() {
    MetaJob([this](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Databases;
        e.names = c.Databases();
        e.database = c.CurrentDatabase();
        Emit(std::move(e));
    });
}

void Session::UseDatabase(std::string database) {
    // The query connection first in its queue, after whatever runs there now. A failure is
    // reported by the metadata side, which tries the same USE; this one keeps its database.
    query_.Post([this, database] {
        std::shared_ptr<Connection> c;
        {
            std::lock_guard l(connLock_);
            c = conn_;
        }
        if (!c) return;
        try {
            c->UseDatabase(database);
            queryDatabase_ = database;
        } catch (...) {
        }
    });
    MetaJob([this, database](Connection& c) {
        c.UseDatabase(database);
        metaDatabase_ = database;
        SessionEvent e;
        e.type = SessionEvent::Type::Databases;
        e.names = c.Databases();
        e.database = c.CurrentDatabase();
        Emit(std::move(e));
    });
}

void Session::LoadSchemas() {
    MetaJob([this](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Schemas;
        e.names = c.Schemas();
        Emit(std::move(e));
    });
}

void Session::LoadObjects(const std::string& schema) {
    MetaJob([this, schema](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Objects;
        e.schema = schema;
        e.objects = c.Objects(schema);
        Emit(std::move(e));
    });
}

void Session::LoadTableDetails(const ObjectInfo& object) {
    MetaJob([this, object](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::TableDetails;
        e.object = object;
        if (object.type == ObjectType::Table || object.type == ObjectType::View)
            e.tableColumns = c.TableColumns(object.schema, object.name);
        if (object.type == ObjectType::Table) e.indexes = c.TableIndexes(object.schema, object.name);
        // Issue #34: a DDL the server cannot produce (the test server's broken DBMS_METADATA, issue #25)
        // no longer loses the columns and indexes with it; the DDL tab shows why instead.
        try {
            e.ddl = c.Ddl(object);
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::LoadColumns(const ObjectInfo& object) {
    MetaJob([this, object](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Columns;
        e.object = object;
        try {
            e.tableColumns = c.TableColumns(object.schema, object.name);
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::LoadValue(const std::string& sql, uint64_t request) {
    // On the query connection, not the metadata one: a value just saved from the grid is in the
    // tab's open transaction, which no other connection sees (SQLite's and InnoDB's readers get
    // the committed value). It waits behind a running statement, like any run.
    query_.Post([this, sql, request] {
        SessionEvent e;
        e.type = SessionEvent::Type::Value;
        e.run = request;
        try {
            if (!conn_) throw DbError("Not connected.");
            ExecResult r = conn_->Execute(sql);
            if (!r.cursor) throw DbError("The statement returned no rows.");
            r.cursor->SetRawBinary(true);
            Row row;
            if (!r.cursor->Fetch(row) || row.empty()) {
                r.cursor->Abandon();
                throw DbError("The row is not there any more: it was changed or deleted since it was fetched.");
            }
            // Read to the end rather than Abandon: the WHERE is the row's key, so there is no
            // more, and MySQL abandons a streamed result by killing the query.
            Row rest;
            while (r.cursor->Fetch(rest)) {
            }
            e.rows.push_back(Row{std::move(row[0])});
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

uint64_t Session::Import(import::Plan plan, std::shared_ptr<const import::Table> table, Dialect dialect) {
    const uint64_t id = nextRun_++;
    busy_ = true;
    cancelRequested_ = false;
    query_.Post([this, id, plan = std::move(plan), table, dialect] {
        SessionEvent done;
        done.type = SessionEvent::Type::ImportFinished;
        done.run = id;
        constexpr size_t kMaxReasons = 1000;
        uint64_t loaded = 0, refused = 0;
        try {
            if (!conn_) throw DbError("Not connected.");
            if (!plan.create.empty()) conn_->Execute(Narrow(plan.create));
            const bool autocommit = conn_->Autocommit();
            size_t sinceCommit = 0, done_ = 0, bytes = 0;
            std::vector<std::string> values;
            std::vector<size_t> lines;
            auto insert = [&](const std::vector<std::string>& v) {
                conn_->Execute(Narrow(import::InsertSql(plan, v, dialect)));
                dirty_ = true;
            };
            auto flush = [&] {
                if (values.empty()) return;
                try {
                    insert(values);
                    loaded += values.size();
                } catch (const std::exception& ex) {
                    // One bad row fails its whole INSERT (each is atomic on all three), so go
                    // again a row at a time to load the rest and say which rows and why. Not
                    // after a cancel, whose KILL QUERY / OCIBreak is what failed it.
                    if (cancelRequested_) throw;
                    for (size_t k = 0; k < values.size(); ++k) {
                        if (cancelRequested_) break;
                        try {
                            if (values.size() == 1) throw;
                            insert({values[k]});
                            ++loaded;
                        } catch (const std::exception& one) {
                            ++refused;
                            if (done.names.size() < kMaxReasons)
                                done.names.push_back("row " + std::to_string(lines[k]) + ": " + (values.size() == 1 ? ex.what() : one.what()));
                        }
                    }
                }
                done_ += values.size();
                sinceCommit += values.size();
                values.clear();
                lines.clear();
                bytes = 0;
                if (!autocommit && plan.commitEvery != 0 && plan.commitEvery != import::kNoCommit && sinceCommit >= plan.commitEvery) {
                    conn_->Commit();
                    dirty_ = locked_ = false;
                    sinceCommit = 0;
                }
                SessionEvent p;
                p.type = SessionEvent::Type::ImportProgress;
                p.run = id;
                p.count = done_;
                p.affected = static_cast<int64_t>(table->rows.size());
                Emit(std::move(p));
            };
            const size_t batch = import::BatchRows(dialect);
            for (size_t i = 0; i < table->rows.size() && !cancelRequested_; ++i) {
                std::string v = import::RowValues(plan, table->rows[i], dialect);
                if (values.size() >= batch || (!values.empty() && bytes + v.size() > import::kBatchBytes)) flush();
                bytes += v.size() + 4;
                values.push_back(std::move(v));
                lines.push_back(plan.firstLine + i);
            }
            if (!cancelRequested_) flush();
            if (!autocommit && plan.commitEvery == 0 && !cancelRequested_) {
                conn_->Commit();
                dirty_ = locked_ = false;
            }
        } catch (const std::exception& ex) {
            done.error = !cancelRequested_;
            done.message = ex.what();
        }
        done.count = loaded;
        done.affected = static_cast<int64_t>(refused);
        done.cancelled = cancelRequested_;
        try {
            done.pendingChanges = PendingChanges();
            done.locksOnly = locked_ && !dirty_;
        } catch (...) {
        }
        busy_ = false;
        Emit(std::move(done));
    });
    return id;
}

void Session::LoadDesigns(uint64_t request, const std::string& schema) {
    MetaJob([this, request, schema](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Designs;
        e.run = request;
        e.schema = schema;
        const Dialect d = SqlDialect();
        try {
            for (const auto& o : c.Objects(schema))
                if (o.type == ObjectType::Table) e.designs.push_back(ReadDesign(c, schema, o, d));
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::LoadEditInfo(const ObjectInfo& object, uint64_t request) {
    MetaJob([this, object, request](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Columns;
        e.run = request;
        e.object = object;
        try {
            e.tableColumns = c.TableColumns(object.schema, object.name);
            e.indexes = c.TableIndexes(object.schema, object.name);
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::LoadDetail(const ObjectInfo& object, DetailTab tab, size_t rowLimit) {
    MetaJob([this, object, tab, rowLimit](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Detail;
        e.object = object;
        e.tab = tab;
        e.detail = LoadObjectDetail(c, object, tab, rowLimit);
        Emit(std::move(e));
    });
}

void Session::LoadMonitor(MonitorView view, size_t rowLimit) {
    MetaJob([this, view, rowLimit](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Monitor;
        e.monitor = view;
        e.detail = sqc::LoadMonitor(c, view, rowLimit);  // the free function, not this member
        Emit(std::move(e));
    });
}

void Session::KillSession(MonitorView view, std::string target, std::string sql) {
    // Posted directly rather than through MetaJob, so a failure - no privilege, a session
    // already gone - comes back as Killed with the server's words, not MetadataFailed.
    metadata_.Post([this, view, target = std::move(target), sql = std::move(sql)] {
        SessionEvent e;
        e.type = SessionEvent::Type::Killed;
        e.monitor = view;
        e.summary = sql;
        try {
            if (!meta_) meta_ = OpenMeta();
            std::string self;
            if (const std::string q = OwnSessionQuery(profile_.engine); !q.empty()) {
                ExecResult r = meta_->Execute(q);
                Row row;
                if (r.cursor && r.cursor->Fetch(row) && !row.empty()) self = row[0].text;
                if (r.cursor) r.cursor->Abandon();
            }
            if (!self.empty() && self == target) {
                e.error = true;
                e.message = "That is the connection this page reads through; the app would lose it.";
            } else {
                meta_->Execute(sql);
            }
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        } catch (const std::exception& ex) {
            meta_.reset();  // reopen next time: the usual cause is a dropped connection
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::LoadMembers(const ObjectInfo& object) {
    MetaJob([this, object](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::Members;
        e.object = object;
        e.members = c.Members(object);
        Emit(std::move(e));
    });
}

namespace {

// Cancels a statement that runs too long, from a second thread, through Connection::Cancel -
// the thread-safe path the Stop button uses (issues #11, #12).
class Watchdog {
public:
    Watchdog(Connection& c, int seconds) : thread_([this, &c, seconds] {
        std::unique_lock l(lock_);
        if (!wake_.wait_for(l, std::chrono::seconds(seconds), [this] { return done_; })) {
            fired_ = true;
            l.unlock();
            c.Cancel();
        }
    }) {}
    ~Watchdog() {
        {
            std::lock_guard l(lock_);
            done_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    bool Fired() const { return fired_; }

private:
    std::mutex lock_;
    std::condition_variable wake_;
    bool done_ = false;
    std::atomic<bool> fired_{false};
    std::thread thread_;  // last: starts once the members above exist
};

}  // namespace

void Session::AssistantTool(uint64_t call, assistant::ToolCall tool, assistant::Access access, int timeoutSeconds) {
    // Posted directly rather than through MetaJob: the chat waits on this answer, so even a
    // failure to open the connection must come back as a ToolResult, never only as
    // MetadataFailed.
    metadata_.Post([this, call, tool = std::move(tool), access, timeoutSeconds] {
        SessionEvent e;
        e.type = SessionEvent::Type::ToolResult;
        e.run = call;
        try {
            if (!meta_) meta_ = OpenMeta();
            ToolOutcome r;
            bool fired = false;
            {
                Watchdog dog(*meta_, timeoutSeconds);
                r = RunAssistantTool(*meta_, tool, access, SqlDialect());
                fired = dog.Fired();
            }
            if (fired) {
                r.error = true;
                r.content = "The statement was stopped after " + std::to_string(timeoutSeconds) +
                            " seconds. Try a cheaper query, for example with a narrower WHERE or a LIMIT.";
                r.summary = tool.name + " stopped after " + std::to_string(timeoutSeconds) + " s";
            }
            e.message = std::move(r.content);
            e.summary = std::move(r.summary);
            e.error = r.error;
        } catch (const std::exception& ex) {
            meta_.reset();  // reopen next time: the usual cause is a dropped connection
            e.error = true;
            e.message = std::string("The app could not run the tool: ") + ex.what();
            e.summary = tool.name + " failed: " + ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::Query(uint64_t request, std::string sql, size_t rowLimit) {
    metadata_.Post([this, request, sql = std::move(sql), rowLimit] {
        SessionEvent e;
        e.type = SessionEvent::Type::QueryResult;
        e.run = request;
        try {
            if (!meta_) meta_ = OpenMeta();
            ExecResult r = meta_->Execute(sql);
            if (r.cursor) {
                e.columns = r.cursor->Columns();
                Row row;
                while (e.rows.size() < rowLimit && r.cursor->Fetch(row)) e.rows.push_back(row);
                r.cursor->Abandon();
            }
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        } catch (const std::exception& ex) {
            meta_.reset();
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::LoadSource(uint64_t request, const ObjectInfo& object, bool body) {
    // Issue #17. Like AssistantTool, posted directly: the tab waits on this answer, so a
    // failure must come back as SourceLoaded too, or the tab would say "Comparing..." for ever.
    metadata_.Post([this, request, object, body] {
        SessionEvent e;
        e.type = SessionEvent::Type::SourceLoaded;
        e.run = request;
        e.object = object;
        e.body = body;
        try {
            if (!meta_) meta_ = OpenMeta();
            e.ddl = meta_->Source(object, body);
        } catch (const DbError& ex) {
            e.error = true;
            e.message = ex.what();
        } catch (const std::exception& ex) {
            meta_.reset();  // reopen next time: the usual cause is a dropped connection
            e.error = true;
            e.message = ex.what();
        }
        Emit(std::move(e));
    });
}

void Session::ExportCode(uint64_t request, std::vector<std::string> schemas, std::wstring folder, code::Extensions extensions,
                         std::shared_ptr<std::atomic<bool>> cancel, std::wstring lookIn, bool tables) {
    if (lookIn.empty()) lookIn = folder;
    metadata_.Post([this, request, schemas = std::move(schemas), folder = std::move(folder), extensions,
                    cancel = std::move(cancel), lookIn = std::move(lookIn), tables] {
        SessionEvent done;
        done.type = SessionEvent::Type::ExportFinished;
        done.run = request;
        try {
            if (!meta_) meta_ = OpenMeta();
            // List first, so progress can say "n of total". A package or type is two files.
            struct Item {
                ObjectInfo object;
                bool body;
                code::Kind kind;
                bool table = false;  // its file is the CREATE TABLE (issue #111), not code
            };
            std::vector<Item> items;
            for (const auto& schema : schemas) {
                if (cancel->load()) break;
                for (const auto& o : meta_->Objects(schema)) {
                    if (tables && o.type == ObjectType::Table) {
                        ObjectInfo object = o;
                        if (object.schema.empty()) object.schema = schema;
                        items.push_back({std::move(object), false, code::Kind::View, true});
                        continue;
                    }
                    if (!code::IsCode(o.type)) continue;
                    for (bool body : {false, true}) {
                        if (body && !code::HasBody(o.type)) continue;
                        const auto kind = code::KindOf(o.type, body);
                        if (!kind || !code::EngineHas(profile_.engine, *kind) || extensions[*kind].empty()) continue;
                        ObjectInfo object = o;
                        if (object.schema.empty()) object.schema = schema;
                        items.push_back({std::move(object), body, *kind});
                    }
                }
            }
            for (size_t i = 0; i < items.size(); ++i) {
                if (cancel->load()) {
                    done.cancelled = true;
                    break;
                }
                const Item& it = items[i];
                const std::string label = it.object.schema + "." + it.object.name + (it.body ? " (body)" : "");
                {
                    SessionEvent p;
                    p.type = SessionEvent::Type::ExportProgress;
                    p.run = request;
                    p.count = i;
                    p.affected = static_cast<int64_t>(items.size());
                    p.message = label;
                    Emit(std::move(p));
                }
                std::string source;
                try {
                    source = it.table ? compare::TableFile(ReadDesign(*meta_, it.object.schema, it.object, SqlDialect()), SqlDialect())
                                      : meta_->Source(it.object, it.body);
                } catch (const DbError& ex) {
                    done.names.push_back(label + ": " + ex.what());
                    continue;
                }
                if (source.empty()) continue;  // a package with no body, say
                std::filesystem::path path;
                if (it.table) {
                    path = std::filesystem::path(folder) / code::TablePath(Widen(it.object.schema), Widen(it.object.name));
                } else {
                    // The file this object already has, under any of its extensions; else a new
                    // one with the first.
                    const auto candidates =
                        code::CandidatePaths(Widen(it.object.schema), it.kind, Widen(it.object.name), extensions[it.kind]);
                    path = std::filesystem::path(folder) / candidates.front();
                    for (const auto& c : candidates)
                        if (std::filesystem::exists(std::filesystem::path(lookIn) / c)) {
                            path = std::filesystem::path(folder) / c;
                            break;
                        }
                }
                std::error_code ec;
                std::filesystem::create_directories(path.parent_path(), ec);
                // UTF-8 without a BOM and CRLF line ends: what the editor's Save writes.
                std::string text;
                text.reserve(source.size() + source.size() / 20);
                for (char ch : source) {
                    if (ch == '\r') continue;
                    if (ch == '\n') text += '\r';
                    text += ch;
                }
                if (text.empty() || text.back() != '\n') text += "\r\n";
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                out.write(text.data(), static_cast<std::streamsize>(text.size()));
                if (!out) {
                    done.names.push_back(label + ": couldn't write " + Narrow(path.wstring()));
                    continue;
                }
                ++done.count;
            }
            done.affected = static_cast<int64_t>(items.size());
        } catch (const DbError& ex) {
            done.error = true;
            done.message = ex.what();
        } catch (const std::exception& ex) {
            meta_.reset();
            done.error = true;
            done.message = ex.what();
        }
        Emit(std::move(done));
    });
}
void Session::Search(const std::string& text) {
    MetaJob([this, text](Connection& c) {
        SessionEvent e;
        e.type = SessionEvent::Type::SearchResults;
        e.message = text;
        e.objects = c.Search(text, 60);
        Emit(std::move(e));
    });
}

}  // namespace sqc
