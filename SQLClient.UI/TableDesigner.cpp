// The table designer (issue #90): create a table, or change one, on tabs - columns, keys and
// indexes, foreign keys, checks - and see the DDL before it runs.
//
// The DDL is made by sqc::design (Core, tested against SQLite and Oracle) and run as an object
// action (issue #41): the same confirmation with the SQL in full, Open in editor, the
// Production prompt, history and the tree reloading afterwards. The designer stays open until
// the change has gone through, so a server's refusal can be fixed and tried again.
//
// For a table that is there, the designer reads the catalog the way the browser does - its
// columns and indexes (as Edit data does, issue #85), and with catalog queries of its own its
// foreign keys and checks, and on SQLite its CREATE TABLE and triggers, which a rebuild must
// keep. Until all of it has come, nothing can be reviewed: a change made from half a picture
// could drop what was not shown.

#include <algorithm>

#include "App.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace design = sqc::design;
namespace actions = sqc::actions;

namespace {

uint64_t g_designRequest = 950000;  // above the import dialog's
constexpr float kRowH = 38;

}  // namespace


void App::OpenDesigner(const sqc::ObjectInfo& object, bool creating) {
    if (!Connected()) return;  // SQL Server too since issue #119
    DesignerDialog& g = designer_;
    g = DesignerDialog{};
    g.open = true;
    g.workspace = ws_->id;
    g.creating = creating;
    g.object = object;
    g.openedAt = ui.now;
    g.before.schema = object.schema;
    if (creating) {
        // A start: a key column, as most tables have.
        DesignerDialog::ColumnRow id;
        id.name = CurrentDialect() == sqc::Dialect::Oracle ? L"ID" : L"id";
        id.type = CurrentDialect() == sqc::Dialect::Oracle      ? L"NUMBER(10)"
                  : CurrentDialect() == sqc::Dialect::MySql     ? L"INT"
                  : CurrentDialect() == sqc::Dialect::SqlServer ? L"int"
                                                                : L"INTEGER";
        id.nullable = false;
        id.key = true;
        g.columns.push_back(std::move(id));
        return;
    }
    g.tableName = Widen(object.name);
    g.before.name = object.name;
    const sqc::Dialect d = CurrentDialect();
    g.columnsRequest = g_designRequest++;
    session_->LoadEditInfo(object, g.columnsRequest);
    g.fkRequest = g_designRequest++;
    session_->Query(g.fkRequest, design::ForeignKeysQuery(object.schema, object.name, d));
    g.loading = 2;
    if (d == sqc::Dialect::Sqlite) {
        g.extrasRequest = g_designRequest++;
        session_->Query(g.extrasRequest, design::SqliteExtrasQuery(object.schema, object.name));
        ++g.loading;
    } else {
        g.checkRequest = g_designRequest++;
        session_->Query(g.checkRequest, design::ChecksQuery(object.schema, object.name, d));
        ++g.loading;
    }
    if (const std::string q = design::TableCommentQuery(object.schema, object.name, d); !q.empty()) {  // issue #127
        g.commentRequest = g_designRequest++;
        session_->Query(g.commentRequest, q);
        ++g.loading;
    }
    Invalidate();
}

bool App::DesignerValid() const { return designer_.open && ws_->id == designer_.workspace && Connected(); }

