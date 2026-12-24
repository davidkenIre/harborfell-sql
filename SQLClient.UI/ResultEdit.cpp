// Editing a result's rows in the grid (issue #85). Edit (in the strip above the grid) checks
// that the rows can be traced back to a table - one table, its key in the result (sqc::edit) -
// and asks the server for the table's columns and keys. Then a double-click, Enter or F2 edits
// a cell, + Row adds one, Delete marks the selected rows. Save shows the statements and runs
// them in the tab's own session, followed by the query again: they join the tab's transaction,
// so Commit and Rollback apply, and on a Production connection StartRun asks first, as for any
// other change. Revert puts the rows back as fetched.
//
// While there are edits the rows must keep their places (the edits are kept by row number), so
// sort, filter and Fetch more are off until they are saved or reverted.

#include <algorithm>

#include "App.h"
#include "Text.h"
#include "ValueView.h"

using sqc::Narrow;
using sqc::Widen;

namespace {
uint64_t g_editRequest = 1000;  // Columns events for completion carry 0
}

void App::ToggleEditing(Document& d, ResultSet& rs) {
    ResultEdit& e = rs.edit;
    if (e.status == ResultEdit::Status::On) {
        if (e.Pending(rs.data) > 0) {
            ShowMessage(L"Unsaved edits", L"Save or revert the edits first.");
            return;
        }
        e.status = ResultEdit::Status::Off;
        return;
    }
    if (e.status == ResultEdit::Status::Checking) return;
    if (d.running || !Connected()) return;
    // The rows keep their places while edited: back to the order fetched, every row shown.
    if (rs.view.Active()) {
        rs.view.sortColumn = -1;
        rs.view.filter.clear();
        rs.filterText.clear();
        ApplyResultView(rs);
    }
    CheckEditTarget(rs, true);
}

// Which table the rows are of, and its key (issue #85): for editing, or for the value viewer
// to read one whole value (issue #97). The answer comes as a Columns event, to OnEditInfo.
bool App::CheckEditTarget(ResultSet& rs, bool forEdit) {
    ResultEdit& e = rs.edit;
    if (e.status == ResultEdit::Status::Checking || !Connected()) return false;
    sqc::complete::TableRef table;
    std::wstring why;
    if (rs.explain || !sqc::edit::SingleTable(rs.statement, CurrentDialect(), table, why)) {
        e.reason = rs.explain ? L"An explain plan is not a table's rows." : why;
        if (forEdit) e.status = ResultEdit::Status::ReadOnly;
        return false;
    }
    // The names as the server stores them: from the tree's lists, case aside. Not there (not
    // loaded yet): Oracle folds an unquoted name to upper case; the others keep it as written.
    sqc::ObjectInfo o;
    o.type = sqc::ObjectType::Table;
    const std::wstring schema = table.schema.empty() ? schemaName : table.schema;
    const bool oracle = CurrentDialect() == sqc::Dialect::Oracle;
    auto upper = [](std::wstring s) {
        for (auto& c : s) c = static_cast<wchar_t>(towupper(c));
        return s;
    };
    o.schema = Narrow(oracle && !table.schema.empty() ? upper(schema) : schema);
    o.name = Narrow(oracle ? upper(table.name) : table.name);
    for (const auto& n : schemas) {
        if (_wcsicmp(Widen(n.name).c_str(), schema.c_str()) != 0) continue;
        o.schema = n.name;
        for (const auto& obj : n.objects)
            if (_wcsicmp(Widen(obj.name).c_str(), table.name.c_str()) == 0 &&
                (obj.type == sqc::ObjectType::Table || obj.type == sqc::ObjectType::View))
                o = obj;
    }
    e.status = ResultEdit::Status::Checking;
    e.forEdit = forEdit;
    e.request = ++g_editRequest;
    e.target = {};
    e.targetReady = false;
    e.target.table = QualifiedName(o);
    session_->LoadEditInfo(o, e.request);
    return true;
}

