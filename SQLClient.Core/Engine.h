#pragma once

// The database engine interface (issue #4). Core defines it and holds no driver: MySQL and
// SQLite implement it in SQLClient.Data, and the tests can drive the rest of the app against
// either without the UI. Text crossing this interface is UTF-8, which is what both client
// libraries speak natively; the UI converts at its edge.
//
// Threading contract: a Connection is used by one thread at a time (the session's worker),
// except Cancel(), which is designed to be called from another thread while a statement runs.

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Sql.h"

namespace sqc {

// The values are stored in saved profiles (ProfileStore): append, never renumber.
enum class EngineKind { MySql = 0, Sqlite = 1, Oracle = 2, SqlServer = 3 };  // SqlServer: issue #115

inline Dialect DialectOf(EngineKind kind) {
    switch (kind) {
        case EngineKind::MySql: return Dialect::MySql;
        case EngineKind::Oracle: return Dialect::Oracle;
        case EngineKind::SqlServer: return Dialect::SqlServer;
        case EngineKind::Sqlite: break;
    }
    return Dialect::Sqlite;
}
// The listener port a new profile starts with.
inline int DefaultPort(EngineKind kind) {
    return kind == EngineKind::Oracle ? 1521 : kind == EngineKind::SqlServer ? 1433 : 3306;
}
const wchar_t* EngineName(EngineKind kind);

// The colour a connection is tagged with, Toad-style, so a production session can never be
// mistaken for a development one at a glance. Production also asks before DML/DDL (issue #9).
enum class Environment { None = 0, Development = 1, Test = 2, Production = 3 };

enum class SslMode { Disabled = 0, Preferred = 1, Required = 2 };

// Reaching a server through SSH (issue #94): a local port forward to the database, opened by
// Windows' own OpenSSH client before connecting (SshTunnel.h). Belongs to the instance, like
// the host it leads to - which is then the host as the SSH server sees it ("127.0.0.1" for a
// database on the SSH server itself).
enum class SshAuth { Agent = 0, Key = 1, Password = 2 };
struct SshSettings {
    std::wstring host;  // empty: no tunnel
    int port = 22;
    std::wstring user;
    SshAuth auth = SshAuth::Agent;  // Agent: the Windows OpenSSH agent, or ssh's own default keys
    std::wstring keyFile;           // Key: the private key file
    std::wstring secret;            // Password: the password; Key: the key's passphrase, if any. DPAPI in the store
    bool On() const { return !host.empty(); }
    bool operator==(const SshSettings&) const = default;
};

struct ConnectionProfile {
    std::wstring id;  // stable key in the profile store; empty for an unsaved profile
    std::wstring name;
    EngineKind engine = EngineKind::MySql;
    Environment environment = Environment::None;
    // MySQL and Oracle
    std::wstring host;
    int port = 3306;
    std::wstring user;
    std::wstring password;
    std::wstring schema;
    SslMode ssl = SslMode::Preferred;
    // Oracle: the service name for an Easy Connect string (host:port/service). With no host it
    // is used as the whole connect string instead - a tnsnames.ora alias or a full descriptor.
    std::wstring service;
    // SQLite
    std::wstring file;
    bool createIfMissing = false;

