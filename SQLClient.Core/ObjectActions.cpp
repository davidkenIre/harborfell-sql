#include "ObjectActions.h"

#include <algorithm>
#include <cwctype>

#include "Sql.h"
#include "Text.h"

namespace sqc::actions {

namespace {

// "Package body" -> "package body", for running text. Type names are ASCII.
std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z') c += 32;
    return s;
}

// The keyword DROP takes for the type.
const wchar_t* DropKeyword(ObjectType type) {
    switch (type) {
        case ObjectType::Table: return L"TABLE";
        case ObjectType::View: return L"VIEW";
        case ObjectType::Procedure: return L"PROCEDURE";
        case ObjectType::Function: return L"FUNCTION";
        case ObjectType::Trigger: return L"TRIGGER";
        case ObjectType::Index: return L"INDEX";
        case ObjectType::Package: return L"PACKAGE";
        case ObjectType::Sequence: return L"SEQUENCE";
        case ObjectType::Type: return L"TYPE";
        case ObjectType::Event: return L"EVENT";
    }
    return L"";
}

// What dropping it does, in the words a careful colleague would use. Said before the SQL,
// because "DROP TABLE x" is easy to read past and "every row in it" is not.
std::wstring DropEffect(EngineKind engine, const ObjectInfo& o, const std::wstring& name) {
    const std::wstring on = o.detail.empty() ? std::wstring() : L" on " + Widen(o.detail);
    switch (o.type) {
        case ObjectType::Table:
            return L"Removes the table " + name + L" and every row in it, with its indexes, triggers and grants. " +
                   (engine == EngineKind::Oracle
                        ? L"Oracle keeps it in the recycle bin, so FLASHBACK TABLE can bring it back until the bin is "
                          L"purged."
                        : L"This can't be undone.");
        case ObjectType::View:
            return L"Removes the view " + name + L". The tables it reads are not touched; anything that queries the view "
                   L"stops working.";
        case ObjectType::Procedure:
        case ObjectType::Function:
            return L"Removes the " + Lower(ObjectTypeName(o.type)) + L" " + name + L". Anything that calls it stops working.";
        case ObjectType::Package:
            return L"Removes the package " + name + L", specification and body. Anything that calls it stops working.";
        case ObjectType::Type:
            return L"Removes the type " + name + L". The database refuses while a table or another type still uses it.";
        case ObjectType::Trigger:
            return L"Removes the trigger " + name + on + L". The table and its rows are not touched.";
        case ObjectType::Index:
            return L"Removes the index " + name + on + L". The data is not touched, but queries that used the index may "
                   L"get slower.";
        case ObjectType::Sequence:
            return L"Removes the sequence " + name + L". Anything that takes numbers from it stops working.";
        case ObjectType::Event:
            return L"Removes the scheduled event " + name + L". It won't run again.";
    }
    return L"Removes " + name + L".";
}

// A string literal for the dialect: every engine here doubles a single quote.
std::wstring Literal(const std::wstring& s) {
    std::wstring out = L"'";
    for (wchar_t c : s) {
        out += c;
        if (c == L'\'') out += c;
    }
    return out + L"'";
}

// Oracle: rebuild the table's indexes a MOVE (or a direct load) left unusable. A block, so the
// list is read when it runs rather than when the menu opened.
std::wstring RebuildUnusableBlock(const std::wstring& owner, const std::wstring& table) {
    return L"BEGIN\n  FOR i IN (SELECT owner, index_name FROM all_indexes WHERE table_owner = " + Literal(owner) +
           L" AND table_name = " + Literal(table) +
           L" AND status = 'UNUSABLE') LOOP\n    EXECUTE IMMEDIATE 'ALTER INDEX \"' || i.owner || '\".\"' || i.index_name || "
           L"'\" REBUILD';\n  END LOOP;\nEND;";
}

// Oracle: switch off (or on) every foreign key in any table that points at this one - the usual
// step around a bulk load or a TRUNCATE, which refuses while one is enabled.
std::wstring ReferencingKeysBlock(const std::wstring& owner, const std::wstring& table, bool enable) {
    return L"BEGIN\n  FOR c IN (SELECT f.owner, f.table_name, f.constraint_name FROM all_constraints f"
           L" JOIN all_constraints k ON k.owner = f.r_owner AND k.constraint_name = f.r_constraint_name"
           L" WHERE k.owner = " + Literal(owner) + L" AND k.table_name = " + Literal(table) +
           L" AND f.constraint_type = 'R' AND f.status = '" + (enable ? L"DISABLED" : L"ENABLED") +
           L"') LOOP\n    EXECUTE IMMEDIATE 'ALTER TABLE \"' || c.owner || '\".\"' || c.table_name || '\" " +
           (enable ? L"ENABLE" : L"DISABLE") + L" CONSTRAINT \"' || c.constraint_name || '\"';\n  END LOOP;\nEND;";
}

}  // namespace

std::wstring QualifiedName(const ObjectInfo& o, Dialect dialect) {
    if (dialect == Dialect::Sqlite && (o.schema.empty() || o.schema == "main")) return QuoteIdentifier(Widen(o.name), dialect);
    return QuoteIdentifier(Widen(o.schema), dialect) + L"." + QuoteIdentifier(Widen(o.name), dialect);
}

