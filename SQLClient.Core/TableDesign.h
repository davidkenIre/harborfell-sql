#pragma once

// The table designer's model and its DDL (issue #90): a table as the designer edits it -
// columns, primary key, indexes, foreign keys, checks - and the statements that create it, or
// that turn the table as it was loaded into the table as it is now.
//
// Each part remembers the name it was loaded under (original; empty: added in the designer),
// so a rename is a rename and not a drop and an add, and a part left alone produces nothing:
// what the designer cannot show exactly (a MySQL default it read back loosely, an Oracle
// constraint's options) is only ever restated when the user changed that part.
//
// SQLite alters little in place (add, rename and drop a column; indexes). Anything else - a
// type, NOT NULL, a default, the keys, a check - is a rebuild, shown as such, never hidden:
// SQLite's own recipe. Foreign keys off, then in one transaction the new table made under a
// name of its own, the rows copied, the old table dropped, the new one renamed, its indexes and
// triggers made again; commit, foreign keys on.
//
// Foreign keys must be off: the app's SQLite connection turns them on, and then DROP TABLE
// deletes the rows first - cascading into every table whose foreign key says ON DELETE CASCADE.
// Tried and rejected: renaming the old table aside with legacy_alter_table on, so the drop would
// be of a table nothing references, all inside the tab's transaction. With foreign keys on,
// SQLite rewrites other tables' REFERENCES on a rename whatever legacy_alter_table says, so the
// children followed the set-aside table and were cleared with it (the test
// SqliteTableDesignRebuildsSafely caught it). PRAGMA foreign_keys does nothing inside a
// transaction, so a rebuild needs none open (Script::outsideTransaction), and commits.

#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"

namespace sqc::design {

struct Column {
    std::string name, type;
    bool nullable = true;
    bool key = false;          // part of the primary key, in column order
    std::string defaultValue;  // SQL as written: 0, 'text', CURRENT_TIMESTAMP; empty: none
    std::string comment;       // not on SQLite
    std::string extra;         // as loaded (MySQL auto_increment, on update ...; Oracle IDENTITY)
    std::string original;      // the name it was loaded under; empty: new
};

struct Index {
    std::string name, columns;  // columns: "a, b DESC" - plain names are quoted, the rest as typed
    bool unique = false;
    // SQLite: an index a UNIQUE constraint made (sqlite_autoindex_*). It cannot be dropped as an
    // index; a change to it is a rebuild, which writes it back as UNIQUE (columns).
    bool constraint = false;
    std::string original;
};

struct ForeignKey {
    std::string name, columns, refTable, refColumns;  // refTable: table or schema.table
    std::string onDelete;                             // empty, CASCADE, SET NULL
    std::string original;
};

struct Check {
    std::string name, expression;
    std::string original;  // the name, or for an unnamed one its expression as loaded
    bool loaded = false;
};

struct Table {
    std::string schema, name, comment;
    std::vector<Column> columns;
    std::string keyName;  // the primary key constraint's name, when known
    std::vector<Index> indexes;
    std::vector<ForeignKey> foreignKeys;
    std::vector<Check> checks;
    // SQLite, for a rebuild: what it keeps that the designer does not show.
    std::vector<std::string> triggers;  // their CREATE TRIGGER statements
    std::string options;                // after the column list: WITHOUT ROWID, STRICT
    std::string unsupported;            // why this table cannot be rebuilt (AUTOINCREMENT...); empty: it can
};

struct Script {
    std::vector<std::string> statements;
    bool rebuild = false;   // SQLite: the table is rebuilt
    // It switches foreign keys off and commits: it must start with no transaction open, and if
    // it fails part way, roll back and switch foreign keys on again.
    bool outsideTransaction = false;
    std::string error;      // nothing to run, and why
    std::vector<std::string> notes;
};

Script Create(const Table& table, Dialect dialect);
Script Alter(const Table& before, const Table& after, Dialect dialect);

// One column as CREATE TABLE and ADD COLUMN write it.
std::string ColumnDefinition(const Column& column, Dialect dialect);
// A name as SQL: quoted; on Oracle a plain name is upper-cased first ("id" is ID), as it would
// be unquoted.
std::string Name(std::string_view name, Dialect dialect);
// "a, b DESC" as SQL: a name of one of table's columns as that column is written, other plain
// names quoted, anything else (an expression, a direction) as typed.
std::string NameList(std::string_view list, Dialect dialect, const Table* table = nullptr);
std::vector<std::string> SplitList(std::string_view list);  // at top-level commas, trimmed

// From the catalog. A default as the designer shows it: SQL, from what the catalog says.
std::string DefaultFromCatalog(const ColumnInfo& column, Dialect dialect);
Table FromCatalog(const ObjectInfo& object, const std::vector<ColumnInfo>& columns, const std::vector<IndexInfo>& indexes,
                  Dialect dialect);
// The catalog queries for what TableColumns and TableIndexes do not give. Each answers rows the
// matching Read... takes. Empty: none for this engine.
std::string ForeignKeysQuery(const std::string& schema, const std::string& table, Dialect dialect);
std::string ChecksQuery(const std::string& schema, const std::string& table, Dialect dialect);
// One row of one column, the table's comment: MySQL TABLE_COMMENT, Oracle ALL_TAB_COMMENTS,
// SQL Server MS_Description (issue #127). No row or NULL: none.
std::string TableCommentQuery(const std::string& schema, const std::string& table, Dialect dialect);
void ReadTableComment(Table& table, const std::vector<Row>& rows);
// SQLite: the table's CREATE and its triggers' CREATEs - rows of (type, sql).
std::string SqliteExtrasQuery(const std::string& schema, const std::string& table);
void ReadForeignKeys(Table& table, const std::vector<Row>& rows, Dialect dialect);
void ReadChecks(Table& table, const std::vector<Row>& rows, Dialect dialect);
void ReadSqliteExtras(Table& table, const std::vector<Row>& rows);

// SQLite: the CHECK clauses of a CREATE TABLE (column and table ones alike), and what in it a
// rebuild from the design would lose (empty: nothing).
std::vector<Check> SqliteChecks(std::string_view createSql);
std::string SqliteUnsupported(std::string_view createSql);
std::string SqliteOptions(std::string_view createSql);

}  // namespace sqc::design