    bool savePassword = true;
    // What the Claude assistant may read on this connection (issue #15): an assistant::Access
    // value, or -1 for the default - Off on Production and the built-in profile, Schema only
    // elsewhere. Stored only once chosen, so changing a profile's environment moves an
    // untouched one with it.
    int assistantAccess = -1;
    // The assistant chat's mode on this connection (issue #69): an assistant::Mode value, or -1
    // for the default, Ask. Only matters at Full access.
    int assistantMode = -1;
    // Other AI agents may read this connection through the MCP server (issue #98): off until
    // the user turns it on, and then never more than the assistant access above allows, capped
    // at Schema and data - an agent never changes anything.
    bool mcp = false;
    // The folder holding this instance's code in a git working copy (issue #17): it has one
    // folder per schema, and under each the object-type folders (see Code.h). It can be a repo
    // or a folder inside one, so one repo can hold several instances. Empty = no repository.
    // Since issue #23 it belongs to the instance: ProfileStore::Load fills it, with host, port,
    // service and file, from the InstanceProfile that instanceId names.
    std::wstring gitFolder;
    std::wstring instanceId;  // the InstanceProfile this connects to (issue #23)
    SshSettings ssh;          // the instance's, applied by ProfileStore::Load (issue #94)
    std::wstring Describe() const;  // "user@host:3306", "user@host/service" or the file name
    // Signs in without a password of the app's: SQL Server's Windows sign-in (no user, issue
    // #115), or Oracle's external login, user "/" or "/ as sysdba" (a wallet or the OS, issue #140).
    bool ExternalSignIn() const;
};

// A database instance (issue #23): one server, or one SQLite file, that any number of saved
// connections log in to. What is the same for every login lives here - where the server is
// and where its code is kept in git - so a second login to the same server needs neither
// typed again. A connection keeps what is its own: user, password, schema, environment.
struct InstanceProfile {
    std::wstring id;  // stable key in the profile store; empty for an unsaved instance
    std::wstring name;
    EngineKind engine = EngineKind::MySql;
    std::wstring host;
    int port = 3306;
    std::wstring service;  // Oracle: as ConnectionProfile::service
    std::wstring file;     // SQLite
    std::wstring gitFolder;
    SshSettings ssh;  // issue #94
    std::wstring Describe() const;  // "host:3307", "host/service" or the file name
};

struct DbError : std::runtime_error {
    DbError(const std::string& message, int code = 0, std::string state = {})
        : std::runtime_error(message), code(code), sqlState(std::move(state)) {}
    int code;
    std::string sqlState;
};

struct Column {
    std::string name;
    std::string type;  // as the engine reports it: "VARCHAR", "BIGINT", "TEXT"...
    bool numeric = false;
};

struct Cell {
    std::string text;
    bool null = false;
    // Issue #97: bytes, not text. The grid gets them as hex ("0x..." on MySQL and SQLite, bare
    // on Oracle), and only the start of a large value: truncated says so, size is the whole
    // value's length in bytes. A cursor in raw mode (SetRawBinary) gives the bytes themselves.
    bool binary = false;
    bool truncated = false;
    size_t size = 0;
};
using Row = std::vector<Cell>;

// A result set being read row by row. Rows are pulled, never buffered whole by the engine,
// so a SELECT over a large table can stop at the fetch limit without reading the rest.
class Cursor {
public:
    virtual ~Cursor() = default;
    virtual const std::vector<Column>& Columns() const = 0;
    virtual bool Fetch(Row& row) = 0;  // false at the end
    // Stop early. MySQL has to drain or kill the rest of a streamed result before the
    // connection can be used again; the engine knows how.
    virtual void Abandon() = 0;
    // Binary values as the bytes themselves rather than a hex preview (issue #97: the value
    // viewer fetches one whole value). Before the first Fetch.
    virtual void SetRawBinary(bool raw) { (void)raw; }
};

struct ExecResult {
    std::unique_ptr<Cursor> cursor;  // null when the statement returned no result set
    int64_t affectedRows = -1;       // -1: not applicable
    int warnings = 0;
    std::string info;                // engine's message, e.g. "Rows matched: 3  Changed: 2"
};

// A bind variable's value (issue #87; Variables.h finds them). Sent as a value, never pasted
// into the statement's text. A number or date is given as text, checked by the dialog
// (vars::CheckValue) and bound as that type, so ":n + 1" adds rather than concatenates.
struct BindValue {
    enum class Type { Text, Number, Date, Null };
    std::string name;  // what the driver binds by: Oracle without the colon, SQLite as written; empty: by position
    Type type = Type::Text;
    std::string text;  // UTF-8
};

// Oracle added Package, Sequence and Type, MySQL Event (issue #17); an engine that has no
// such object never reports it. Append only: the UI groups the object tree by these values.
enum class ObjectType {
    Table = 0, View = 1, Procedure = 2, Function = 3, Trigger = 4, Index = 5, Package = 6, Sequence = 7, Type = 8, Event = 9
};
constexpr int kObjectTypeCount = 10;
const wchar_t* ObjectTypeName(ObjectType type);         // "Table"
const wchar_t* ObjectTypePlural(ObjectType type);       // "Tables"

struct ObjectInfo {
    std::string schema, name;
    ObjectType type = ObjectType::Table;
    std::string detail;  // the table a trigger or index belongs to, a routine's return type...
};

// One part of a package or type, shown under it in the object tree (issue #22).
struct ObjectMember {
    enum class Kind { Specification, Body, Procedure, Function, Attribute, Method, Element };
    Kind kind = Kind::Procedure;
    std::string name;     // empty for Specification, Body and Element
    std::string detail;   // a routine's signature, an attribute's or element's data type
    bool invalid = false;  // Specification / Body: does not compile
};

// The object types that have members to list. Packages and types are Oracle's; an engine
// without them never reports such an object, so nothing else is ever expandable.
inline bool HasMembers(ObjectType type) { return type == ObjectType::Package || type == ObjectType::Type; }

struct ColumnInfo {
    std::string name, type, defaultValue, key, extra, comment;
    bool nullable = true;
    bool defaultIsNull = true;
};

struct IndexInfo {
    std::string name, columns, type;
    bool unique = false, primary = false;
};

// The schema browser's tabs (issue #34). Which of them an object gets depends on its type and
// on the engine - MySQL has no synonyms, SQLite no grants - so the list comes from
// DetailTabsFor, and a tab that does not apply is never shown rather than shown empty.
// Append only: the UI remembers the last tab per object type by these values.
enum class DetailTab {
    Columns, Data, Indexes, Constraints, Referential, Triggers, Partitions, Statistics, Grants, Synonyms,
    Uses, UsedBy, Auditing, Arguments, Attributes, Methods, Errors, Properties, Source, Body, Ddl
};
const wchar_t* DetailTabName(DetailTab tab);
std::vector<DetailTab> DetailTabsFor(EngineKind engine, ObjectType type);
// Text tabs (a script) rather than grids.
inline bool IsTextTab(DetailTab tab) { return tab == DetailTab::Source || tab == DetailTab::Body || tab == DetailTab::Ddl; }

// One way of answering a grid tab: a catalog query, and where in its rows an object is named,
// so a double-click on a row of Used by, Triggers or Synonyms opens that object.
struct DetailQuery {
    std::string sql;
    int schemaColumn = -1;  // -1: the browsed object's own schema
    int nameColumn = -1;    // -1: the rows name no object
    int typeColumn = -1;    // -1: every row is linkType
    ObjectType linkType = ObjectType::Table;
    // Monitor queries (issue #59): which cells identify a row's session, for Kill session.
    int sessionColumn = -1;  // Oracle SID, MySQL connection id
    int serialColumn = -1;   // Oracle SERIAL# (a SID is reused; the pair is not)
};

// A loaded tab: a grid (columns and rows) or, for text tabs, a script.
struct ObjectDetail {
    std::vector<Column> columns;
    std::vector<Row> rows;
    bool limited = false;  // stopped at the row limit (the Data tab)
    std::string text;
    std::string error;     // the server's answer when the tab could not be read (privileges...)
    int schemaColumn = -1, nameColumn = -1, typeColumn = -1;
    ObjectType linkType = ObjectType::Table;
    int sessionColumn = -1, serialColumn = -1;  // issue #59
};

// The Monitor pages (issue #48): who is connected, and who holds or waits for which lock.
// Server-wide views rather than an object's, but answered the same way - catalog queries,
// most capable first, into an ObjectDetail - so they reuse the schema browser's loader and grid.
// TopSql (issue #96): the statements that have cost the server most since they were cached.
enum class MonitorView { Sessions, Locks, TopSql };

// Issue #59: ending a session from the Monitor pages, or only its running statement.
enum class KillKind { Session, Statement };
// The statement that does it, or empty when the engine cannot or the identifiers are not
// plain numbers. They come from a grid cell, so only digits are let into the SQL.
// Oracle: ALTER SYSTEM KILL SESSION / CANCEL SQL 'sid,serial#'; MySQL: KILL CONNECTION / QUERY.
std::string KillStatement(EngineKind engine, const std::string& session, const std::string& serial, KillKind kind);
// The query that gives a connection its own session id, so it never kills itself.
std::string OwnSessionQuery(EngineKind engine);

// "PACKAGE BODY", "table", "VIEW"...: a catalog's type name as an ObjectType, for opening the
// object a detail row names. False for a kind the browser does not show (a synonym, a LOB).
bool ObjectTypeFromName(const std::string& name, ObjectType& type);

class Connection {
public:
    virtual ~Connection() = default;