std::vector<Action> ActionsFor(EngineKind engine, const ObjectInfo& object) {
    std::vector<Action> out;
    if (object.name.empty()) return out;
    const Dialect dialect = DialectOf(engine);
    const std::wstring name = QualifiedName(object, dialect);
    const std::wstring type = Lower(ObjectTypeName(object.type));

    // Drop (issue #41), for every type the engine has.
    {
        Action a;
        a.id = "drop";
        a.label = L"Drop\u2026";
        a.title = L"Drop " + type + L" " + name + L"?";
        a.button = L"Drop " + type;
        a.destructive = true;
        a.removesObject = true;
        a.effect = DropEffect(engine, object, name);
        std::wstring sql = std::wstring(L"DROP ") + DropKeyword(object.type) + L" " + name;
        bool offered = true;
        if (object.type == ObjectType::Index && (engine == EngineKind::MySql || engine == EngineKind::SqlServer)) {
            // MySQL and SQL Server (issue #115) name an index within its table, so it can't be
            // dropped without knowing which.
            offered = !object.detail.empty();
            ObjectInfo table{object.schema, object.detail, ObjectType::Table, {}};
            sql = L"DROP INDEX " + QuoteIdentifier(Widen(object.name), dialect) + L" ON " + QualifiedName(table, dialect);
        }
        if (object.type == ObjectType::Event && engine != EngineKind::MySql) offered = false;
        if ((object.type == ObjectType::Package || object.type == ObjectType::Type) && engine != EngineKind::Oracle) offered = false;
        if (engine == EngineKind::Sqlite && object.type != ObjectType::Table && object.type != ObjectType::View &&
            object.type != ObjectType::Trigger && object.type != ObjectType::Index)
            offered = false;
        a.statements = {sql};
        if (offered) out.push_back(std::move(a));
    }

    // Compile with debug (issue #49): Oracle code, so the debugger can stop in it and read its
    // variables. A package or type compiles specification and body together. Not destructive,
    // but it does recompile: code that no longer compiles is left invalid, so the SQL is shown
    // first like every action.
    if (engine == EngineKind::Oracle &&
        (object.type == ObjectType::Procedure || object.type == ObjectType::Function || object.type == ObjectType::Trigger ||
         object.type == ObjectType::Package || object.type == ObjectType::Type)) {
        Action a;
        a.id = "compile-debug";
        a.label = L"Compile with debug\u2026";
        a.title = L"Compile " + type + L" " + name + L" with debug information?";
        a.button = L"Compile";
        a.effect = L"Recompiles the " + type + L" " + name +
                   L" with the debug information the PL/SQL debugger needs to stop on its lines and show its variables. "
                   L"It runs a little slower until it is compiled again without it. Anything that calls it is recompiled "
                   L"the next time it runs.";
        a.statements = {std::wstring(L"ALTER ") + DropKeyword(object.type) + L" " + name + L" COMPILE DEBUG"};
        out.push_back(std::move(a));
    }

    using T = ObjectType;
    auto add = [&](const char* id, std::wstring label, std::wstring title, std::wstring button, std::wstring effect,
                   std::vector<std::wstring> statements) -> Action& {
        Action a;
        a.id = id;
        a.label = std::move(label);
        a.title = std::move(title);
        a.button = std::move(button);
        a.effect = std::move(effect);
        a.statements = std::move(statements);
        out.push_back(std::move(a));
        return out.back();
    };

    // Compile (issue #45): Oracle code and views, so an object left invalid by a change to what it
    // uses can be made valid again without opening it. A package or type has three: both parts
    // (what COMPILE does), the specification alone - which invalidates the body and every caller -
    // and the body alone, which is the one usually wanted after editing the body. Errors come back
    // in the failure message (ORA-24344 with the lines) and in the Errors tab, which reloads.
    if (engine == EngineKind::Oracle && (object.type == T::Procedure || object.type == T::Function ||
                                         object.type == T::Trigger || object.type == T::View ||
                                         object.type == T::Package || object.type == T::Type)) {
        const std::wstring alter = std::wstring(L"ALTER ") + DropKeyword(object.type) + L" " + name;
        const std::wstring callers = L" Anything that uses it is recompiled the next time it runs.";
        if (HasMembers(object.type)) {
            add("compile", L"Compile", L"Compile " + type + L" " + name + L"?", L"Compile",
                L"Recompiles the specification and body of " + name + L"." + callers, {alter + L" COMPILE"});
            add("compile-spec", L"Compile specification", L"Compile the specification of " + name + L"?", L"Compile",
                L"Recompiles only the specification of " + name +
                    L". That invalidates the body and everything that uses it, until each is recompiled.",
                {alter + L" COMPILE SPECIFICATION"});
            add("compile-body", L"Compile body", L"Compile the body of " + name + L"?", L"Compile",
                L"Recompiles only the body of " + name + L". The specification, and so its callers, are left alone.",
                {alter + L" COMPILE BODY"});
        } else {
            add("compile", L"Compile", L"Compile " + type + L" " + name + L"?", L"Compile",
                L"Recompiles the " + type + L" " + name + L"." + callers, {alter + L" COMPILE"});
        }
    }

    // Triggers (issue #42). Oracle can switch one off without losing it; MySQL and SQLite can't,
    // so there it is only Drop - the trigger's code stays a right-click away with Open code, for
    // recreating it.
    if (engine == EngineKind::Oracle && object.type == T::Trigger) {
        const std::wstring on = object.detail.empty() ? std::wstring() : L" on " + Widen(object.detail);
        add("enable", L"Enable", L"Enable trigger " + name + L"?", L"Enable",
            L"Turns the trigger " + name + on + L" back on: it fires again for the statements it is written for. Rows "
            L"changed while it was off are not revisited.",
            {L"ALTER TRIGGER " + name + L" ENABLE"});
        Action& d = add("disable", L"Disable", L"Disable trigger " + name + L"?", L"Disable",
                        L"Turns the trigger " + name + on + L" off without dropping it. Until it is enabled again, "
                        L"whatever it checks or keeps up to date is not done, for every session.",
                        {L"ALTER TRIGGER " + name + L" DISABLE"});
        d.destructive = true;
    }
    if (engine == EngineKind::Oracle && object.type == T::Table) {
        add("enable-triggers", L"Enable all triggers", L"Enable all triggers on " + name + L"?", L"Enable",
            L"Turns every trigger on the table " + name + L" on.", {L"ALTER TABLE " + name + L" ENABLE ALL TRIGGERS"});
        Action& d = add("disable-triggers", L"Disable all triggers", L"Disable all triggers on " + name + L"?",
                        L"Disable", L"Turns every trigger on the table " + name +
                                        L" off, for every session, until they are enabled again: what they check or "
                                        L"keep up to date is not done. Usual around a bulk load.",
                        {L"ALTER TABLE " + name + L" DISABLE ALL TRIGGERS"});
        d.destructive = true;
    }

    // Sequences (issue #45): Oracle, and MariaDB's (10.3 and later; MySQL has none, so it never
    // lists one). Oracle's RESTART is 18c and later; an older server says so in its error,
    // which is clearer than the increment-and-back trick done behind the user's back.
    if (object.type == T::Sequence &&
        (engine == EngineKind::Oracle || engine == EngineKind::MySql || engine == EngineKind::SqlServer)) {
        const bool oracle = engine == EngineKind::Oracle;
        Action& r = add("restart", L"Restart at\u2026", L"Restart sequence " + name + L"?", L"Restart",
                        L"The next number " + name +
                            L" gives is the one entered. Numbers already handed out are not changed; restarting below "
                            L"them makes duplicates in anything keyed on it.",
                        {L"ALTER SEQUENCE " + name + (oracle ? L" RESTART START WITH {input}" : L" RESTART WITH {input}")});
        r.destructive = true;
        r.input = InputKind::Integer;
        r.inputPrompt = L"The number " + name + L" should give next.";
        r.inputInitial = L"1";
        Action& i = add("increment", L"Change increment\u2026", L"Change the increment of " + name + L"?", L"Change",
                        L"Each number " + name + L" gives is this much after the last one. Negative counts down.",
                        {L"ALTER SEQUENCE " + name + L" INCREMENT BY {input}"});
        i.input = InputKind::Integer;
        i.inputPrompt = L"How much each number should step by.";
        i.inputInitial = L"1";
        Action& c = add("cache", L"Change cache\u2026", L"Change the cache of " + name + L"?", L"Change",
                        L"How many numbers the server hands out from memory before it writes the sequence again. A "
                        L"bigger cache is faster under load; numbers in the cache are skipped after a restart of the "
                        L"server. 0 turns it off.",
                        {L"ALTER SEQUENCE " + name + L" CACHE {input}"});
        c.input = InputKind::Integer;
        c.inputPrompt = L"Numbers to keep in memory (0 for none).";
        c.inputInitial = L"20";
    }

    const bool oracle = engine == EngineKind::Oracle, mysql = engine == EngineKind::MySql,
               sqlite = engine == EngineKind::Sqlite, mssql = engine == EngineKind::SqlServer;
    // SQL Server renames through sp_rename, whose new name is a plain string - brackets in it
    // would become part of the name - so its rename actions take text (issue #115).
    auto spRename = [&](const std::wstring& what, const char* kind) {
        return L"EXEC sp_rename " + std::wstring(L"N") + Literal(what) + L", N{input}" +
               (kind ? L", " + Literal(Widen(kind)) : std::wstring());
    };
    const std::wstring S = Widen(object.schema), N = Widen(object.name);
    const std::wstring schemaPrefix =
        sqlite && (object.schema.empty() || object.schema == "main") ? std::wstring() : QuoteIdentifier(S, dialect) + L".";

    // Tables (issue #43). The read-only helpers first, then statistics and maintenance, then the
    // changes; destructive ones go after the menu's separator wherever they are added.
    if (object.type == T::Table) {
        Action& count = add("count", L"Count rows", L"Count the rows of " + name + L"?", L"Count",
                            L"Counts every row. On a big table that reads all of it.",
                            {L"SELECT COUNT(*) AS " + QuoteIdentifier(L"Rows", dialect) + L" FROM " + name});
        count.resultInEditor = count.readOnly = true;
        if (mysql) {
            Action& a = add("check", L"Check table", L"Check " + name + L"?", L"Check",
                            L"Reads the table for errors and reports what it found.", {L"CHECK TABLE " + name});
            a.resultInEditor = a.readOnly = true;
        }
        if (oracle) {
            add("stats", L"Gather statistics", L"Gather statistics on " + name + L"?", L"Gather",
                L"Has the optimizer re-read the table and its indexes - row counts, how values spread - so it "
                L"plans queries on them from today's data. Plans can change afterwards, usually for the better.",
                {L"BEGIN\n  DBMS_STATS.GATHER_TABLE_STATS(ownname => " + Literal(S) + L", tabname => " + Literal(N) +
                 L", cascade => TRUE);\nEND;"});
        } else if (mssql) {
            add("stats", L"Update statistics", L"Update statistics on " + name + L"?", L"Update",
                L"Has the optimizer re-read the table and its indexes, so it plans queries on them from today's "
                L"data. Plans can change afterwards.",
                {L"UPDATE STATISTICS " + name});
        } else {
            Action& a = add("stats", L"Analyze", L"Analyze " + name + L"?", L"Analyze",
                            L"Updates the statistics the optimizer plans queries on, from the table's data now.",
                            {(mysql ? L"ANALYZE TABLE " : L"ANALYZE ") + name});
            a.resultInEditor = mysql;  // MySQL answers with a report
        }
        if (mysql) {
            Action& o = add("optimize", L"Optimize", L"Optimize " + name + L"?", L"Optimize",
                            L"Rebuilds the table and its indexes, giving back the space deleted rows left. InnoDB "
                            L"copies the whole table to do it, and writes wait meanwhile on older servers.",
                            {L"OPTIMIZE TABLE " + name});
            o.resultInEditor = true;
            Action& r = add("repair", L"Repair", L"Repair " + name + L"?", L"Repair",
                            L"Fixes a damaged MyISAM, Aria, Archive or CSV table. InnoDB tables can't be repaired "
                            L"this way; the server says so.",
                            {L"REPAIR TABLE " + name});
            r.resultInEditor = true;
        }
        if (oracle) {
            add("shrink", L"Shrink space", L"Shrink " + name + L"?", L"Shrink",
                L"Gives back the free space inside the table, after a big delete say. Row movement is turned on "
                L"first, which lets rows change ROWID: anything that stored one is out of date. Needs a tablespace "
                L"with automatic segment space management.",
                {L"ALTER TABLE " + name + L" ENABLE ROW MOVEMENT", L"ALTER TABLE " + name + L" SHRINK SPACE"});
            Action& m = add("move", L"Move to tablespace\u2026", L"Move " + name + L" to another tablespace?", L"Move",
                            L"Moves the table to the tablespace named. Its indexes become unusable as it moves; the "
                            L"second statement rebuilds them. The table is locked until it is done.",
                            {L"ALTER TABLE " + name + L" MOVE TABLESPACE {input}", RebuildUnusableBlock(S, N)});
            m.input = InputKind::Name;
            m.inputPrompt = L"The tablespace to move it to.";
            add("rebuild-indexes", L"Rebuild unusable indexes", L"Rebuild the unusable indexes of " + name + L"?",
                L"Rebuild", L"Rebuilds every index on the table that is marked unusable, as a move or a direct-path load "
                L"leaves them. Usable ones are left alone.",
                {RebuildUnusableBlock(S, N)});
            add("enable-referencing", L"Enable foreign keys referencing it", L"Enable the foreign keys referencing " + name + L"?",
                L"Enable", L"Turns back on every disabled foreign key, in any table, that points at " + name +
                L". Each checks its rows as it is enabled, and fails if any no longer match.",
                {ReferencingKeysBlock(S, N, true)});
            Action& d = add("disable-referencing", L"Disable foreign keys referencing it",
                            L"Disable the foreign keys referencing " + name + L"?", L"Disable",
                            L"Turns off every foreign key, in any table, that points at " + name +
                                L", for a bulk load or a truncate. Until they are enabled again nothing stops rows that "
                                L"don't match.",
                            {ReferencingKeysBlock(S, N, false)});
            d.destructive = true;
        }
        if (oracle || mysql) {
            Action& c = add("comment", L"Comment\u2026", L"Set the comment on " + name + L"?", L"Set comment",
                            L"Replaces the table's comment, which the browser and the catalog show. Empty clears it.",
                            {oracle ? L"COMMENT ON TABLE " + name + L" IS {input}" : L"ALTER TABLE " + name + L" COMMENT = {input}"});
            c.input = InputKind::Text;
            c.inputPrompt = L"The table's comment.";
        }
        {
            std::wstring sql, effect;
            if (oracle) {
                sql = L"CREATE TABLE " + schemaPrefix + L"{input} AS SELECT * FROM " + name + L" WHERE 1 = 0";
                effect = L"Creates an empty table with the same columns and types. Oracle copies NOT NULL, but not "
                         L"the keys, indexes, triggers or grants.";
            } else if (mssql) {
                sql = L"SELECT TOP (0) * INTO " + schemaPrefix + L"{input} FROM " + name;
                effect = L"Creates an empty table with the same columns, types and identity column. SQL Server "
                         L"copies no keys, indexes, constraints or triggers this way.";
            } else if (mysql) {
                sql = L"CREATE TABLE " + schemaPrefix + L"{input} LIKE " + name;
                effect = L"Creates an empty table with the same columns, keys and indexes. Foreign keys and "
                         L"triggers are not copied.";
            } else {
                sql = L"CREATE TABLE " + schemaPrefix + L"{input} AS SELECT * FROM " + name + L" WHERE 0";
                effect = L"Creates an empty table with the same column names and types. SQLite copies no keys, "
                         L"constraints or indexes this way.";
            }
            Action& c = add("copy-structure", L"Copy structure as\u2026", L"Copy the structure of " + name + L"?",
                            L"Create table", effect, {sql});
            c.input = InputKind::Name;
            c.inputPrompt = L"The new table's name, in the same schema.";
            c.inputInitial = N + (oracle ? L"_COPY" : L"_copy");
        }
        if (sqlite) {
            add("vacuum", L"Vacuum the database", L"Vacuum the database?", L"Vacuum",
                L"Rebuilds the whole database file, not only this table, giving back the space deleted rows left. It "
                L"needs as much free disk as the file, and nothing else can write meanwhile.",
                {schemaPrefix.empty() ? L"VACUUM" : L"VACUUM " + QuoteIdentifier(S, dialect)});
        }
        {
            Action& r = add("rename", L"Rename\u2026", L"Rename table " + name + L"?", L"Rename",
                            std::wstring(L"Renames the table. Views and code that use the old name stop working until "
                                         L"they are changed") +
                                (oracle ? L"; its indexes, constraints and grants go with it." : L"."),
                            {mssql   ? spRename(S + L"." + N, nullptr)
                             : mysql ? L"RENAME TABLE " + name + L" TO " + schemaPrefix + L"{input}"
                                     : L"ALTER TABLE " + name + L" RENAME TO {input}"});
            r.input = mssql ? InputKind::Text : InputKind::Name;
            r.inputPrompt = L"The table's new name.";
            r.inputInitial = N;
            r.removesObject = true;
        }
        {
            Action& t = add("truncate", sqlite ? L"Delete all rows\u2026" : L"Truncate\u2026",
                            (sqlite ? L"Delete every row of " : L"Truncate ") + name + L"?",
                            sqlite ? L"Delete all rows" : L"Truncate",
                            oracle ? L"Deletes every row of " + name +
                                         L" at once. It can't be rolled back, and Oracle refuses while an enabled foreign "
                                         L"key points at the table."
                            : mysql ? L"Deletes every row of " + name + L" at once and resets its AUTO_INCREMENT. It can't be "
                                      L"rolled back."
                                    : L"Deletes every row of " + name + L". Inside an open transaction it can be rolled back.",
                            {sqlite ? L"DELETE FROM " + name : L"TRUNCATE TABLE " + name});
            t.destructive = true;
        }
        if (oracle) {
            Action& p = add("drop-purge", L"Drop and purge\u2026", L"Drop and purge table " + name + L"?", L"Drop table",
                            L"Removes the table and every row in it, without keeping it in the recycle bin: FLASHBACK "
                            L"TABLE can't bring it back.",
                            {L"DROP TABLE " + name + L" PURGE"});
            p.destructive = p.removesObject = true;
            Action& c = add("drop-cascade", L"Drop with referencing keys\u2026", L"Drop table " + name + L" and the keys to it?",
                            L"Drop table",
                            L"Removes the table and every row in it, and the foreign keys in other tables that point at "
                            L"it; those tables keep their rows. It goes to the recycle bin.",
                            {L"DROP TABLE " + name + L" CASCADE CONSTRAINTS"});
            c.destructive = c.removesObject = true;
        }
    }

    // Indexes (issue #44).
    if (object.type == T::Index) {
        if (oracle) {
            add("rebuild", L"Rebuild", L"Rebuild index " + name + L"?", L"Rebuild",
                L"Rebuilds the index from its table, which makes an unusable one usable and packs a bloated one. "
                L"Writes to the table wait until it is done.",
                {L"ALTER INDEX " + name + L" REBUILD"});
            add("rebuild-online", L"Rebuild online", L"Rebuild index " + name + L" online?", L"Rebuild",
                L"Rebuilds the index while the table stays open for writes. Enterprise Edition only; other editions "
                L"refuse.",
                {L"ALTER INDEX " + name + L" REBUILD ONLINE"});
            add("coalesce", L"Coalesce", L"Coalesce index " + name + L"?", L"Coalesce",
                L"Merges the index's half-empty blocks in place - lighter than a rebuild, and the table stays open.",
                {L"ALTER INDEX " + name + L" COALESCE"});
            add("stats", L"Gather statistics", L"Gather statistics on index " + name + L"?", L"Gather",
                L"Has the optimizer re-read the index.",
                {L"BEGIN\n  DBMS_STATS.GATHER_INDEX_STATS(ownname => " + Literal(S) + L", indname => " + Literal(N) + L");\nEND;"});
            add("invisible", L"Make invisible", L"Make index " + name + L" invisible?", L"Make invisible",
                L"The optimizer stops using the index, but it is still kept up to date: a safe way to see whether "
                L"anything needs it before dropping it.",
                {L"ALTER INDEX " + name + L" INVISIBLE"});
            add("visible", L"Make visible", L"Make index " + name + L" visible?", L"Make visible",
                L"The optimizer can use the index again.", {L"ALTER INDEX " + name + L" VISIBLE"});
        }
        if (sqlite)
            add("reindex", L"Rebuild", L"Rebuild index " + name + L"?", L"Rebuild",
                L"Rebuilds the index from its table.", {L"REINDEX " + name});
        if (mssql && !object.detail.empty()) {  // issue #115: named within its table
            ObjectInfo table{object.schema, object.detail, ObjectType::Table, {}};
            const std::wstring on = QuoteIdentifier(N, dialect) + L" ON " + QualifiedName(table, dialect);
            add("rebuild", L"Rebuild", L"Rebuild index " + name + L"?", L"Rebuild",
                L"Rebuilds the index from its table, packing it and refreshing its statistics. Writes to the table "
                L"wait until it is done.",
                {L"ALTER INDEX " + on + L" REBUILD"});
            add("reorganize", L"Reorganize", L"Reorganize index " + name + L"?", L"Reorganize",
                L"Defragments the index in place - lighter than a rebuild, and the table stays open.",
                {L"ALTER INDEX " + on + L" REORGANIZE"});
            Action& r = add("rename", L"Rename\u2026", L"Rename index " + name + L"?", L"Rename",
                            L"Renames the index. Hints that name it stop applying.",
                            {spRename(S + L"." + Widen(object.detail) + L"." + N, "INDEX")});
            r.input = InputKind::Text;
            r.inputPrompt = L"The index's new name.";
            r.inputInitial = N;
            r.removesObject = true;
        }
        if (oracle || (mysql && !object.detail.empty())) {
            ObjectInfo table{object.schema, object.detail, ObjectType::Table, {}};
            Action& r = add("rename", L"Rename\u2026", L"Rename index " + name + L"?", L"Rename",
                            L"Renames the index. Hints that name it stop applying.",
                            {oracle ? L"ALTER INDEX " + name + L" RENAME TO {input}"
                                    : L"ALTER TABLE " + QualifiedName(table, dialect) + L" RENAME INDEX " +
                                          QuoteIdentifier(N, dialect) + L" TO {input}"});
            r.input = InputKind::Name;
            r.inputPrompt = L"The index's new name.";
            r.inputInitial = N;
            r.removesObject = true;
        }
    }

    // Grants (issue #46): the usual sets, asking who to give them to. Anything finer - a column, WITH
    // GRANT OPTION, another privilege - is one edit away with Open in editor. A picker of users and
    // roles was weighed and left for later: it needs a catalog read per menu, and the people
    // granting usually know the name.
    {
        std::vector<std::pair<std::wstring, std::wstring>> sets;  // label part, privileges
        const bool data = object.type == T::Table || object.type == T::View;
        const bool code = object.type == T::Procedure || object.type == T::Function ||
                          (oracle && (object.type == T::Package || object.type == T::Type));
        if ((oracle || mysql) && data) {
            sets.push_back({L"SELECT", L"SELECT"});
            sets.push_back({L"read and write", L"SELECT, INSERT, UPDATE, DELETE"});
        }
        if (oracle && object.type == T::Sequence) sets.push_back({L"SELECT", L"SELECT"});
        if ((oracle || mysql) && code) sets.push_back({L"EXECUTE", L"EXECUTE"});
        // MySQL names a routine's kind in the grant: ON PROCEDURE / ON FUNCTION.
        const std::wstring on = mysql && code ? std::wstring(object.type == T::Function ? L"FUNCTION " : L"PROCEDURE ") + name : name;
        for (const auto& [what, privileges] : sets) {
            Action& g = add(what == L"SELECT" ? "grant-select" : what == L"EXECUTE" ? "grant-execute" : "grant-dml",
                            L"Grant " + what + L" to\u2026", L"Grant " + what + L" on " + name + L"?", L"Grant",
                            L"Lets the grantee " +
                                (what == L"EXECUTE" ? std::wstring(L"run ") + name
                                 : what == L"SELECT" ? L"read " + name
                                                     : L"read and change the rows of " + name) +
                                L". It can be revoked from the Grants tab.",
                            {L"GRANT " + privileges + L" ON " + on + L" TO {input}"});
            g.input = InputKind::Grantee;
            g.inputPrompt = oracle ? L"The user or role to grant it to (PUBLIC for everyone)."
                                   : L"The account to grant it to, as user@host (just user means user@%).";
        }
    }
    // Synonyms (issue #46, Oracle): another name for the object, private in your own schema or
    // public for everyone. Dropping one is on its row in the Synonyms tab.
    if (oracle && (object.type == T::Table || object.type == T::View || object.type == T::Sequence ||
                   object.type == T::Procedure || object.type == T::Function || object.type == T::Package ||
                   object.type == T::Type)) {
        Action& s = add("synonym", L"Create synonym\u2026", L"Create a synonym for " + name + L"?", L"Create synonym",
                        L"Adds a name for " + name + L" in the schema you are logged in to, so it can be used there "
                        L"without the owner's name. It gives no privileges by itself.",
                        {L"CREATE SYNONYM {input} FOR " + name});
        s.input = InputKind::Name;
        s.inputPrompt = L"The synonym's name.";
        s.inputInitial = N;
        Action& p = add("public-synonym", L"Create public synonym\u2026", L"Create a public synonym for " + name + L"?",
                        L"Create synonym",
                        L"Adds a name for " + name + L" that every user sees, unless they have an object of that name "
                        L"themselves. Needs CREATE PUBLIC SYNONYM; it gives no privileges by itself.",
                        {L"CREATE PUBLIC SYNONYM {input} FOR " + name});
        p.input = InputKind::Name;
        p.inputPrompt = L"The public synonym's name.";
        p.inputInitial = N;
    }

    // What depends on it, in the confirmation (issue #45), for the actions that can break callers.
    for (Action& a : out)
        if (a.id == "drop" || a.id == "compile-spec" || a.id == "drop-purge" || a.id == "drop-cascade" ||
            (a.id == "rename" && object.type != T::Index))
            a.listsUsedBy = true;

    return out;
}

