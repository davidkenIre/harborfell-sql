// Schema browser actions (issue #41): the menu items, the confirmation, the run and the
// refresh. What an action is and the SQL it runs are in Core (ObjectActions.cpp).
//
// Every action goes the same way:
//   1. A dialog says what it does in plain words, shows the SQL, and offers Run, Open in editor
//      (to change it or keep it) and Cancel. Destructive ones have a red Run button.
//   2. On a Production connection, the usual second confirmation (issue #9).
//   3. It runs on the session's query connection, so it waits its turn behind the editor, can be
//      stopped with Ctrl+Break and goes to History - the same path the editor's statements take.
//      It runs as its own run, not in a tab: a drop from the schema browser shouldn't wipe the
//      results the user has open in the editor.
//   4. The browser reloads what changed. An object that is gone stops being shown.

#include <algorithm>
#include <ctime>
#include <cwctype>

#include "App.h"
#include "FileLog.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace actions = sqc::actions;

void App::AddObjectActions(std::vector<MenuItem>& items, const sqc::ObjectInfo& object) {
    AddObjectActions(items, std::vector<sqc::ObjectInfo>{object});
}

void App::AddObjectActions(std::vector<MenuItem>& items, const std::vector<sqc::ObjectInfo>& objects) {
    if (!Connected() || objects.empty()) return;
    const auto list = actions::ActionsForMany(current.engine, objects);
    // The run is reported against the first; the browser reloads the open object whatever it is.
    AddActionItems(items, objects.front(), list);
}

void App::AddActionItems(std::vector<MenuItem>& items, const sqc::ObjectInfo& object, const std::vector<actions::Action>& list) {
    if (list.empty()) return;
    // Destructive ones last, after a separator, so a slip of the mouse lands on something safe.
    // One separator before each group, so Drop and Disable don't sit straight under Compile.
    for (int pass = 0; pass < 2; ++pass) {
        bool separated = false;
        for (const auto& a : list) {
            if (a.destructive != (pass == 1)) continue;
            if (!separated) {  // a group's first item: set it apart from what came before, if anything did
                if (!items.empty()) items.push_back(MenuItem::Separator());
                separated = true;
            }
            items.push_back({a.label, {}, false, true, [this, object, a] { ConfirmObjectAction(object, a); }});
        }
    }
}

void App::ConfirmObjectAction(const sqc::ObjectInfo& object, const actions::Action& action) {
    if (!Connected()) return;
    // An action that needs a value (a restart number, a new name) asks for it first, so the SQL
    // the confirmation shows is the SQL that runs.
    if (action.input != actions::InputKind::None) {
        Prompt(action.title, action.inputPrompt, action.inputInitial, L"", L"Next",
               [this, object, action, workspace = ws_->id](std::wstring value) {
                   if (!Connected() || ws_->id != workspace) return;
                   actions::Action a = action;
                   std::wstring error;
                   if (!actions::WithInput(a, value, CurrentDialect(), error)) {
                       ShowMessage(L"Can't use that", error);
                       return;
                   }
                   ConfirmObjectAction(object, a);
               });
        return;
    }
    // Issue #43: a count or CHECK TABLE changes nothing; its answer is what was asked for, so it
    // goes straight to a new editor tab.
    if (action.readOnly) {
        if (!action.statements.empty()) RunInNewTab(action.statements.front());
        return;
    }
    std::wstring sql;
    for (const auto& s : action.statements) sql += (sql.empty() ? L"" : L"\n") + s + L";";
    const bool production = current.environment == sqc::Environment::Production;
    const std::wstring where = production ? L"\n\nThis is " + current.name + L", a Production connection." : L"";
    const uint64_t workspace = ws_->id;
    Confirm(action.title, sql, action.button, action.destructive,
            [this, object, action, workspace] {
                // Only on the connection it was asked for: the SQL names that server's objects.
                if (!Connected() || ws_->id != workspace) return;
                if (current.environment == sqc::Environment::Production && settings.confirmProduction) {
                    std::wstring first = action.statements.empty() ? std::wstring() : action.statements.front();
                    Confirm(L"Run on Production?", L"This changes " + current.name + L", a Production connection.\n\n" + first,
                            L"Run", true, [this, object, action, workspace] {
                                if (Connected() && ws_->id == workspace) RunObjectAction(object, action);
                            });
                    return;
                }
                RunObjectAction(object, action);
            },
            L"Open in editor",
            [this, sql, object, id = action.id] {
                if (id == "design") designer_.open = false;  // issue #90: the SQL is in the editor now
                NewDocument(sql + L"\n", Widen(object.name.empty() ? object.schema : object.name));  // a schema's: its name
                Navigate(Page::Editor);
            });
    dialog_.monospace = true;  // the SQL is the point: show it as it will run (Ctrl+C copies just it)
    dialog_.note = action.effect + where;
    dialog_.tertiary = L"Cancel";

    // Issue #45: what uses it, read now rather than trusted from a tab loaded minutes ago, and
    // added to the note when it comes. The dialog opens at once; the list follows a moment later.
    usedByWait = {};
    if (action.listsUsedBy) {
        const auto tabs = sqc::DetailTabsFor(current.engine, object.type);
        if (std::find(tabs.begin(), tabs.end(), sqc::DetailTab::UsedBy) != tabs.end()) {
            usedByWait = {true, object, dialog_.title};
            dialog_.note += L"\n\nLooking up what uses it\u2026";
            session_->LoadDetail(object, sqc::DetailTab::UsedBy, 200);
        }
    }
}