void App::OnEditInfo(const sqc::SessionEvent& ev) {
    for (auto& d : docs)
        for (auto& rsp : d->results) {
            ResultSet& rs = *rsp;
            if (rs.edit.status != ResultEdit::Status::Checking || rs.edit.request != ev.run) continue;
            ResultEdit& e = rs.edit;
            bool ok = false;
            if (ev.error || ev.tableColumns.empty()) {
                e.reason = ev.error ? L"Couldn't read the table's columns: " + Widen(ev.message)
                                    : L"Couldn't find the table " + e.target.table + L".";
            } else {
                std::wstring why;
                const std::wstring table = e.target.table;
                ok = sqc::edit::MakeTarget(rs.data, table, ev.tableColumns, ev.indexes, CurrentDialect(), e.target, why);
                if (!ok) e.reason = why;
            }
            e.targetReady = ok;
            if (!e.forEdit) {  // for the value viewer (issue #97): editing stays off
                e.status = ResultEdit::Status::Off;
                ViewerTargetChecked(rs);
                continue;
            }
            if (!ok) {
                e.status = ResultEdit::Status::ReadOnly;
                continue;
            }
            e.status = ResultEdit::Status::On;
            e.fetchedRows = rs.data.rows.size();
            e.originals.clear();
            e.deleted.clear();
        }
    Invalidate();
}

void App::BeginCellEdit(ResultSet& rs, int row, int col) {
    ResultEdit& e = rs.edit;
    if (e.status != ResultEdit::Status::On || row < 0 || col < 0 || row >= static_cast<int>(rs.data.rows.size())) return;
    if (col >= static_cast<int>(e.target.columns.size()) || e.target.columns[col].empty()) {
        return;
    }
    const sqc::Cell& cell = rs.data.rows[row][col];
    if (cell.binary && cell.truncated) {
        // Only the start of it is here (issue #97): the viewer reads the whole, and loads a file.
        OpenValueViewer(ActiveDoc(), rs, row, col);
        return;
    }
    e.row = row;
    e.col = col;
    e.text = cell.null ? L"" : Widen(cell.text);
    e.box = TextBoxState{};
    e.box.caret = e.box.anchor = e.text.size();
    e.box.anchor = 0;  // all selected: typing replaces it, as in a spreadsheet
    ui.ClaimFocus(MakeId("result.celledit", reinterpret_cast<uintptr_t>(&rs)));
}

void App::FinishCellEdit(ResultSet& rs, bool keep, bool setNull) {
    ResultEdit& e = rs.edit;
    if (e.row < 0) return;
    const int row = e.row, col = e.col;
    e.row = e.col = -1;
    ui.ClaimFocus(MakeId("grid", reinterpret_cast<uintptr_t>(&rs)));
    if (!keep || row >= static_cast<int>(rs.data.rows.size())) return;
    const sqc::Cell& cell = rs.data.rows[row][col];
    // An empty box over a NULL stays NULL: otherwise stepping through a new row with Tab would
    // fill it with '' (which an INTEGER PRIMARY KEY, or a NOT NULL with a default, refuses).
    // An empty string over a NULL is rare; type one and Ctrl+0 is still there for the reverse.
    sqc::Cell now = setNull || (e.text.empty() && cell.null) ? sqc::Cell{"", true} : sqc::Cell{Narrow(e.text), false};
    if (!now.null && BinaryColumn(rs, col)) {
        // Bytes are typed as hex, as the grid shows them (issue #97).
        std::string bytes;
        if (!sqc::value::ParseHex(now.text, bytes)) {
            ShowMessage(L"Not hex", L"This column holds bytes: type them as hex, such as 0x48656C6C6F, or load a file from the value viewer.");
            return;
        }
        now = sqc::Cell{"0x" + sqc::value::ToHex(bytes), false, true, false, bytes.size()};
    }
    SetEditedCell(rs, row, col, std::move(now));
}

bool BinaryColumn(const ResultSet& rs, int col) {
    if (col < 0 || static_cast<size_t>(col) >= rs.data.columns.size()) return false;
    std::string type = rs.data.columns[col].type;
    for (auto& c : type) c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    if (type.find("BLOB") != std::string::npos || type.find("BINARY") != std::string::npos || type == "RAW" ||
        type == "LONG RAW" || type.find("BYTEA") != std::string::npos)
        return true;
    for (const auto& r : rs.data.rows)
        if (static_cast<size_t>(col) < r.size() && !r[col].null) return r[col].binary;
    return false;
}