std::vector<Action> ActionsForMany(EngineKind engine, const std::vector<ObjectInfo>& objects) {
    if (objects.empty()) return {};
    for (const ObjectInfo& o : objects)
        if (o.type != objects.front().type) return {};
    if (objects.size() == 1) return ActionsFor(engine, objects.front());
    std::vector<std::vector<Action>> each;
    for (const ObjectInfo& o : objects) each.push_back(ActionsFor(engine, o));
    const std::wstring count = std::to_wstring(objects.size()) + L" " + Lower(ObjectTypePlural(objects.front().type));
    std::vector<Action> out;
    for (const Action& first : each.front()) {
        if (first.input != InputKind::None) continue;  // one answer for several objects: too easy to get wrong
        Action merged = first;
        merged.statements.clear();
        bool everywhere = true;
        for (const auto& list : each) {
            auto it = std::find_if(list.begin(), list.end(), [&](const Action& a) { return a.id == first.id; });
            if (it == list.end()) {
                everywhere = false;
                break;
            }
            merged.statements.insert(merged.statements.end(), it->statements.begin(), it->statements.end());
        }
        if (!everywhere) continue;
        // "Disable trigger X?" -> "Disable 3 triggers?"; the effect is the first one's, said once.
        std::wstring verb = first.label;
        if (!verb.empty() && verb.back() == L'\u2026') verb.pop_back();
        merged.label = verb + L" " + count + (first.label.back() == L'\u2026' ? L"\u2026" : L"");
        merged.title = verb + L" " + count + L"?";
        merged.effect = L"For each of the " + count + L": " + first.effect;
        merged.listsUsedBy = false;  // one object's list; several would be a list of lists
        out.push_back(std::move(merged));
    }
    return out;
}