bool App::DetailRowConstraint(const BrowsedDetail& d, sqc::DetailTab tab, int row, actions::ConstraintInfo& out) const {
    if (tab != sqc::DetailTab::Constraints && tab != sqc::DetailTab::Referential) return false;
    const auto& data = d.result.data;
    if (row < 0 || row >= static_cast<int>(data.rows.size()) || browsed.type != sqc::ObjectType::Table) return false;
    auto column = [&](const char* name) {
        for (size_t i = 0; i < data.columns.size(); ++i)
            if (data.columns[i].name == name) return static_cast<int>(i);
        return -1;
    };
    const sqc::Row& r = data.rows[row];
    auto cell = [&](int c) { return c >= 0 && c < static_cast<int>(r.size()) && !r[c].null ? r[c].text : std::string(); };
    out = {};
    out.name = cell(column("Constraint"));
    out.schema = browsed.schema;
    out.table = browsed.name;
    if (tab == sqc::DetailTab::Constraints) {
        out.kind = actions::ConstraintKindFromName(cell(column("Type")));
    } else {
        // A Referenced by row's key belongs to the other table, the one the row names.
        out.kind = actions::ConstraintKind::ForeignKey;
        if (cell(column("Direction")) == "Referenced by") {
            out.schema = cell(column("Schema"));
            out.table = cell(column("Table"));
        }
    }
    return !out.name.empty() && !out.schema.empty() && !out.table.empty();
}

void App::AddConstraintActions(std::vector<MenuItem>& items, const actions::ConstraintInfo& c) {
    if (!Connected()) return;
    // Run against the table, so the browser reloads it (its Constraints tab shows the new status).
    AddActionItems(items, {c.schema, c.table, sqc::ObjectType::Table, {}}, actions::ActionsForConstraint(current.engine, c));
}

bool App::DetailRowGrant(const BrowsedDetail& d, sqc::DetailTab tab, int row, actions::GrantInfo& out) const {
    const auto& data = d.result.data;
    if (tab != sqc::DetailTab::Grants || row < 0 || row >= static_cast<int>(data.rows.size()) || browsed.name.empty())
        return false;
    auto column = [&](const char* name) {
        for (size_t i = 0; i < data.columns.size(); ++i)
            if (data.columns[i].name == name) return static_cast<int>(i);
        return -1;
    };
    const sqc::Row& r = data.rows[row];
    auto cell = [&](int c) { return c >= 0 && c < static_cast<int>(r.size()) && !r[c].null ? r[c].text : std::string(); };
    out = {};
    out.object = browsed;
    out.grantee = cell(column("Grantee"));
    out.privilege = cell(column("Privilege"));
    out.scope = current.engine == sqc::EngineKind::Oracle ? cell(column("Column")) : cell(column("On"));
    return !out.grantee.empty() && !out.privilege.empty();
}

bool App::DetailRowSynonym(const BrowsedDetail& d, sqc::DetailTab tab, int row, actions::SynonymInfo& out) const {
    const auto& data = d.result.data;
    if (tab != sqc::DetailTab::Synonyms || row < 0 || row >= static_cast<int>(data.rows.size())) return false;
    int schema = -1, name = -1;
    for (size_t i = 0; i < data.columns.size(); ++i) {
        if (data.columns[i].name == "Schema") schema = static_cast<int>(i);
        if (data.columns[i].name == "Synonym") name = static_cast<int>(i);
    }
    const sqc::Row& r = data.rows[row];
    if (schema < 0 || name < 0 || r[schema].null || r[name].null) return false;
    out = {r[schema].text, r[name].text};
    return true;
}