    // Whatever this connection needs kept open while it is: the SSH tunnel it goes through
    // (issue #94), shared with the session's other connections to the same place.
    std::shared_ptr<void> keepAlive;

    virtual EngineKind Kind() const = 0;
    virtual std::string ServerVersion() const = 0;

    // Runs one statement and returns its first result. A MySQL CALL can produce several;
    // NextResult moves to the next one (false when there are no more).
    virtual ExecResult Execute(const std::string& sql) = 0;
    // The same with bind variables' values (issue #87), each engine binding them its own way.
    // No binds is the plain Execute. Not pure, so a test double need not take binds; this
    // default refuses them rather than run the statement without its values.
    virtual ExecResult Execute(const std::string& sql, const std::vector<BindValue>& binds) {
        if (binds.empty()) return Execute(sql);
        throw DbError("This connection does not take bind variables.");
    }
    virtual bool NextResult(ExecResult& out) = 0;
    // Thread-safe. Asks the running statement to stop; it then fails with a DbError.
    virtual void Cancel() = 0;

    // Output the server keeps for the session (issue #86): Oracle's DBMS_OUTPUT, turned on or
    // off, and the lines written since the last call (more = some were left in the buffer).
    // The other engines have nothing like it, so nothing is asked of them.
    virtual void SetServerOutput(bool on) { (void)on; }
    virtual std::vector<std::string> TakeServerOutput(bool& more) {
        more = false;
        return {};
    }