ConstraintKind ConstraintKindFromName(const std::string& type) {
    const std::wstring t = ToUpperAscii(Widen(type));
    if (t == L"PRIMARY KEY") return ConstraintKind::PrimaryKey;
    if (t == L"UNIQUE") return ConstraintKind::Unique;
    if (t == L"FOREIGN KEY" || t == L"REFERENCES" || t == L"REFERENCED BY") return ConstraintKind::ForeignKey;
    if (t == L"CHECK") return ConstraintKind::Check;
    return ConstraintKind::Other;
}

std::vector<Action> ActionsForConstraint(EngineKind engine, const ConstraintInfo& c) {
    std::vector<Action> out;
    if (c.name.empty() || c.table.empty()) return out;
    const Dialect dialect = DialectOf(engine);
    const ObjectInfo tableInfo{c.schema, c.table, ObjectType::Table, {}};
    const std::wstring table = QualifiedName(tableInfo, dialect);
    const std::wstring name = QuoteIdentifier(Widen(c.name), dialect);
    const bool key = c.kind == ConstraintKind::PrimaryKey || c.kind == ConstraintKind::Unique;
    const std::wstring what = c.kind == ConstraintKind::PrimaryKey ? L"primary key"
                              : c.kind == ConstraintKind::Unique   ? L"unique constraint"
                              : c.kind == ConstraintKind::ForeignKey ? L"foreign key"
                              : c.kind == ConstraintKind::Check     ? L"check constraint"
                                                                    : L"constraint";
    const std::wstring display = Widen(c.name) + L" on " + table;
    auto add = [&](const char* id, std::wstring label, std::wstring title, std::wstring button, std::wstring effect,
                   std::wstring sql) -> Action& {
        Action a;
        a.id = id;
        a.label = std::move(label);
        a.title = std::move(title);
        a.button = std::move(button);
        a.effect = std::move(effect);
        a.statements = {std::move(sql)};
        out.push_back(std::move(a));
        return out.back();
    };
    const std::wstring keyWarning =
        key ? L" A foreign key that points at it makes Oracle refuse; the \u201Cwith foreign keys\u201D command does "
              L"both."
            : L"";
    if (engine == EngineKind::Oracle) {
        add("enable", L"Enable", L"Enable " + what + L" " + display + L"?", L"Enable",
            L"Turns the " + what + L" on, checking every row already there; it fails if any break it.",
            L"ALTER TABLE " + table + L" ENABLE CONSTRAINT " + name);
        add("enable-novalidate", L"Enable without checking rows", L"Enable " + what + L" " + display + L" without validating?",
            L"Enable", L"Turns the " + what + L" on for new and changed rows only. Rows already there are not checked, "
            L"so some may still break it.",
            L"ALTER TABLE " + table + L" ENABLE NOVALIDATE CONSTRAINT " + name);
        add("validate", L"Validate", L"Validate " + what + L" " + display + L"?", L"Validate",
            L"Checks the rows already there against an enabled " + what + L", and marks it validated when they pass.",
            L"ALTER TABLE " + table + L" MODIFY CONSTRAINT " + name + L" VALIDATE");
        Action& r = add("rename", L"Rename\u2026", L"Rename " + what + L" " + display + L"?", L"Rename",
                        L"Renames the " + what + L". Error messages that mention it use the new name.",
                        L"ALTER TABLE " + table + L" RENAME CONSTRAINT " + name + L" TO {input}");
        r.input = InputKind::Name;
        r.inputPrompt = L"The constraint's new name.";
        r.inputInitial = Widen(c.name);
        Action& d = add("disable", L"Disable", L"Disable " + what + L" " + display + L"?", L"Disable",
                        L"Turns the " + what + L" off until it is enabled again; nothing stops rows that break it." +
                            (key ? L" Oracle drops the index it made for it, and builds it again on enable." : L"") +
                            keyWarning,
                        L"ALTER TABLE " + table + L" DISABLE CONSTRAINT " + name);
        d.destructive = true;
        if (key) {
            Action& dc = add("disable-cascade", L"Disable with foreign keys", L"Disable " + what + L" " + display +
                                                                                    L" and the foreign keys to it?",
                             L"Disable", L"Turns off the " + what + L" and every foreign key that points at it.",
                             L"ALTER TABLE " + table + L" DISABLE CONSTRAINT " + name + L" CASCADE");
            dc.destructive = true;
        }
        Action& x = add("drop", L"Drop\u2026", L"Drop " + what + L" " + display + L"?", L"Drop constraint",
                        L"Removes the " + what + L"." + keyWarning, L"ALTER TABLE " + table + L" DROP CONSTRAINT " + name);
        x.destructive = true;
        if (key) {
            Action& xc = add("drop-cascade", L"Drop with foreign keys\u2026",
                             L"Drop " + what + L" " + display + L" and the foreign keys to it?", L"Drop constraint",
                             L"Removes the " + what + L" and every foreign key that points at it.",
                             L"ALTER TABLE " + table + L" DROP CONSTRAINT " + name + L" CASCADE");
            xc.destructive = true;
        }
    } else if (engine == EngineKind::MySql) {
        // MySQL can't switch a constraint off or rename one; dropping says which kind it is.
        std::wstring sql;
        switch (c.kind) {
            case ConstraintKind::PrimaryKey: sql = L"ALTER TABLE " + table + L" DROP PRIMARY KEY"; break;
            case ConstraintKind::Unique: sql = L"ALTER TABLE " + table + L" DROP INDEX " + name; break;
            case ConstraintKind::ForeignKey: sql = L"ALTER TABLE " + table + L" DROP FOREIGN KEY " + name; break;
            case ConstraintKind::Check: sql = L"ALTER TABLE " + table + L" DROP CONSTRAINT " + name; break;
            case ConstraintKind::Other: break;
        }
        if (!sql.empty()) {
            Action& x = add("drop", L"Drop\u2026", L"Drop " + what + L" " + display + L"?", L"Drop constraint",
                            L"Removes the " + what + L"." +
                                (key ? L" Its index goes with it, and a foreign key that needs it makes the server refuse."
                                     : L""),
                            sql);
            x.destructive = true;
        }
    }
    if (engine == EngineKind::SqlServer) {
        // Issue #115: foreign keys and checks can be switched off and on; WITH CHECK re-checks the
        // rows there, which is also what makes the optimizer trust the constraint again.
        if (c.kind == ConstraintKind::ForeignKey || c.kind == ConstraintKind::Check) {
            add("enable", L"Enable", L"Enable " + what + L" " + display + L"?", L"Enable",
                L"Turns the " + what + L" on, checking every row already there; it fails if any break it.",
                L"ALTER TABLE " + table + L" WITH CHECK CHECK CONSTRAINT " + name);
            add("enable-novalidate", L"Enable without checking rows", L"Enable " + what + L" " + display + L" without checking?",
                L"Enable", L"Turns the " + what + L" on for new and changed rows only; the optimizer won't trust it.",
                L"ALTER TABLE " + table + L" CHECK CONSTRAINT " + name);
            Action& d = add("disable", L"Disable", L"Disable " + what + L" " + display + L"?", L"Disable",
                            L"Turns the " + what + L" off until it is enabled again; nothing stops rows that break it.",
                            L"ALTER TABLE " + table + L" NOCHECK CONSTRAINT " + name);
            d.destructive = true;
        }
        Action& x = add("drop", L"Drop\u2026", L"Drop " + what + L" " + display + L"?", L"Drop constraint",
                        L"Removes the " + what + L"." +
                            (key ? L" Its index goes with it, and a foreign key that needs it makes the server refuse." : L""),
                        L"ALTER TABLE " + table + L" DROP CONSTRAINT " + name);
        x.destructive = true;
    }
    // SQLite: a constraint is part of the table's CREATE and can only change by rebuilding it.
    return out;
}

