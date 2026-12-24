#pragma once

// Database code kept in a git repository (issue #17). Pure logic, so the tests drive all of
// it without a server, a repo or a window: where an object's file lives, which extensions
// count as code, whether a file and the database say the same thing, and the statements that
// make the database match a file.
//
// Layout under a connection's git folder (the "instance root"):
//
//     <SCHEMA>\view\<NAME>.<ext>              <SCHEMA>\package\spec\<NAME>.<ext>
//     <SCHEMA>\procedure\<NAME>.<ext>         <SCHEMA>\package\body\<NAME>.<ext>
//     <SCHEMA>\function\<NAME>.<ext>          <SCHEMA>\type\spec\<NAME>.<ext>
//     <SCHEMA>\trigger\<NAME>.<ext>           <SCHEMA>\type\body\<NAME>.<ext>
//     <SCHEMA>\event\<NAME>.<ext>
//
// The schema level is there because one instance holds many schemas and two of them can each
// have a procedure of the same name. Tables and materialized views are deliberately not code:
// they hold data, and making one match a file means ALTERs or a rebuild, not a replace.
//
// Tables do have files since issue #111, but not as code: <SCHEMA>\table\<NAME>.sql holds the
// CREATE TABLE the table designer would write (sqc::compare::TableFile), so schema compare can
// set a schema against what is committed. ParsePath still says "not code" for them, so no code
// tab, deploy or sync ever runs one; TablePath and ParseTablePath are their own layout.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"
#include "Sql.h"

