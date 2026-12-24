#pragma once

// Schema browser actions (issue #41): the commands offered on an object - in the schema
// browser's list, the editor's object tree, a detail tab's rows and the object panel's Actions
// dropdown - and the SQL each one runs.
//
// Pure logic, so the tests cover every engine without a server. The UI shows an action's SQL
// before it runs (Run, Open in editor, Cancel), runs it on the session's query connection like
// the editor does, and refreshes what it changed; none of that is here.
//
// An action that doesn't apply to the engine or the object is simply not in the list, rather
// than offered and failing: no "drop index" on MySQL without the index's table, for one.
//
// The framework's first action is Drop, for every object type and engine. The issues that build
// on this one (#42 triggers, #43 tables, #44 constraints and indexes, #45 code, #46 grants and
// synonyms, #47 schema-level commands) add theirs to ActionsFor.

#include <string>
#include <vector>

#include "Engine.h"

namespace sqc::actions {

// The one value some actions need before their SQL can be shown (issue #45: a sequence's
// restart value; #43/#44: a new name). The UI asks for it, then WithInput writes it into the
// statements in place of {input}.
// Text (#43: a comment) becomes a string literal, quotes doubled.
// Grantee (#46): an Oracle user or role (PUBLIC included), or a MySQL account user@host.
enum class InputKind { None, Name, Integer, Text, Grantee };

struct Action {
    std::string id;               // stable, for tests and logs: "drop"
    std::wstring label;           // the menu's text: "Drop…"
    std::wstring title;           // the confirmation's title: "Drop table ACME.ORDERS?"
    std::wstring effect;          // what it does, in plain words, above the SQL
    std::wstring button;          // the confirmation's Run button: "Drop table"
    std::vector<std::wstring> statements;  // run in order; stop at the first error
    bool destructive = false;     // red button, and the menu lists it last after a separator
    bool removesObject = false;   // the object is gone afterwards: the browser stops showing it
    InputKind input = InputKind::None;
    std::wstring inputPrompt;     // the question, when input is set
    std::wstring inputInitial;    // what the box starts with
    // Issue #45: the confirmation lists what depends on the object (its Used by tab), so a drop
    // or a change shows what it will break before it runs.
    bool listsUsedBy = false;
    // Issue #43: statements whose answer is the point (CHECK TABLE, a row count, OPTIMIZE's report)
    // run in a new editor tab, where the result is shown, instead of as a silent action.
    bool resultInEditor = false;
    // ...and the read-only ones of those (a count, CHECK TABLE) skip the confirmation: there is
    // nothing to confirm, and the SQL is in the tab for anyone who wants to see it.
    bool readOnly = false;
    // Issue #47: a query opened in a new editor tab once the action has run without error -
    // what is still invalid after a recompile.
    std::wstring followUp;
};

// Issue #44: a constraint, as a Constraints or Referential tab row names it. Not an object the
// browser lists, so it has its own actions.
enum class ConstraintKind { PrimaryKey, Unique, ForeignKey, Check, Other };
struct ConstraintInfo {
    std::string schema, table, name;  // the table it is on
    ConstraintKind kind = ConstraintKind::Other;
};
// "Primary key", "PRIMARY KEY", "Foreign key"... as the tabs write them.
ConstraintKind ConstraintKindFromName(const std::string& type);
std::vector<Action> ActionsForConstraint(EngineKind engine, const ConstraintInfo& constraint);

// Issue #46: a Grants tab row - who has which privilege on the object - and Revoke for one or
// several of them. scope is the row's Column (Oracle: a column grant) or On (MySQL: "whole
// schema" or "routine").
struct GrantInfo {
    ObjectInfo object;
    std::string grantee, privilege, scope;
};
std::vector<Action> ActionsForGrants(EngineKind engine, const std::vector<GrantInfo>& grants);

// A Synonyms tab row (Oracle): its owner (PUBLIC for a public one) and name.
struct SynonymInfo {
    std::string schema, name;
};
std::vector<Action> ActionsForSynonym(EngineKind engine, const SynonymInfo& synonym);

// Issue #47: commands on a whole schema - recompile what is invalid, statistics, find what is
// invalid, disabled or unusable.
std::vector<Action> ActionsForSchema(EngineKind engine, const std::string& schema);

// Issue #47: the schema's DDL as one script (Oracle). The query gives one row per statement -
// rank, type, name, DDL - in the order they can run: types, sequences, tables, indexes, foreign
// keys, views, code, bodies, triggers. AssembleSchemaScript joins the rows into the script.
std::string SchemaDdlQuery(const std::string& schema);
std::wstring AssembleSchemaScript(const std::string& schema, const std::vector<std::vector<std::string>>& rows);

// Issue #43: Generate UPDATE / DELETE / MERGE for a table, from its columns: the key columns
// (key == "PRI") in the WHERE or ON, the rest in the SET, values as ? placeholders. Without a
// key every column goes in the WHERE, which is what the statement would have to say anyway.
enum class Generate { Update, Delete, Merge };
std::wstring GenerateStatement(Generate kind, const std::wstring& qualifiedName, const std::vector<ColumnInfo>& columns,
                               Dialect dialect);

// What can be done to this object on this engine, in menu order.
std::vector<Action> ActionsFor(EngineKind engine, const ObjectInfo& object);

// Issue #42: the actions for several objects at once (rows selected in a Triggers tab): those
// every one of them has, their statements run one after another. Empty when the objects are not
// all of one type, so "Disable 3 triggers" never also drops an index.
std::vector<Action> ActionsForMany(EngineKind engine, const std::vector<ObjectInfo>& objects);

// Writes the user's answer into an action that asks for one. False, with a reason in error,
// when it isn't usable: a name with characters the dialect can't take unquoted and no quotes,
// a number that isn't one. An Oracle name typed plainly is upper-cased and left unquoted, as
// the catalog would store it; typed in double quotes, it is kept as typed.
bool WithInput(Action& action, const std::wstring& value, Dialect dialect, std::wstring& error);

// schema.name, quoted for the dialect; SQLite's "main" is left implied.
std::wstring QualifiedName(const ObjectInfo& object, Dialect dialect);

}  // namespace sqc::actions