std::vector<Action> ActionsForGrants(EngineKind engine, const std::vector<GrantInfo>& grants) {
    if (grants.empty() || (engine != EngineKind::Oracle && engine != EngineKind::MySql)) return {};
    const Dialect dialect = DialectOf(engine);
    Action a;
    a.id = "revoke";
    a.destructive = true;
    a.button = L"Revoke";
    for (const GrantInfo& g : grants) {
        if (g.grantee.empty() || g.privilege.empty()) return {};
        std::wstring grantee = Widen(g.grantee);
        if (engine == EngineKind::Oracle) {
            grantee = ToUpperAscii(grantee) == L"PUBLIC" ? L"PUBLIC" : QuoteIdentifier(grantee, dialect);
        } else {
            // information_schema writes the account already quoted: 'user'@'host'. Anything else
            // came from somewhere unexpected, and isn't put into a statement.
            const size_t at = grantee.find(L"'@'");
            if (grantee.size() < 5 || grantee.front() != L'\'' || grantee.back() != L'\'' || at == std::wstring::npos) return {};
        }
        std::wstring on = QualifiedName(g.object, dialect);
        if (engine == EngineKind::MySql && g.scope == "whole schema") on = QuoteIdentifier(Widen(g.object.schema), dialect) + L".*";
        else if (engine == EngineKind::MySql && g.scope == "routine")
            on = std::wstring(g.object.type == ObjectType::Function ? L"FUNCTION " : L"PROCEDURE ") + on;
        // The privilege comes from the catalog's own column; letters and spaces only, so a
        // strange value can't become part of the statement.
        const std::wstring privilege = ToUpperAscii(Widen(g.privilege));
        for (wchar_t c : privilege)
            if (!((c >= L'A' && c <= L'Z') || c == L' ' || c == L'_')) return {};
        a.statements.push_back(L"REVOKE " + privilege + L" ON " + on + L" FROM " + grantee);
    }
    const std::wstring target = QualifiedName(grants.front().object, dialect);
    if (grants.size() == 1) {
        a.label = L"Revoke " + ToUpperAscii(Widen(grants[0].privilege)) + L" from " + Widen(grants[0].grantee) + L"\u2026";
        a.title = L"Revoke " + ToUpperAscii(Widen(grants[0].privilege)) + L" on " + target + L"?";
    } else {
        a.label = L"Revoke these " + std::to_wstring(grants.size()) + L" grants\u2026";
        a.title = L"Revoke " + std::to_wstring(grants.size()) + L" grants on " + target + L"?";
    }
    bool column = false, schemaWide = false;
    for (const GrantInfo& g : grants) {
        column = column || (engine == EngineKind::Oracle && !g.scope.empty());
        schemaWide = schemaWide || g.scope == "whole schema";
    }
    a.effect = L"Takes the privilege away; what the grantee runs that needs it fails from now on." +
               std::wstring(column ? L" Oracle can't revoke a column grant alone: this revokes the privilege on the "
                                     L"whole object, columns included."
                                   : L"") +
               (schemaWide ? L" A whole-schema grant is revoked for every object in the schema." : L"");
    return {a};
}