// The catalog's answers, in whatever order they come; the rows are made when the last is in.
bool App::OnDesignerCatalog(const sqc::SessionEvent& e) {
    DesignerDialog& g = designer_;
    if (!g.open || e.run == 0) return false;
    const sqc::Dialect d = CurrentDialect();
    if (e.run == g.columnsRequest) {
        g.columnsRequest = 0;
        if (e.error) {
            g.loadError = L"The table's columns could not be read: " + Widen(e.message);
        } else {
            const auto fks = g.before.foreignKeys;
            const auto checks = g.before.checks;
            const auto triggers = g.before.triggers;
            const std::string options = g.before.options, unsupported = g.before.unsupported, comment = g.before.comment;
            g.before = design::FromCatalog(g.object, e.tableColumns, e.indexes, d);
            g.before.comment = comment;  // the comment query may have answered first
            g.before.foreignKeys = fks;
            g.before.checks = checks;
            g.before.triggers = triggers;
            g.before.options = options;
            g.before.unsupported = unsupported;
        }
    } else if (e.run == g.fkRequest) {
        g.fkRequest = 0;
        if (e.error)
            g.loadError = L"The table's foreign keys could not be read: " + Widen(e.message);
        else
            design::ReadForeignKeys(g.before, e.rows, d);
    } else if (e.run == g.checkRequest) {
        g.checkRequest = 0;
        // A server too old for CHECK_CONSTRAINTS has no checks to lose: changes leave them be.
        if (e.error)
            g.checksNote = L"Checks could not be read (" + Widen(e.message) + L"); changes here leave them as they are.";
        else
            design::ReadChecks(g.before, e.rows, d);
    } else if (e.run == g.commentRequest) {
        g.commentRequest = 0;
        if (e.error)
            g.loadError = L"The table's comment could not be read: " + Widen(e.message);
        else
            design::ReadTableComment(g.before, e.rows);
    } else if (e.run == g.extrasRequest) {
        g.extrasRequest = 0;
        if (e.error)
            g.loadError = L"The table's definition could not be read: " + Widen(e.message);
        else
            design::ReadSqliteExtras(g.before, e.rows);
    } else {
        return false;
    }
    if (--g.loading == 0 && g.loadError.empty()) {
        // The rows, from the table as loaded.
        g.comment = Widen(g.before.comment);
        for (const auto& c : g.before.columns) {
            DesignerDialog::ColumnRow r;
            r.name = Widen(c.name);
            r.type = Widen(c.type);
            r.def = Widen(c.defaultValue);
            r.comment = Widen(c.comment);
            r.nullable = c.nullable;
            r.key = c.key;
            r.original = c.original;
            r.extra = c.extra;
            g.columns.push_back(std::move(r));
        }
        for (const auto& i : g.before.indexes) {
            DesignerDialog::IndexRow r;
            r.name = Widen(i.name);
            r.columns = Widen(i.columns);
            r.unique = i.unique;
            r.constraint = i.constraint;
            r.original = i.original;
            g.indexes.push_back(std::move(r));
        }
        for (const auto& f : g.before.foreignKeys) {
            DesignerDialog::ForeignKeyRow r;
            r.name = Widen(f.name);
            r.columns = Widen(f.columns);
            r.refTable = Widen(f.refTable);
            r.refColumns = Widen(f.refColumns);
            r.onDelete = f.onDelete;
            r.original = f.original;
            g.foreignKeys.push_back(std::move(r));
        }
        for (const auto& c : g.before.checks) {
            DesignerDialog::CheckRow r;
            r.name = Widen(c.name);
            r.expression = Widen(c.expression);
            r.original = c.original;
            r.loaded = c.loaded;
            g.checks.push_back(std::move(r));
        }
    }
    Invalidate();
    return true;
}

// The table as the rows have it now.
design::Table App::DesignerTable() const {
    const DesignerDialog& g = designer_;
    design::Table t = g.before;  // keeps the schema, the key's name, and SQLite's triggers and options
    t.name = Narrow(g.tableName);
    t.comment = Narrow(g.comment);
    t.columns.clear();
    for (const auto& r : g.columns) {
        design::Column c;
        c.name = Narrow(r.name);
        c.type = Narrow(r.type);
        c.defaultValue = Narrow(r.def);
        c.comment = Narrow(r.comment);
        c.nullable = r.nullable;
        c.key = r.key;
        c.original = r.original;
        c.extra = r.extra;
        t.columns.push_back(std::move(c));
    }
    t.indexes.clear();
    for (const auto& r : g.indexes) t.indexes.push_back({Narrow(r.name), Narrow(r.columns), r.unique, r.constraint, r.original});
    t.foreignKeys.clear();
    for (const auto& r : g.foreignKeys)
        t.foreignKeys.push_back({Narrow(r.name), Narrow(r.columns), Narrow(r.refTable), Narrow(r.refColumns), r.onDelete, r.original});
    // Checks the server would not show stay as they were: the design leaves them out of both sides.
    t.checks.clear();
    for (const auto& r : g.checks) t.checks.push_back({Narrow(r.name), Narrow(r.expression), r.original, r.loaded});
    return t;
}

design::Script App::DesignerScript() const {
    const DesignerDialog& g = designer_;
    const design::Table t = DesignerTable();
    if (g.creating) return design::Create(t, CurrentDialect());
    if (g.loading > 0) return {{}, false, false, "Reading the table\u2026", {}};
    if (!g.loadError.empty()) return {{}, false, false, Narrow(g.loadError), {}};
    return design::Alter(g.before, t, CurrentDialect());
}

