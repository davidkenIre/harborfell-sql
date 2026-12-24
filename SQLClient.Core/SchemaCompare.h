#pragma once

// Schema compare (issue #95): the tables of two schemas - on two connections, or two schemas
// of one - side by side, and the script that would bring the target in line with the source.
//
// It is built on the table designer's model (TableDesign.h, issue #90): each source table is
// re-expressed as a change to the target's table of the same name - its parts given the names
// the target knows them by - and Alter() writes that change. So the script is exactly what the
// designer would run for the same edit, with the same per-engine care (Oracle's MODIFY of only
// what changed, SQLite's rebuild).
//
// Parts are matched by what they are before what they are called: an index on the same columns
// is the same index whatever each server named it (SYS_C0012345 on one, PK_ORDERS on the other),
// a foreign key on the same columns to the same table the same key, a check with the same
// condition the same check. Otherwise every system-named constraint would show as a difference.
//
// The script is never run here: it goes to an editor tab, to read, change and run there.

#include <map>
#include <string>
#include <vector>

#include "TableDesign.h"

namespace sqc::compare {

enum class Status { Same, Differs, OnlySource, OnlyTarget };

struct Entry {
    std::string name;  // the table's
    Status status = Status::Same;
    std::vector<std::string> differences;  // in words: "column QTY: NUMBER(10) in source, NUMBER in target"
    std::vector<std::string> statements;   // to bring the target in line (OnlyTarget: none - never a drop)
    std::string dropSql;                   // OnlyTarget: the DROP the script shows commented out
    bool rebuild = false;                  // SQLite rebuilds the table for it
    std::string error;                     // a change Alter cannot write, and why
    std::string sourceDdl, targetDdl;      // both written by the same generator, so they diff line by line
};

// source and target: the tables of each schema. The statements name targetSchema.
std::vector<Entry> Compare(const std::vector<design::Table>& source, const std::vector<design::Table>& target,
                           const std::string& targetSchema, Dialect dialect);
// The source table as a change to the target table (its schema, names and SQLite extras).
design::Table Mapped(const design::Table& source, const design::Table& target, Dialect dialect);
// The whole script, for an editor tab: a header saying what it is, then each table's part.
std::string Script(const std::vector<Entry>& entries, const std::string& sourceLabel, const std::string& targetLabel, Dialect dialect);
// --- Against the git folder (issue #111) ----------------------------------------------------
//
// A table's file in the git folder (Code.h's TablePath): the CREATE TABLE the designer writes,
// unqualified, so a file committed from one schema compares with another of a different name
// (a developer's copy, a test server). Written with LF; the export turns that into CRLF.
std::string TableFile(design::Table table, Dialect dialect);
// The schema's tables (the source) against the files the git folder has for that schema (the
// target), by table name: each file's text as read, CRLF or not. Only words and the two texts
// come back - no statements, because nothing is parsed out of a file. Same means the same text
// as TableFile would write now, line ends, a BOM and trailing blanks aside.
std::vector<Entry> CompareWithFiles(const std::vector<design::Table>& tables, const std::map<std::string, std::string>& files,
                                    Dialect dialect);

// A type as a comparison sees it: case, spacing, and MySQL 8's dropped integer display widths
// (int(11) is int) do not count.
std::string NormaliseType(const std::string& type, Dialect dialect);

// Line by line, for the side-by-side view: each pair is a source line and a target line, either
// side -1 where the other has a line it lacks.
std::vector<std::pair<int, int>> DiffLines(const std::vector<std::string>& a, const std::vector<std::string>& b);

}  // namespace sqc::compare