std::vector<Action> ActionsForSynonym(EngineKind engine, const SynonymInfo& s) {
    if (engine != EngineKind::Oracle || s.name.empty() || s.schema.empty()) return {};
    const bool pub = s.schema == "PUBLIC";
    const std::wstring name = pub ? QuoteIdentifier(Widen(s.name), Dialect::Oracle)
                                  : QuoteIdentifier(Widen(s.schema), Dialect::Oracle) + L"." +
                                        QuoteIdentifier(Widen(s.name), Dialect::Oracle);
    Action a;
    a.id = "drop-synonym";
    a.label = L"Drop synonym " + Widen(s.name) + L"\u2026";
    a.title = std::wstring(pub ? L"Drop public synonym " : L"Drop synonym ") + name + L"?";
    a.button = L"Drop synonym";
    a.effect = L"Removes the name " + Widen(s.name) +
               L". The object itself is untouched; code and users that reach it through this name stop finding it.";
    a.statements = {std::wstring(pub ? L"DROP PUBLIC SYNONYM " : L"DROP SYNONYM ") + name};
    a.destructive = true;
    return {a};
}

std::vector<Action> ActionsForSchema(EngineKind engine, const std::string& schema) {
    std::vector<Action> out;
    if (schema.empty()) return out;
    const std::wstring S = Widen(schema);
    const std::wstring lit = Literal(S);
    auto add = [&](const char* id, std::wstring label, std::wstring title, std::wstring button, std::wstring effect,
                   std::wstring sql) -> Action& {
        Action a;
        a.id = id;
        a.label = std::move(label);
        a.title = std::move(title);
        a.button = std::move(button);
        a.effect = std::move(effect);
        a.statements = {std::move(sql)};
        out.push_back(std::move(a));
        return out.back();
    };
    if (engine == EngineKind::Oracle) {
        Action& find = add("find-problems", L"Find invalid and disabled objects", L"Find problems in " + S + L"?", L"Find",
                           L"Lists invalid code and views, disabled triggers and constraints, constraints not validated "
                           L"and unusable indexes.",
                           L"SELECT 'Invalid' \"Problem\", object_type \"Type\", object_name \"Name\", NULL \"On\" FROM all_objects"
                           L" WHERE owner = " + lit + L" AND status = 'INVALID'\n"
                           L"UNION ALL SELECT 'Disabled trigger', 'TRIGGER', trigger_name, table_name FROM all_triggers"
                           L" WHERE owner = " + lit + L" AND status = 'DISABLED'\n"
                           L"UNION ALL SELECT 'Disabled constraint', constraint_type, constraint_name, table_name FROM all_constraints"
                           L" WHERE owner = " + lit + L" AND status = 'DISABLED'\n"
                           L"UNION ALL SELECT 'Not validated', constraint_type, constraint_name, table_name FROM all_constraints"
                           L" WHERE owner = " + lit + L" AND status = 'ENABLED' AND validated = 'NOT VALIDATED'\n"
                           L"UNION ALL SELECT 'Unusable index', 'INDEX', index_name, table_name FROM all_indexes"
                           L" WHERE owner = " + lit + L" AND status = 'UNUSABLE'\n"
                           L"ORDER BY 1, 2, 3");
        find.readOnly = find.resultInEditor = true;
        Action& re = add("recompile-invalid", L"Recompile invalid objects", L"Recompile the invalid objects in " + S + L"?",
                         L"Recompile",
                         L"Recompiles every invalid object in " + S +
                             L", in dependency order; valid ones are left alone. What is still invalid afterwards opens in "
                             L"a new tab.",
                         L"BEGIN\n  DBMS_UTILITY.COMPILE_SCHEMA(schema => " + lit + L", compile_all => FALSE);\nEND;");
        re.followUp = L"SELECT object_type \"Type\", object_name \"Name\", status \"Status\" FROM all_objects WHERE owner = " +
                      lit + L" AND status = 'INVALID' ORDER BY object_type, object_name";
        add("schema-stats", L"Gather schema statistics", L"Gather statistics on every table in " + S + L"?", L"Gather",
            L"Has the optimizer re-read every table and index in " + S +
                L". On a big schema that takes a while, and plans can change afterwards.",
            L"BEGIN\n  DBMS_STATS.GATHER_SCHEMA_STATS(ownname => " + lit + L");\nEND;");
    } else if (engine == EngineKind::Sqlite) {
        const std::wstring prefix = schema == "main" ? std::wstring() : QuoteIdentifier(S, Dialect::Sqlite) + L".";
        Action& c = add("integrity", L"Check the database", L"Check the database?", L"Check",
                        L"Reads the whole database file for damage; \u201Cok\u201D means none was found.",
                        L"PRAGMA " + prefix + L"integrity_check");
        c.readOnly = c.resultInEditor = true;
    }
    return out;
}