void App::ReviewDesign() {
    DesignerDialog& g = designer_;
    if (!DesignerValid()) return;
    const design::Script s = DesignerScript();
    if (!s.error.empty()) {
        ShowMessage(g.creating ? L"Can't create the table yet" : L"Can't change the table yet", Widen(s.error));
        return;
    }
    if (s.outsideTransaction && pendingChanges) {
        ShowMessage(L"Commit or roll back first",
                    L"SQLite has to rebuild this table, which switches foreign keys off - possible only with no transaction open - and "
                    L"commits. There are uncommitted changes on this connection: Commit or Rollback them, then review again.");
        return;
    }
    const design::Table t = DesignerTable();
    actions::Action a;
    a.id = "design";
    const std::wstring name = QualifiedName({t.schema, t.name, sqc::ObjectType::Table, {}});
    a.title = g.creating ? L"Create table " + Widen(t.name) + L"?" : L"Change table " + Widen(g.before.name) + L"?";
    a.button = g.creating ? L"Create table" : L"Apply changes";
    for (const auto& st : s.statements) a.statements.push_back(Widen(st));
    std::wstring effect = g.creating ? L"Creates " + name + L"." : L"Changes " + QualifiedName(g.object) + L" as designed.";
    for (const auto& n : s.notes) effect += L"\n\n" + Widen(n);
    // A column dropped takes its values with it.
    size_t dropped = 0;
    if (!g.creating)
        for (const auto& b : g.before.columns)
            if (std::none_of(g.columns.begin(), g.columns.end(), [&](const DesignerDialog::ColumnRow& r) { return r.original == b.name; })) ++dropped;
    if (dropped) {
        effect += L"\n\nIt drops " + std::to_wstring(dropped) + (dropped == 1 ? L" column and its values." : L" columns and their values.");
        a.destructive = true;
    }
    a.effect = effect;
    g.awaiting = true;
    g.awaitingRebuild = s.outsideTransaction;
    ConfirmObjectAction(g.creating ? sqc::ObjectInfo{t.schema, t.name, sqc::ObjectType::Table, {}} : g.object, a);
}

// After the action ran (ObjectActions.cpp): done, the designer closes; refused, it stays, so the
// design can be fixed. A SQLite rebuild that failed past its BEGIN has foreign keys off and a
// transaction open: roll it back - nothing else was pending, ReviewDesign saw to that - and
// switch them on again.
void App::OnDesignApplied(bool ok, const std::wstring& failedSql) {
    DesignerDialog& g = designer_;
    if (!g.awaiting) return;
    g.awaiting = false;
    if (ok) {
        g.open = false;
        ui.focus = 0;
        return;
    }
    if (g.awaitingRebuild && Connected() && failedSql != L"PRAGMA foreign_keys = OFF" && failedSql != L"BEGIN") {
        session_->Rollback();
        session_->Run({"PRAGMA foreign_keys = ON"}, {});
    }
}

bool App::DesignerKey(UINT key) {
    if (key == VK_ESCAPE) {
        designer_.open = false;
        ui.focus = 0;
        return true;
    }
    return false;
}