// One cell's new value, kept as an edit: the fetched value is remembered the first time, and
// an edit back to it is no edit (an added row's cells stay "set").
void App::SetEditedCell(ResultSet& rs, int row, int col, sqc::Cell now) {
    ResultEdit& e = rs.edit;
    if (row < 0 || row >= static_cast<int>(rs.data.rows.size()) || col < 0) return;
    sqc::Cell& cell = rs.data.rows[row][col];
    if (now.null == cell.null && now.text == cell.text) return;
    const auto key = std::make_pair(row, col);
    if (!e.originals.count(key)) e.originals[key] = cell;
    cell = now;
    // Typed back to what was fetched: no longer an edit (an added row's cells stay "set").
    const sqc::Cell& was = e.originals[key];
    if (static_cast<size_t>(row) < e.fetchedRows && was.null == cell.null && was.text == cell.text) e.originals.erase(key);
}

void App::AddEditRow(ResultSet& rs) {
    ResultEdit& e = rs.edit;
    if (e.status != ResultEdit::Status::On) return;
    rs.data.rows.push_back(sqc::Row(rs.data.columns.size(), sqc::Cell{"", true}));
    rs.grid.curRow = rs.grid.ancRow = static_cast<int>(rs.data.rows.size()) - 1;
    rs.grid.curCol = rs.grid.ancCol = 0;
    for (size_t c = 0; c < e.target.columns.size(); ++c)
        if (!e.target.columns[c].empty()) {
            rs.grid.curCol = rs.grid.ancCol = static_cast<int>(c);
            break;
        }
    rs.grid.scrollY = 1e9f;  // the grid clamps it: the new row in view
    BeginCellEdit(rs, rs.grid.curRow, rs.grid.curCol);
}

void App::DeleteEditRows(ResultSet& rs) {
    ResultEdit& e = rs.edit;
    if (e.status != ResultEdit::Status::On) return;
    const sqc::CellRange sel = GridSelection(rs.grid, rs.data);
    if (sel.Empty()) return;
    // Rows added here and not saved simply go; fetched rows are marked, and Delete again unmarks.
    for (int r = sel.row1; r >= sel.row0; --r) {
        if (static_cast<size_t>(r) >= e.fetchedRows) {
            rs.data.rows.erase(rs.data.rows.begin() + r);
            std::map<std::pair<int, int>, sqc::Cell> kept;
            for (auto& [k, v] : e.originals)
                if (k.first != r) kept[{k.first > r ? k.first - 1 : k.first, k.second}] = v;
            e.originals = std::move(kept);
        } else if (e.deleted.count(r)) {
            e.deleted.erase(r);
        } else {
            e.deleted.insert(r);
        }
    }
}

void App::RevertEdits(ResultSet& rs) {
    ResultEdit& e = rs.edit;
    for (auto& [k, v] : e.originals)
        if (static_cast<size_t>(k.first) < e.fetchedRows && k.first < static_cast<int>(rs.data.rows.size()))
            rs.data.rows[k.first][k.second] = v;
    if (rs.data.rows.size() > e.fetchedRows) rs.data.rows.resize(e.fetchedRows);
    e.originals.clear();
    e.deleted.clear();
    e.row = e.col = -1;
}