std::string SchemaDdlQuery(const std::string& schema) {
    std::string lit = "'";
    for (char c : schema) {
        lit += c;
        if (c == '\'') lit += c;
    }
    lit += "'";
    // DBMS_METADATA's transforms are per session, so the function sets the ones the DDL tab
    // uses (issue #34: no storage clauses, terminators on) plus REF_CONSTRAINTS off - foreign
    // keys come later, once every table exists - and puts REF_CONSTRAINTS back, so the DDL tab
    // still shows a table's foreign keys. An object it can't read becomes a comment, not a
    // failed export.
    return "WITH FUNCTION sqc_ddl(t VARCHAR2, n VARCHAR2, o VARCHAR2, dep NUMBER) RETURN CLOB IS\n"
           "  d CLOB;\n"
           "  PROCEDURE p(name VARCHAR2, v BOOLEAN) IS BEGIN\n"
           "    DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, name, v);\n"
           "  END;\n"
           "BEGIN\n"
           "  p('SEGMENT_ATTRIBUTES', FALSE); p('STORAGE', FALSE); p('SQLTERMINATOR', TRUE); p('PRETTY', TRUE);\n"
           "  p('REF_CONSTRAINTS', FALSE);\n"
           "  IF dep = 1 THEN d := DBMS_METADATA.GET_DEPENDENT_DDL(t, n, o); ELSE d := DBMS_METADATA.GET_DDL(t, n, o); END IF;\n"
           "  p('REF_CONSTRAINTS', TRUE);\n"
           "  RETURN d;\n"
           "EXCEPTION WHEN OTHERS THEN\n"
           "  p('REF_CONSTRAINTS', TRUE);\n"
           "  RETURN '-- ' || t || ' ' || n || ': ' || SQLERRM;\n"
           "END;\n"
           "SELECT rnk, kind, name, sqc_ddl(mtype, name, owner, dep) FROM (\n"
           "  SELECT 1 rnk, 'Types' kind, object_name name, 'TYPE_SPEC' mtype, owner, 0 dep, object_id ord FROM all_objects"
           " WHERE owner = " + lit + " AND object_type = 'TYPE' AND generated = 'N'\n"
           "  UNION ALL SELECT 2, 'Sequences', object_name, 'SEQUENCE', owner, 0, object_id FROM all_objects"
           " WHERE owner = " + lit + " AND object_type = 'SEQUENCE'\n"
           "  UNION ALL SELECT 3, 'Tables', t.table_name, 'TABLE', t.owner, 0, o.object_id FROM all_tables t"
           " JOIN all_objects o ON o.owner = t.owner AND o.object_name = t.table_name AND o.object_type = 'TABLE'"
           " WHERE t.owner = " + lit + " AND t.nested = 'NO' AND t.secondary = 'N' AND t.table_name NOT LIKE 'BIN$%'\n"
           "  UNION ALL SELECT 4, 'Indexes', i.index_name, 'INDEX', i.owner, 0, 0 FROM all_indexes i"
           " WHERE i.owner = " + lit + " AND i.index_type <> 'LOB' AND i.generated = 'N' AND NOT EXISTS (SELECT 1"
           " FROM all_constraints c WHERE c.owner = i.table_owner AND c.table_name = i.table_name AND c.index_name = i.index_name)\n"
           "  UNION ALL SELECT 5, 'Foreign keys', t.table_name, 'REF_CONSTRAINT', t.owner, 1, 0 FROM all_tables t"
           " WHERE t.owner = " + lit + " AND EXISTS (SELECT 1 FROM all_constraints c WHERE c.owner = t.owner"
           " AND c.table_name = t.table_name AND c.constraint_type = 'R')\n"
           "  UNION ALL SELECT 6, 'Views', object_name, 'VIEW', owner, 0, object_id FROM all_objects"
           " WHERE owner = " + lit + " AND object_type = 'VIEW'\n"
           "  UNION ALL SELECT 7, 'Code', object_name, DECODE(object_type, 'PACKAGE', 'PACKAGE_SPEC', object_type), owner, 0,"
           " object_id FROM all_objects WHERE owner = " + lit + " AND object_type IN ('FUNCTION', 'PROCEDURE', 'PACKAGE')\n"
           "  UNION ALL SELECT 8, 'Bodies', object_name, REPLACE(object_type, ' ', '_'), owner, 0, object_id FROM all_objects"
           " WHERE owner = " + lit + " AND object_type IN ('PACKAGE BODY', 'TYPE BODY')\n"
           "  UNION ALL SELECT 9, 'Triggers', object_name, 'TRIGGER', owner, 0, object_id FROM all_objects"
           " WHERE owner = " + lit + " AND object_type = 'TRIGGER'\n"
           ") ORDER BY rnk, ord, name";
}