namespace sqc::code {

// Append only: Settings stores extension lists by these names (KindKey), not their values,
// but the UI walks them in this order.
enum class Kind { View = 0, Procedure, Function, Trigger, PackageSpec, PackageBody, TypeSpec, TypeBody, Event };
constexpr int kKindCount = 9;
// Beside the schema folders, the change-request scripts (issue #71): never a schema.
inline constexpr wchar_t kScriptsFolder[] = L"_Scripts";

const wchar_t* KindName(Kind kind);    // "Package body"
const wchar_t* KindFolder(Kind kind);  // L"package\\body"
const wchar_t* KindKey(Kind kind);     // "PackageBody": a stable name for settings
bool EngineHas(EngineKind engine, Kind kind);
std::optional<Kind> KindOf(ObjectType type, bool body);  // nullopt: not a code object
ObjectType ObjectTypeOf(Kind kind);
bool IsBody(Kind kind);
bool HasBody(ObjectType type);  // packages and types have a specification and a body
bool IsCode(ObjectType type);

// Extensions without the dot, lower case, in order: the first names a new file, and any of
// them is recognised when reading. Several kinds may share one ("sql"): the folder tells them
// apart.
using ExtensionList = std::vector<std::wstring>;
struct Extensions {
    ExtensionList lists[kKindCount];
    const ExtensionList& operator[](Kind k) const { return lists[static_cast<int>(k)]; }
    ExtensionList& operator[](Kind k) { return lists[static_cast<int>(k)]; }
};
Extensions DefaultExtensions(EngineKind engine);
// "trg, .SQL; prc" -> {trg, sql, prc}. Dots, spaces, duplicates and anything that cannot be
// part of a file extension are dropped.
ExtensionList ParseExtensions(std::wstring_view text);
std::wstring FormatExtensions(const ExtensionList& list);  // "trg, sql"

// Object names may hold characters a Windows file name cannot (Oracle's quoted names can hold
// almost anything): those, and '%', become %XX / %uXXXX, so every name maps to one file and back.
std::wstring EncodeFileName(std::wstring_view name);
std::wstring DecodeFileName(std::wstring_view file);

// Relative to the instance root, with backslashes.
std::wstring RelativePath(std::wstring_view schema, Kind kind, std::wstring_view name, std::wstring_view extension);
// Every path the object's file may have, in the order the extensions are listed.
std::vector<std::wstring> CandidatePaths(std::wstring_view schema, Kind kind, std::wstring_view name, const ExtensionList& list);

struct PathInfo {
    std::wstring schema, name;
    Kind kind = Kind::View;
};
// The object a file under the instance root holds, or nullopt when the path is not in the
// layout (wrong folder, an extension not listed for that kind, a kind the engine lacks).
std::optional<PathInfo> ParsePath(std::wstring_view relative, EngineKind engine, const Extensions& extensions);

// A table's file (issue #111): relative to the instance root, always .sql. Not a Kind, so not in
// the Settings extension lists: nothing is deployed from it, and one extension keeps "is this
// table in git" a single lookup.
inline constexpr wchar_t kTableFolder[] = L"table";
std::wstring TablePath(std::wstring_view schema, std::wstring_view name);
struct TablePathInfo {
    std::wstring schema, name;
};
std::optional<TablePathInfo> ParseTablePath(std::wstring_view relative);

// The CREATE statement's header: "CREATE [OR REPLACE] [EDITIONABLE] [DEFINER=...] VIEW s.v".
struct Header {
    bool found = false;
    uint32_t createEnd = 0;                    // just after the CREATE keyword
    uint32_t definerBegin = 0, definerEnd = 0;  // MySQL's DEFINER = ... clause, if any (equal if none)
    uint32_t nameBegin = 0, nameEnd = 0;        // the (possibly qualified) object name
    bool orReplace = false;
    bool qualified = false;
    std::wstring kind;  // upper case: "PROCEDURE", "PACKAGE BODY", ...
    std::wstring name;  // the last part of the name, unquoted
    std::wstring schema;  // the part before it when qualified, unquoted (issue #124)
};
Header ParseHeader(std::wstring_view statement, Dialect dialect);

// The form two scripts are compared in. The database never returns a file's exact text: it
// rebuilds the header (Oracle keeps neither CREATE OR REPLACE nor EDITIONABLE as typed, MySQL
// inserts DEFINER=, SQLite normalises the keywords), drops anything before CREATE, and has no
// opinion about line endings or trailing blanks. So the canonical form is the object's kind
// and unqualified upper-case name, then its text from just after the name - after the AS for
// a view, whose column list Oracle rewrites - with line endings and trailing whitespace
// normalised and the terminator ("/", ";", a DELIMITER) gone. Everything that is actually
// code, comments and indentation included, still counts.
std::wstring Normalize(std::wstring_view script, Dialect dialect);
bool SameCode(std::wstring_view a, std::wstring_view b, Dialect dialect);

// A line diff of before -> after, as the Compare view shows it: hunks with three lines of
// context, "- " for lines only in before, "+ " for lines only in after. Empty when the same.
std::wstring LineDiff(std::wstring_view before, std::wstring_view after, std::wstring_view beforeLabel,
                      std::wstring_view afterLabel);

// What runs to make the database match a file. The file's statements, except that the one
// creating the object is made to replace it, and is qualified with its schema folder so it
// lands there whatever the session's default schema is:
//   Oracle         CREATE gains OR REPLACE if it lacks it
//   MySQL views    the same
//   MySQL others   DROP ... IF EXISTS first (MySQL has no CREATE OR REPLACE PROCEDURE)
//   SQLite         DROP ... IF EXISTS first (no OR REPLACE at all)
// Anything else in the file (grants, comments on columns) runs as written.
std::vector<std::wstring> DeployStatements(std::wstring_view script, Dialect dialect, std::wstring_view schema, Kind kind);

// MySQL's DEFINER = user@host clause removed, so a script read from one server deploys on
// another (and without the SUPER / SET_USER_ID privilege a foreign definer needs).
std::wstring StripDefiner(std::wstring_view statement);

// A name as it is written in a script: bare when the dialect allows it, quoted otherwise.
std::wstring Identifier(std::wstring_view name, Dialect dialect);

// --- Comparing an export with the branch (issue #28) ---------------------------------------
//
// The Database export page exports into a temporary folder and compares that with the files
// committed on the current branch. Both sides are maps from a path relative to the instance
// root to the file's bytes (UTF-8).
//
// Paths match without regard to case: Windows' file system doesn't care, and the export names
// a file after the object (DO_IT.prc) while the repository may hold do_it.prc - the same file
// on this machine. The difference then carries the branch's spelling, so copying writes over
// the file that is there rather than beside it.
//
// Two files are the same when their text is, ignoring line endings, a BOM, trailing blanks
// on each line and blank lines at the end (git's autocrlf alone would otherwise make every
// file differ) - or when SameCode says so, which is what a code tab goes by: a hand-written
// "create or replace procedure" that the database hands back as "CREATE OR REPLACE
// EDITIONABLE PROCEDURE" is not a difference anybody wants copied over.
struct ExportDifference {
    enum class State { New, Changed, NotInDatabase } state = State::New;
    std::wstring path;  // relative to the instance root: the branch's spelling where it has the file
    std::string exported, committed;  // the two texts (one empty for New / NotInDatabase)
};
using FileTexts = std::map<std::wstring, std::string>;
bool SameFileText(std::string_view a, std::string_view b);
// Sorted by path. *same, if given, receives how many files matched.
std::vector<ExportDifference> CompareExport(const FileTexts& exported, const FileTexts& committed, Dialect dialect,
                                            size_t* same = nullptr);

}  // namespace sqc::code