    virtual void SetAutocommit(bool on) = 0;
    virtual bool Autocommit() const = 0;
    virtual bool InTransaction() = 0;
    virtual void Commit() = 0;
    virtual void Rollback() = 0;

    virtual std::string CurrentSchema() = 0;
    virtual void UseSchema(const std::string& schema) = 0;

    // Issue #117: a server holding several databases, each with its own schemas - SQL Server.
    // The others have one catalog per connection (MySQL's databases are its schemas, Oracle's
    // PDBs are services), so they keep these defaults: no database to show or switch.
    virtual std::string CurrentDatabase() { return {}; }
    virtual std::vector<std::string> Databases() { return {}; }  // the ones this login can open
    virtual void UseDatabase(const std::string& database) { (void)database; }

    // Catalog, used by the object tree, the schema browser and the title-bar search.
    virtual std::vector<std::string> Schemas() = 0;
    virtual std::vector<ObjectInfo> Objects(const std::string& schema) = 0;
    virtual std::vector<ColumnInfo> TableColumns(const std::string& schema, const std::string& table) = 0;
    virtual std::vector<IndexInfo> TableIndexes(const std::string& schema, const std::string& table) = 0;
    virtual std::string Ddl(const ObjectInfo& object) = 0;
    // A code object's source as a script that recreates it (issue #17): what is written to the
    // object's file in the connection's git repository, and what that file is compared with.
    // body selects a package's or type's body rather than its specification. Empty when the
    // object does not exist; a table or index (not code) also gives empty.
    virtual std::string Source(const ObjectInfo& object, bool body) = 0;
    // A package's or type's parts (HasMembers), for the object tree. Not pure: only Oracle
    // has such objects, and the other engines would each need an empty override.
    virtual std::vector<ObjectMember> Members(const ObjectInfo& object) { (void)object; return {}; }
    // The catalog queries behind a grid tab of the schema browser (issue #34), most capable
    // first: the loader runs the first that succeeds, so a query needing a newer server or a
    // privilege can fall back to a plainer one. Empty when the engine cannot answer the tab.
    // Not pure, for the same reason as Members.
    virtual std::vector<DetailQuery> DetailQueries(const ObjectInfo& object, DetailTab tab) {
        (void)object;
        (void)tab;
        return {};
    }
    // The queries behind a Monitor page (issue #48), most capable first, as DetailQueries.
    // Empty when the engine has no such thing: SQLite is a file, with no server sessions and
    // no lock table to read. Not pure, for the same reason as Members.
    virtual std::vector<DetailQuery> MonitorQueries(MonitorView view) {
        (void)view;
        return {};
    }
    // Objects and columns whose name contains text (case-insensitive), across schemas.
    virtual std::vector<ObjectInfo> Search(const std::string& text, size_t limit) = 0;

    // The statement that shows the plan for sql: EXPLAIN / EXPLAIN QUERY PLAN.
    virtual std::string ExplainStatement(const std::string& sql) const = 0;
};

}  // namespace sqc