void App::PaintDesigner(float w, float h) {
    DesignerDialog& g = designer_;
    if (!DesignerValid()) {
        g.open = false;
        return;
    }
    const Theme& t = theme;
    const sqc::Dialect dialect = CurrentDialect();
    const bool sqlite = dialect == sqc::Dialect::Sqlite;
    const float age = static_cast<float>(ui.now - g.openedAt);
    const float a = std::clamp(age / 0.15f, 0.0f, 1.0f);
    if (a < 1) ui.RequestAnimationFrame();
    ui.Fill(D2D1::RectF(0, 0, w, h), WithAlpha(t.overlay, t.overlay.a * a));
    const float dw = std::min(1120.0f, w - 48), dh = std::min(800.0f, h - 48);
    const Rect d = MakeRect(std::round((w - dw) / 2), std::round((h - dh) / 2 + (1 - a) * 12), dw, dh);
    const float footerH = 72;
    for (int i = 1; i <= 6; ++i)
        ui.FillRound(Inflate(D2D1::RectF(d.left, d.top + 4, d.right, d.bottom + 4), i * 2.5f, i * 2.5f), 8 + i * 2.5f,
                     Rgb(0x000000, 0.035f * a));
    ui.FillRound(d, 8, WithAlpha(t.dialog, a));
    ui.PushClip(D2D1::RectF(d.left, d.bottom - footerH, d.right, d.bottom));
    ui.FillRound(d, 8, WithAlpha(t.dialogFooter, a));
    ui.PopClip();
    ui.Line(d.left, d.bottom - footerH, d.right, d.bottom - footerH, t.divider);
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);
    const float L = d.left + 24, R = d.right - 24;

    ui.Text(g.creating ? L"Create table" : L"Design " + QualifiedName(g.object), D2D1::RectF(L, d.top + 18, R, d.top + 46), Font::Subtitle,
            t.text);
    float y = d.top + 58;
    const bool ready = g.creating || (g.loading == 0 && g.loadError.empty());

    // Name and comment.
    ui.Text(L"Name", D2D1::RectF(L, y + 6, L + 50, y + 28), Font::Body, t.textSecondary);
    if (g.creating && !(sqlite && g.object.schema == "main")) {
        const std::wstring prefix = sqc::QuoteIdentifier(Widen(g.object.schema), dialect) + L".";
        const float pw = ui.Measure(prefix, Font::Body) + 6;
        ui.Text(prefix, D2D1::RectF(L + 50, y + 6, L + 50 + pw, y + 28), Font::Body, t.textTertiary);
        ui.TextBox(MakeId("design.name"), MakeRect(L + 50 + pw, y, 280, 32), g.tableName, g.nameBox, L"table name");
    } else {
        ui.TextBox(MakeId("design.name"), MakeRect(L + 50, y, 300, 32), g.tableName, g.nameBox, L"table name");
    }
    if (!sqlite) {
        const float cx = L + 450;
        ui.Text(L"Comment", D2D1::RectF(cx, y + 6, cx + 72, y + 28), Font::Body, t.textSecondary);
        ui.TextBox(MakeId("design.comment"), D2D1::RectF(cx + 72, y, R, y + 32), g.comment, g.commentBox, L"what the table holds");
    }
    y += 46;

    // The tabs, and Add for the one shown.
    const std::wstring tab0 = L"Columns (" + std::to_wstring(g.columns.size()) + L")";
    const std::wstring tab1 = L"Keys and indexes (" + std::to_wstring(g.indexes.size()) + L")";
    const std::wstring tab2 = L"Foreign keys (" + std::to_wstring(g.foreignKeys.size()) + L")";
    const std::wstring tab3 = L"Checks (" + std::to_wstring(g.checks.size()) + L")";
    const std::wstring_view tabs[] = {tab0, tab1, tab2, tab3};
    const int picked = ui.Segmented(MakeId("design.tabs"), MakeRect(L, y, 640, 32), tabs, g.tab);
    if (picked >= 0 && picked != g.tab) {
        g.tab = picked;
        g.scroll = 0;
    }
    static const wchar_t* addLabels[] = {L"Add column", L"Add index", L"Add foreign key", L"Add check"};
    if (ui.Button(MakeId("design.add"), MakeRect(R - 170, y, 170, 32), addLabels[g.tab], L'\uE710', ButtonStyle::Standard, ready)) {
        switch (g.tab) {
            case 0: {
                DesignerDialog::ColumnRow r;
                r.type = dialect == sqc::Dialect::Oracle ? L"VARCHAR2(100)" : sqlite ? L"TEXT" : L"VARCHAR(100)";
                g.columns.push_back(std::move(r));
                break;
            }
            case 1: g.indexes.push_back({}); break;
            case 2: g.foreignKeys.push_back({}); break;
            default: g.checks.push_back({}); break;
        }
        g.scroll = 1e6f;  // to the new row
    }
    y += 44;

    // The rows.
    const Rect lr = D2D1::RectF(L, y, R, d.bottom - footerH - 14);
    ui.FillRound(lr, 4, t.card);
    ui.StrokeRound(Inflate(lr, -0.5f, -0.5f), 4, t.cardStroke);
    const float headerH = 28;
    const Rect inner = D2D1::RectF(lr.left, lr.top + headerH + 1, lr.right - 12, lr.bottom - 2);
    const float W = RectWidth(inner) - 28 - 40;  // less the padding and the remove button
    const float x0 = inner.left + 14;
    struct Col {
        const wchar_t* title;
        float width;
    };
    std::vector<Col> cols;
    switch (g.tab) {
        case 0:
            cols = {{L"Key", 54}, {L"Name", W * 0.2f}, {L"Type", W * 0.17f}, {L"Null", 54}, {L"Default", W * 0.18f}};
            if (!sqlite) cols.push_back({L"Comment", W - 108 - W * 0.55f});
            break;
        case 1: cols = {{L"Name", W * 0.3f}, {L"Columns", W * 0.5f}, {L"Unique", 80}}; break;
        case 2: cols = {{L"Name", W * 0.18f}, {L"Columns", W * 0.2f}, {L"References", W * 0.2f}, {L"Its columns", W * 0.2f}, {L"On delete", W * 0.17f}}; break;
        default: cols = {{L"Name", W * 0.25f}, {L"Condition", W * 0.72f}}; break;
    }
    float hx = x0;
    for (const auto& c : cols) {
        ui.Text(c.title, D2D1::RectF(hx, lr.top + 6, hx + c.width - 8, lr.top + 24), Font::CaptionStrong, t.textSecondary);
        hx += c.width;
    }
    ui.Line(lr.left, lr.top + headerH, lr.right, lr.top + headerH, t.divider);
    float extraTop = 0;  // the keys tab starts with the primary key
    if (g.tab == 1) extraTop = kRowH;
    const size_t count = g.tab == 0 ? g.columns.size() : g.tab == 1 ? g.indexes.size() : g.tab == 2 ? g.foreignKeys.size() : g.checks.size();
    const float contentH = extraTop + count * kRowH + 8;
    if (ui.Hovered(MakeId("design.list"), inner)) g.scroll -= ui.in.wheel * kRowH * 2;
    g.scroll = std::clamp(g.scroll, 0.0f, std::max(0.0f, contentH - RectHeight(inner)));
    ui.PushClip(inner);
    if (!ready) {
        ui.Text(!g.loadError.empty() ? g.loadError : L"Reading the table\u2026", Inflate(inner, -14, -10), Font::Body,
                !g.loadError.empty() ? t.danger : t.textTertiary);
    } else {
        if (g.tab == 1) {
            std::wstring keys;
            for (const auto& c : g.columns)
                if (c.key) keys += (keys.empty() ? L"" : L", ") + c.name;
            const float ry = inner.top + 4 - g.scroll;
            ui.Text(L"Primary key:  " + (keys.empty() ? std::wstring(L"none") : keys) + L"   (switch Key on the Columns tab)",
                    D2D1::RectF(x0, ry + 8, inner.right - 14, ry + 30), Font::Body, keys.empty() ? t.textTertiary : t.text);
        }
        size_t remove = static_cast<size_t>(-1);
        for (size_t i = 0; i < count; ++i) {
            const float ry = inner.top + 4 + extraTop + i * kRowH - g.scroll;
            if (ry + kRowH < inner.top || ry > inner.bottom) continue;
            const uint64_t salt = i;
            float x = x0;
            auto box = [&](const char* key, float width, std::wstring& text, TextBoxState& st, const wchar_t* hint) {
                ui.TextBox(MakeId(key, salt), MakeRect(x, ry + 2, width - 10, 32), text, st, hint);
                x += width;
            };
            switch (g.tab) {
                case 0: {
                    auto& r = g.columns[i];
                    bool key = r.key;
                    if (ui.Toggle(MakeId("design.key", salt), MakeRect(x, ry + 3, 44, 30), key)) {
                        r.key = key;
                        if (key) r.nullable = false;  // a key is never NULL
                    }
                    x += cols[0].width;
                    box("design.cname", cols[1].width, r.name, r.nameBox, L"name");
                    box("design.ctype", cols[2].width, r.type, r.typeBox, L"type");
                    bool nullable = r.nullable;
                    if (ui.Toggle(MakeId("design.null", salt), MakeRect(x, ry + 3, 44, 30), nullable) && !r.key) r.nullable = nullable;
                    x += cols[3].width;
                    box("design.cdef", cols[4].width, r.def, r.defBox, L"none");
                    if (!sqlite) box("design.ccomment", cols[5].width, r.comment, r.commentBox, L"");
                    break;
                }
                case 1: {
                    auto& r = g.indexes[i];
                    if (r.constraint) {
                        ui.Text(L"UNIQUE constraint", D2D1::RectF(x, ry + 9, x + cols[0].width - 10, ry + 30), Font::Body, t.textSecondary);
                        x += cols[0].width;
                    } else {
                        box("design.iname", cols[0].width, r.name, r.nameBox, L"named for you");
                    }
                    box("design.icols", cols[1].width, r.columns, r.columnsBox, L"a, b DESC");
                    bool unique = r.unique || r.constraint;
                    if (ui.Toggle(MakeId("design.iuniq", salt), MakeRect(x, ry + 3, 44, 30), unique) && !r.constraint) r.unique = unique;
                    break;
                }
                case 2: {
                    auto& r = g.foreignKeys[i];
                    box("design.fname", cols[0].width, r.name, r.nameBox, sqlite ? L"(SQLite keeps none)" : L"named for you");
                    box("design.fcols", cols[1].width, r.columns, r.columnsBox, L"columns");
                    box("design.fref", cols[2].width, r.refTable, r.refBox, L"table");
                    box("design.frefc", cols[3].width, r.refColumns, r.refColumnsBox, L"its key");
                    const Rect br = MakeRect(x, ry + 2, cols[4].width - 10, 32);
                    if (ui.Button(MakeId("design.fdel", salt), br, (r.onDelete.empty() ? std::wstring(L"No action") : Widen(r.onDelete)) + L"  \u25BE")) {
                        std::vector<MenuItem> items;
                        for (const char* rule : {"", "CASCADE", "SET NULL"})
                            items.push_back({*rule ? Widen(rule) : L"No action", {}, r.onDelete == rule, true, [this, i, rule = std::string(rule)] {
                                                 if (i < designer_.foreignKeys.size()) designer_.foreignKeys[i].onDelete = rule;
                                             }});
                        ShowMenu(std::move(items), &br);
                    }
                    x += cols[4].width;
                    break;
                }
                default: {
                    auto& r = g.checks[i];
                    box("design.kname", cols[0].width, r.name, r.nameBox, L"named for you");
                    box("design.kexpr", cols[1].width, r.expression, r.expressionBox, L"price > 0");
                    break;
                }
            }
            const Id removeId = MakeId("design.remove", salt * 4 + static_cast<uint64_t>(g.tab));
            const Rect rr = MakeRect(inner.right - 44, ry + 2, 36, 32);
            if (ui.Button(removeId, rr, L"", L'\uE711', ButtonStyle::Subtle)) remove = i;
            if (ui.Hovered(removeId, rr)) ui.Tooltip(g.tab == 0 ? L"Remove the column (drops it, and its values)" : L"Remove");
        }
        if (remove != static_cast<size_t>(-1)) {
            ui.focus = 0;  // the box that had it may be the one going
            switch (g.tab) {
                case 0: g.columns.erase(g.columns.begin() + static_cast<std::ptrdiff_t>(remove)); break;
                case 1: g.indexes.erase(g.indexes.begin() + static_cast<std::ptrdiff_t>(remove)); break;
                case 2: g.foreignKeys.erase(g.foreignKeys.begin() + static_cast<std::ptrdiff_t>(remove)); break;
                default: g.checks.erase(g.checks.begin() + static_cast<std::ptrdiff_t>(remove)); break;
            }
        }
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("design.scroll"), D2D1::RectF(lr.right - 12, inner.top, lr.right, inner.bottom), g.scroll, contentH, RectHeight(inner));

    // Footer: what Review would show, then the buttons.
    const design::Script s = DesignerScript();
    const float by = d.bottom - footerH + 20;
    std::wstring status;
    D2D1_COLOR_F color = t.textSecondary;
    if (!s.error.empty()) {
        status = Widen(s.error);
        color = t.textTertiary;
    } else {
        status = std::to_wstring(s.statements.size()) + (s.statements.size() == 1 ? L" statement" : L" statements");
        if (s.rebuild) {
            status += L"  \u00B7  SQLite rebuilds the table for this";
            color = t.warning;
        }
    }
    if (!g.checksNote.empty() && s.error.empty()) status += L"  \u00B7  " + g.checksNote;
    if (ui.Button(MakeId("design.close"), MakeRect(R - 110, by, 110, 32), L"Close")) {
        g.open = false;
        ui.focus = 0;
    }
    if (ui.Button(MakeId("design.review"), MakeRect(R - 110 - 8 - 150, by, 150, 32), L"Review SQL\u2026", 0, ButtonStyle::Accent,
                  s.error.empty() && !session_->Busy()))
        Defer([this] { ReviewDesign(); });
    ui.Text(status, D2D1::RectF(L, by + 4, R - 290, by + 28), Font::Body, color);
}