void App::SaveEdits(Document& d, ResultSet& rs) {
    ResultEdit& e = rs.edit;
    if (e.status != ResultEdit::Status::On || e.Pending(rs.data) == 0) return;
    using sqc::edit::Change;
    std::vector<Change> changes;
    const size_t cols = rs.data.columns.size();
    auto originalRow = [&](int r) {
        sqc::Row row = rs.data.rows[r];
        for (size_t c = 0; c < cols; ++c)
            if (auto it = e.originals.find({r, static_cast<int>(c)}); it != e.originals.end()) row[c] = it->second;
        return row;
    };
    for (int r = 0; r < static_cast<int>(rs.data.rows.size()); ++r) {
        const bool added = static_cast<size_t>(r) >= e.fetchedRows;
        Change ch;
        ch.set.assign(cols, false);
        bool any = false;
        for (size_t c = 0; c < cols; ++c)
            if (e.originals.count({r, static_cast<int>(c)})) ch.set[c] = any = true;
        if (e.deleted.count(r)) {
            ch.kind = Change::Kind::Delete;
            ch.original = originalRow(r);
        } else if (added) {
            ch.kind = Change::Kind::Insert;
            ch.values = rs.data.rows[r];
        } else if (any) {
            ch.kind = Change::Kind::Update;
            ch.original = originalRow(r);
            ch.values = rs.data.rows[r];
        } else {
            continue;
        }
        changes.push_back(std::move(ch));
    }
    std::vector<std::wstring> statements = sqc::edit::Statements(e.target, changes, CurrentDialect());
    if (statements.empty()) return;
    std::wstring preview;
    // Each cut short: a file loaded into a cell (issue #97) is a hex literal of megabytes.
    for (size_t i = 0; i < statements.size() && i < 12; ++i)
        preview += (statements[i].size() > 300 ? statements[i].substr(0, 300) + L"\u2026" : statements[i]) + L";\n";
    if (statements.size() > 12) preview += L"\u2026and " + std::to_wstring(statements.size() - 12) + L" more.\n";
    const std::wstring query = rs.statement;
    const bool requery = d.runBinds.empty() || std::all_of(d.runBinds.begin(), d.runBinds.end(), [](const auto& b) { return b.empty(); });
    Document* target = &d;
    const ResultSet* source = &rs;
    Confirm(statements.size() == 1 ? L"Save 1 change?" : L"Save " + std::to_wstring(statements.size()) + L" changes?",
            preview + L"\nThey run in this tab's transaction" +
                (requery ? L", then the query runs again to show the rows as saved." : L".") +
                L" Commit makes them permanent; Rollback undoes them.",
            L"Save", false, [this, target, source, statements, query, requery]() mutable {
                for (auto& doc : docs)
                    if (doc.get() == target) {
                        for (const auto& r : target->results)
                            if (r.get() == source) {
                                target->unsavedEdits = std::make_unique<ResultSet>(*r);
                                target->unsavedEdits->grid.mark = nullptr;
                            }
                        if (requery) {
                            statements.push_back(query);
                            target->editWhenRun = true;  // still editing, on the rows as saved
                        }
                        StartRun(*target, std::move(statements), false);
                    }
            });
}

void App::EditTableData(const sqc::ObjectInfo& object) {
    Document& d = NewDocument(sqc::TopRowsQuery(QualifiedName(object), std::min(settings.fetchLimit, 1000), CurrentDialect()));
    d.editWhenRun = true;
    Navigate(Page::Editor);
    StartRun(d, {d.buffer.GetText()}, false);
}

// The edit box over the cell being edited: Enter keeps the value, Escape drops it, Tab keeps
// it and moves to the next column; clicking away keeps it.
void PaintCellEditor(App& app, Document& d, ResultSet& rs) {
    (void)d;
    ResultEdit& e = rs.edit;
    if (e.row < 0) return;
    Ui& ui = app.ui;
    if (rs.grid.curRow != e.row || rs.grid.curCol != e.col || RectWidth(rs.grid.cursorCell) <= 0) {
        app.FinishCellEdit(rs, true);  // moved off it, or scrolled it away
        return;
    }
    const Id id = MakeId("result.celledit", reinterpret_cast<uintptr_t>(&rs));
    const Rect cell = rs.grid.cursorCell;
    const Rect r = D2D1::RectF(cell.left, cell.top, std::max(cell.right, cell.left + 160), cell.bottom);
    ui.Fill(r, app.theme.grid);  // the box is see-through: the value behind it must not show
    ui.TextBox(id, r, e.text, e.box, L"NULL");
    if (!ui.IsFocused(id)) {
        app.FinishCellEdit(rs, true);
        return;
    }
    for (UINT key : ui.in.keys) {
        if (key == VK_RETURN) {
            app.FinishCellEdit(rs, true);
            return;
        }
        if (key == VK_ESCAPE) {
            app.FinishCellEdit(rs, false);
            return;
        }
        if (key == VK_TAB) {
            const int next = rs.grid.curCol + 1;
            app.FinishCellEdit(rs, true);
            if (next < static_cast<int>(rs.data.columns.size())) {
                rs.grid.curCol = rs.grid.ancCol = next;
                app.BeginCellEdit(rs, rs.grid.curRow, next);
            }
            return;
        }
        if (key == '0' && ui.in.ctrl) {  // Ctrl+0: NULL, as in SQL Developer
            app.FinishCellEdit(rs, true, true);
            return;
        }
    }
}