void App::AddSchemaActions(std::vector<MenuItem>& items, const std::string& schema) {
    if (!Connected() || schema.empty()) return;
    const sqc::ObjectInfo target{schema, {}, sqc::ObjectType::Table, {}};
    std::vector<MenuItem> own;
    // Not SQL actions, but the schema's too: the whole DDL as a script, and its code into git.
    if (current.engine == sqc::EngineKind::Oracle)
        own.push_back({L"Generate DDL script", {}, false, true, [this, schema] { GenerateSchemaDdl(schema); }});
    if (current.engine != sqc::EngineKind::Sqlite)
        own.push_back({L"Export code and tables to git\u2026", {}, false, true, [this, schema] {
                           // The Database export page (issue #28), with only this schema ticked.
                           dbExport.schemas = {schema};
                           dbExport.schemasChosen = true;
                           Navigate(Page::Export);
                       }});
    const auto list = actions::ActionsForSchema(current.engine, schema);
    if (own.empty() && list.empty()) return;
    if (!items.empty()) items.push_back(MenuItem::Separator());
    for (auto& m : own) items.push_back(std::move(m));
    AddActionItems(items, target, list);
}

void App::ShowSchemaMenu(const std::string& schema) {
    std::vector<MenuItem> items;
    items.push_back({L"Show in schema browser", {}, false, true, [this, schema] {
                         browsedSchema = schema;
                         Navigate(Page::Schema);
                     }});
    items.push_back({L"Copy name", {}, false, true, [this, schema] {
                         SetClipboardText(sqc::QuoteIdentifier(Widen(schema), CurrentDialect()));
                     }});
    items.push_back({L"Create table\u2026", {}, false, true, [this, schema] {  // issue #90
                         OpenDesigner({schema, {}, sqc::ObjectType::Table, {}}, true);
                     }});
    items.push_back({L"Import a file into a new table\u2026", {}, false, true, [this, schema] { OpenImport(schema, nullptr); }});  // issue #91
    items.push_back({L"Compare with another schema\u2026", {}, false, true, [this, schema] { OpenCompare(schema); }});  // issue #95
    items.push_back({L"ER diagram\u2026", {}, false, true, [this, schema] { OpenDiagram(schema); }});  // issue #99
    AddSchemaActions(items, schema);
    ShowMenu(std::move(items));
}

void App::GenerateSchemaDdl(const std::string& schema) {
    if (!Connected() || current.engine != sqc::EngineKind::Oracle) return;
    schemaDdl = {nextDdlRequest_++, schema, ws_->id};
    // The metadata connection, like the browser: the editor's session stays free.
    session_->Query(schemaDdl.request, actions::SchemaDdlQuery(schema), 100000);
    objectActionNote = L"Generating the DDL of " + Widen(schema) + L"\u2026";
    objectActionNoteOk = true;
    Invalidate();
}

bool App::OnSchemaDdl(const sqc::SessionEvent& e) {
    if (schemaDdl.request == 0 || e.run != schemaDdl.request) return false;
    const SchemaDdlRequest req = schemaDdl;
    schemaDdl = {};
    if (ws_->id != req.workspace) return true;  // another connection since: its editor is not the place
    if (e.error) {
        objectActionNote = L"Generate DDL of " + Widen(req.schema) + L": failed";
        objectActionNoteOk = false;
        ShowMessage(L"Couldn't generate the DDL", Widen(e.message));
        return true;
    }
    std::vector<std::vector<std::string>> rows;
    for (const sqc::Row& r : e.rows) {
        std::vector<std::string> cells;
        for (const auto& c : r) cells.push_back(c.null ? std::string() : c.text);
        rows.push_back(std::move(cells));
    }
    NewDocument(actions::AssembleSchemaScript(req.schema, rows), Widen(req.schema) + L" DDL");
    Navigate(Page::Editor);
    objectActionNote = L"Generate DDL of " + Widen(req.schema) + L": done, " + std::to_wstring(rows.size()) + L" statements";
    objectActionNoteOk = true;
    Invalidate();
    return true;
}

void App::OnUsedByForDialog(const sqc::ObjectDetail& d) {
    usedByWait.waiting = false;
    if (!dialog_.open || dialog_.title != usedByWait.title) return;
    std::wstring& note = dialog_.note;
    const std::wstring looking = L"\n\nLooking up what uses it\u2026";
    if (const size_t at = note.rfind(looking); at != std::wstring::npos) note.erase(at);
    if (!d.error.empty()) {
        note += L"\n\nCouldn't read what uses it: " + Widen(d.error);
    } else if (d.rows.empty()) {
        note += L"\n\nNothing in the database uses it.";
    } else {
        std::wstring list;
        const size_t shown = std::min<size_t>(d.rows.size(), 12);
        for (size_t i = 0; i < shown; ++i) {
            const sqc::Row& r = d.rows[i];
            auto cell = [&](int c) {
                return c >= 0 && c < static_cast<int>(r.size()) && !r[c].null ? Widen(r[c].text) : std::wstring();
            };
            std::wstring item = d.schemaColumn >= 0 && cell(d.schemaColumn) != Widen(usedByWait.object.schema)
                                    ? cell(d.schemaColumn) + L"." + cell(d.nameColumn)
                                    : cell(d.nameColumn);
            if (const std::wstring t = cell(d.typeColumn); !t.empty()) item += L" (" + t + L")";
            list += (list.empty() ? L"" : L", ") + item;
        }
        if (d.rows.size() > shown) list += L" and " + std::to_wstring(d.rows.size() - shown) + L" more";
        note += L"\n\nUsed by " + std::to_wstring(d.rows.size()) + (d.rows.size() == 1 ? L" object: " : L" objects: ") +
                list + L". Each of them is invalidated by this.";
    }
    Invalidate();
}