std::wstring AssembleSchemaScript(const std::string& schema, const std::vector<std::vector<std::string>>& rows) {
    std::wstring out = L"-- The DDL of " + Widen(schema) +
                       L", in the order it can run: types, sequences, tables, indexes, foreign keys, views, code,\n"
                       L"-- bodies, triggers.\n";
    std::string section;
    for (const auto& r : rows) {
        if (r.size() < 4) continue;
        if (r[1] != section) {
            section = r[1];
            out += L"\n-- " + Widen(section) + L"\n";
        }
        std::wstring ddl = Widen(r[3]);
        const size_t first = ddl.find_first_not_of(L" \r\n\t");
        if (first == std::wstring::npos) continue;
        ddl = ddl.substr(first);
        while (!ddl.empty() && (ddl.back() == L' ' || ddl.back() == L'\n' || ddl.back() == L'\r' || ddl.back() == L'\t'))
            ddl.pop_back();
        out += L"\n" + ddl + L"\n";
    }
    return out;
}

std::wstring GenerateStatement(Generate kind, const std::wstring& name, const std::vector<ColumnInfo>& columns,
                               Dialect dialect) {
    std::vector<std::wstring> keys, rest, all;
    for (const ColumnInfo& c : columns) {
        const std::wstring q = QuoteIdentifier(Widen(c.name), dialect);
        all.push_back(q);
        (c.key == "PRI" ? keys : rest).push_back(q);
    }
    if (all.empty()) return {};
    const std::vector<std::wstring>& match = keys.empty() ? all : keys;
    const std::vector<std::wstring>& set = rest.empty() ? all : rest;
    auto join = [](const std::vector<std::wstring>& v, const std::wstring& sep, auto each) {
        std::wstring out;
        for (size_t i = 0; i < v.size(); ++i) out += (i ? sep : L"") + each(v[i]);
        return out;
    };
    const std::wstring where = L"WHERE " + join(match, L"\n  AND ", [](const std::wstring& c) { return c + L" = ?"; });
    switch (kind) {
        case Generate::Update:
            return L"UPDATE " + name + L"\nSET " + join(set, L",\n    ", [](const std::wstring& c) { return c + L" = ?"; }) +
                   L"\n" + where;
        case Generate::Delete: return L"DELETE FROM " + name + L"\n" + where;
        case Generate::Merge:
            // T-SQL has Oracle's MERGE, without dual and with the ";" it insists on (issue #115).
            if (dialect == Dialect::Oracle || dialect == Dialect::SqlServer)
                return L"MERGE INTO " + name + L" t\nUSING (SELECT " +
                       join(all, L", ", [](const std::wstring& c) { return L"? AS " + c; }) +
                       (dialect == Dialect::Oracle ? L" FROM dual" : L"") + L") s\nON (" +
                       join(match, L" AND ", [](const std::wstring& c) { return L"t." + c + L" = s." + c; }) +
                       L")" +
                       // A table that is all key has nothing to update when the row is there.
                       (rest.empty() || keys.empty()
                            ? std::wstring()
                            : L"\nWHEN MATCHED THEN UPDATE SET " +
                                  join(rest, L", ", [](const std::wstring& c) { return L"t." + c + L" = s." + c; })) +
                       L"\nWHEN NOT MATCHED THEN INSERT (" + join(all, L", ", [](const std::wstring& c) { return c; }) +
                       L")\n  VALUES (" + join(all, L", ", [](const std::wstring& c) { return L"s." + c; }) + L")" +
                       (dialect == Dialect::SqlServer ? L";" : L"");
            {
                const std::wstring insert = L"INSERT INTO " + name + L" (" + join(all, L", ", [](const std::wstring& c) { return c; }) +
                                            L")\nVALUES (" + join(all, L", ", [](const std::wstring&) { return std::wstring(L"?"); }) + L")";
                if (dialect == Dialect::MySql)
                    return insert + L"\nON DUPLICATE KEY UPDATE " +
                           join(set, L", ", [](const std::wstring& c) { return c + L" = VALUES(" + c + L")"; });
                return insert + L"\nON CONFLICT (" + join(match, L", ", [](const std::wstring& c) { return c; }) +
                       L") DO UPDATE SET " + join(set, L", ", [](const std::wstring& c) { return c + L" = excluded." + c; });
            }
    }
    return {};
}

bool WithInput(Action& action, const std::wstring& value, Dialect dialect, std::wstring& error) {
    std::wstring v(TrimView(value));
    std::wstring put;
    if (action.input == InputKind::Text) {
        put = Literal(v);
    } else if (action.input == InputKind::Grantee && dialect == Dialect::MySql) {
        // user@host, either part quoted or not; no host means any host, as GRANT itself reads it.
        auto unquote = [](std::wstring s) {
            if (s.size() >= 2 && (s.front() == L'\'' || s.front() == L'`' || s.front() == L'"') && s.back() == s.front())
                s = s.substr(1, s.size() - 2);
            return s;
        };
        const size_t at = v.rfind(L'@');
        const std::wstring user = unquote(at == std::wstring::npos ? v : v.substr(0, at));
        const std::wstring host = at == std::wstring::npos ? L"%" : unquote(v.substr(at + 1));
        if (user.empty() || host.empty()) {
            error = L"Give the account as user@host, or just user for any host.";
            return false;
        }
        put = Literal(user) + L"@" + Literal(host);
    } else if (action.input == InputKind::Grantee && ToUpperAscii(v) == L"PUBLIC") {
        put = L"PUBLIC";
    } else if (action.input == InputKind::Integer) {
        size_t i = v.size() > 0 && (v[0] == L'-' || v[0] == L'+') ? 1 : 0;
        bool digits = i < v.size();
        for (size_t k = i; k < v.size(); ++k) digits = digits && v[k] >= L'0' && v[k] <= L'9';
        if (!digits || v.size() > 28) {
            error = L"\u201C" + v + L"\u201D isn't a whole number.";
            return false;
        }
        put = v[0] == L'+' ? v.substr(1) : v;
    } else if (action.input == InputKind::Name || action.input == InputKind::Grantee) {
        if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"' && dialect != Dialect::MySql) {
            put = v;  // quoted: kept exactly, case and all
            const std::wstring inner = v.substr(1, v.size() - 2);
            if (inner.empty() || inner.find(L'"') != std::wstring::npos) {
                error = L"A quoted name needs something between the quotes, and no quotes inside.";
                return false;
            }
        } else {
            if (v.size() >= 2 && v.front() == L'`' && v.back() == L'`') v = v.substr(1, v.size() - 2);
            bool plain = !v.empty() && (std::iswalpha(v[0]) || v[0] == L'_');
            for (wchar_t c : v) plain = plain && (std::iswalnum(c) || c == L'_' || c == L'$' || c == L'#');
            if (v.empty()) {
                error = L"The name is empty.";
                return false;
            }
            if (dialect == Dialect::Oracle) {
                if (!plain) {
                    error = L"\u201C" + v + L"\u201D needs double quotes to be a name in Oracle; type it in them if that "
                            L"is what you mean.";
                    return false;
                }
                put = ToUpperAscii(v);
            } else {
                put = QuoteIdentifier(v, dialect);
            }
        }
    } else {
        return true;
    }
    for (std::wstring& s : action.statements)
        for (size_t at; (at = s.find(L"{input}")) != std::wstring::npos;) s.replace(at, 7, put);
    action.input = InputKind::None;
    return true;
}

}  // namespace sqc::actions