void App::RunObjectAction(const sqc::ObjectInfo& object, const actions::Action& action) {
    if (!Connected()) return;
    if (action.resultInEditor && action.statements.size() == 1) {
        // OPTIMIZE / REPAIR / ANALYZE TABLE answer with a report: run where it can be read.
        RunInNewTab(action.statements.front());
        return;
    }
    if (session_->Busy() || objectAction.runId != 0) {
        ShowMessage(L"Already running", L"A statement is still running on this connection. Stop it (Ctrl+Break) or wait "
                                        L"for it to finish, then try again.");
        return;
    }
    objectAction = {};
    objectAction.object = object;
    objectAction.action = action;
    std::vector<std::string> utf8;
    for (const auto& s : action.statements) utf8.push_back(Narrow(s));
    sqc::RunOptions options;
    options.fetchLimit = 100;
    options.stopOnError = true;
    objectAction.runId = session_->Run(std::move(utf8), options);
    objectActionNote = action.title.substr(0, action.title.size() - 1) + L"\u2026";  // "Drop table X..."
    objectActionNoteOk = true;
    FileLog::Write(L"%s: %S on %S.%S", current.name.c_str(), action.id.c_str(), object.schema.c_str(), object.name.c_str());
    UpdateTimers();
    Invalidate();
}

bool App::OnObjectActionEvent(const sqc::SessionEvent& e) {
    if (objectAction.runId == 0 || e.run != objectAction.runId) return false;
    using T = sqc::SessionEvent::Type;
    ObjectActionRun& r = objectAction;
    if (e.type == T::StatementFinished) {
        const std::wstring sql =
            e.statement >= 0 && e.statement < static_cast<int>(r.action.statements.size()) ? r.action.statements[e.statement] : L"";
        sqc::HistoryEntry h;
        h.when = static_cast<int64_t>(std::time(nullptr));
        h.connection = current.name;
        h.sql = sql;
        h.seconds = e.elapsed;
        h.ok = !e.error;
        h.message = Widen(e.message);
        h.rows = e.affected;
        history.Add(h);
        ++historyRevision;
        if (e.error && r.error.empty()) {
            r.error = Widen(e.message);
            r.failedSql = sql;
        }
        return true;
    }
    if (e.type != T::RunFinished) return true;  // results and rows: an action shows none

    const sqc::ObjectInfo object = r.object;
    const actions::Action action = r.action;
    const std::wstring error = r.error, failedSql = r.failedSql;
    const bool cancelled = e.cancelled;
    objectAction = {};
    const std::wstring what = action.title.substr(0, action.title.size() - 1);  // "Drop table X"
    if (cancelled) {
        objectActionNote = what + L": cancelled";
        objectActionNoteOk = false;
    } else if (!error.empty()) {
        objectActionNote = what + L": failed";
        objectActionNoteOk = false;
        FileLog::Write(L"%s: %S failed: %s", current.name.c_str(), action.id.c_str(), error.c_str());
        std::wstring lowered = what;  // "Couldn't drop table X"
        if (!lowered.empty()) lowered[0] = static_cast<wchar_t>(towlower(lowered[0]));
        ShowMessage(L"Couldn't " + lowered, error + (failedSql.empty() ? L"" : L"\n\n" + failedSql));
    } else {
        objectActionNote = what + L": done";
        objectActionNoteOk = true;
        if (!action.followUp.empty()) RunInNewTab(action.followUp);  // issue #47: what is still invalid
    }
    if (action.id == "design") OnDesignApplied(error.empty() && !cancelled, failedSql);  // issue #90
    // Reload what it changed, whatever the outcome: a script may have got part way. An object
    // that is gone stops being shown rather than showing its last details.
    RefreshTree();
    const bool same = browsed.schema == object.schema && browsed.name == object.name && browsed.type == object.type;
    // Issue #42: an action on a row of the open object's tab (a trigger in its table's Triggers)
    // changed what that tab shows, so the open object reloads too, not only when it was the target.
    if (same && action.removesObject && error.empty() && !cancelled) {
        browsed = {};
        browsedLoaded = false;
        browsedDetails.clear();
    } else if (!browsed.name.empty() && (same || page == Page::Schema)) {
        ShowObject(browsed);  // navigates to the browser: only when it is the page in use, or was the target
    }
    Invalidate();
    return true;
}
