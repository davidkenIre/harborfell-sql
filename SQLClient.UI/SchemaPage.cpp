// The schema browser (issue #8): a schema's objects on the left, narrowed to one object type
// if wanted (issue #33); the chosen object's details on the right, as tabs (issue #34). Which
// tabs an object gets depends on its type and the engine (sqc::DetailTabsFor). Columns,
// Indexes and DDL come with the object itself; every other tab loads the first time it is
// opened. Everything comes from the session's metadata connection, so it works while a long
// query runs in the editor.

#include <algorithm>
#include <cmath>

#include "App.h"
#include "Text.h"

using sqc::DetailTab;
using sqc::Widen;

namespace {

// "Tables" -> "tables", for running text. Type names are ASCII.
std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z') c += 32;
    return s;
}

int g_typeFilter = -1;                       // issue #33: an sqc::ObjectType, or -1 for all
std::map<int, DetailTab> g_tabFor;           // the last tab used, per object type
float g_tabScroll = 0;                       // the tab strip, when it is wider than the panel
std::wstring g_filter;
TextBoxState g_filterState;
TableState g_columnsTable{0, -1, -1, false}, g_indexTable{0, -1, -1, false};
float g_listScroll = 0, g_ddlScroll = 0;

// The schema dropdown, under the picker at its width (issue #30: app-drawn, was a native menu
// at the mouse).
void PickSchema(App& app, const Rect& anchor) {
    std::vector<MenuItem> items;
    for (const auto& s : app.schemas) {
        const std::string name = s.name;
        items.push_back({Widen(name), {}, name == app.browsedSchema, true, [&app, name] {
                             app.browsedSchema = name;
                             g_listScroll = 0;
                         }});
    }
    app.AddSchemaActions(items, app.browsedSchema);  // issue #47: the chosen schema's commands, after the list
    app.ShowMenu(std::move(items), &anchor);
}

// The object type dropdown (issue #33): the types this schema has, with how many of each.
void PickType(App& app, const Rect& anchor, const int (&counts)[sqc::kObjectTypeCount], size_t total) {
    std::vector<MenuItem> items;
    items.push_back({L"All object types", std::to_wstring(total), g_typeFilter < 0, true, [] {
                         g_typeFilter = -1;
                         g_listScroll = 0;
                     }});
    items.push_back(MenuItem::Separator());
    for (int type = 0; type < sqc::kObjectTypeCount; ++type) {
        if (counts[type] == 0) continue;
        items.push_back({sqc::ObjectTypePlural(static_cast<sqc::ObjectType>(type)), std::to_wstring(counts[type]),
                         g_typeFilter == type, true, [type] {
                             g_typeFilter = type;
                             g_listScroll = 0;
                         }});
    }
    app.ShowMenu(std::move(items), &anchor);
}

// A dropdown-looking button: glyph, text, chevron.
bool Dropdown(App& app, Id id, const Rect& r, wchar_t glyph, const std::wstring& text, const std::wstring& hint) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    bool hov = false, pr = false;
    const bool clicked = ui.Behavior(id, r, &hov, &pr);
    ui.FillRound(r, 4, pr ? t.controlPressed : hov ? t.controlHover : t.control);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 4, t.controlStroke);
    ui.Glyph(glyph, MakeRect(r.left + 8, r.top, 20, RectHeight(r)), t.textSecondary, Font::IconSmall);
    const float hintW = hint.empty() ? 0 : ui.Measure(hint, Font::Caption) + 8;
    ui.Text(text, D2D1::RectF(r.left + 34, r.top, r.right - 30 - hintW, r.bottom), Font::BodyStrong, t.text);
    if (!hint.empty())
        ui.Text(hint, D2D1::RectF(r.right - 30 - hintW, r.top, r.right - 30, r.bottom), Font::Caption, t.textTertiary,
                DWRITE_TEXT_ALIGNMENT_TRAILING);
    ui.Glyph(L'\uE70D', MakeRect(r.right - 28, r.top, 20, RectHeight(r)), t.textSecondary, Font::IconSmall);
    return clicked;
}

void PaintObjectList(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);

    SchemaNode* node = nullptr;
    for (auto& s : app.schemas)
        if (s.name == app.browsedSchema) node = &s;
    if (node) app.EnsureObjects(*node);
    const bool ready = node && !node->loading;

    const Rect pick = MakeRect(r.left + 8, r.top + 8, RectWidth(r) - 16, 34);
    if (Dropdown(app, MakeId("schema.pick"), pick, L'\uE8F1',
                 app.browsedSchema.empty() ? L"Choose a schema" : Widen(app.browsedSchema), {}) &&
        !app.schemas.empty())
        PickSchema(app, pick);

    // Issue #33: which object types to list. Counted before the name filter, so the counts
    // say what the schema holds, not what the filter left.
    int counts[sqc::kObjectTypeCount] = {};
    if (ready)
        for (const auto& o : node->objects) ++counts[static_cast<int>(o.type)];
    const Rect typePick = MakeRect(r.left + 8, r.top + 48, RectWidth(r) - 16, 34);
    const std::wstring typeText =
        g_typeFilter < 0 ? std::wstring(L"All object types") : sqc::ObjectTypePlural(static_cast<sqc::ObjectType>(g_typeFilter));
    const std::wstring typeHint =
        !ready ? std::wstring() : std::to_wstring(g_typeFilter < 0 ? node->objects.size() : static_cast<size_t>(counts[g_typeFilter]));
    if (Dropdown(app, MakeId("schema.type"), typePick, L'\uE71C', typeText, typeHint) && ready)
        PickType(app, typePick, counts, node->objects.size());

    ui.TextBox(MakeId("schema.filter"), MakeRect(r.left + 8, r.top + 90, RectWidth(r) - 16, 32), g_filter, g_filterState,
               L"Filter by name", L'\uE721');

    const Rect body = D2D1::RectF(r.left + 4, r.top + 130, r.right - 4, r.bottom - 4);
    if (!node) return;
    if (node->loading) {
        ui.ProgressRing(body.left + 20, body.top + 16, 7, t.accent);
        return;
    }

    // Rows: with all types, a heading above each type's objects (clicking it picks that type).
    struct Entry {
        const sqc::ObjectInfo* object;  // null for a heading
        int type;
        int count;
    };
    std::vector<Entry> entries;
    const std::wstring filter = sqc::ToUpperAscii(g_filter);
    for (int type = 0; type < sqc::kObjectTypeCount; ++type) {
        if (g_typeFilter >= 0 && type != g_typeFilter) continue;
        const size_t heading = entries.size();
        if (g_typeFilter < 0) entries.push_back({nullptr, type, 0});
        for (const auto& o : node->objects)
            if (static_cast<int>(o.type) == type &&
                (filter.empty() || sqc::ToUpperAscii(Widen(o.name)).find(filter) != std::wstring::npos))
                entries.push_back({&o, type, 0});
        if (g_typeFilter < 0) {
            entries[heading].count = static_cast<int>(entries.size() - heading - 1);
            if (entries[heading].count == 0) entries.resize(heading);  // no heading over nothing
        }
    }
    if (entries.empty()) {
        std::wstring none = !g_filter.empty() ? L"Nothing matches the filter."
                            : g_typeFilter >= 0
                                ? std::wstring(L"No ") +
                                      Lower(sqc::ObjectTypePlural(static_cast<sqc::ObjectType>(g_typeFilter))) +
                                      L" in this schema."
                                : L"No objects in this schema.";
        ui.Text(none, D2D1::RectF(body.left + 12, body.top, body.right, body.top + 28), Font::Body, t.textSecondary);
        return;
    }
    const float rowH = 30, contentH = entries.size() * rowH;
    if (ui.Hovered(MakeId("schema.list"), body)) g_listScroll -= ui.in.wheel * rowH * 3;
    g_listScroll = std::clamp(g_listScroll, 0.0f, std::max(0.0f, contentH - RectHeight(body)));
    ui.PushClip(body);
    const int first = static_cast<int>(g_listScroll / rowH);
    const int last = std::min(static_cast<int>(entries.size()) - 1, static_cast<int>((g_listScroll + RectHeight(body)) / rowH));
    for (int i = std::max(0, first); i <= last; ++i) {
        const Entry& e = entries[i];
        const float y = body.top + i * rowH - g_listScroll;
        const Rect rr = D2D1::RectF(body.left, y, body.right - 10, y + rowH);
        bool h = false, p = false;
        if (!e.object) {
            const int type = e.type;
            if (ui.Behavior(MakeId("schema.heading", type), rr, &h, &p)) {
                g_typeFilter = type;
                g_listScroll = 0;
            }
            if (h) ui.FillRound(rr, 4, p ? t.subtlePressed : t.subtleHover);
            ui.Text(sqc::ObjectTypePlural(static_cast<sqc::ObjectType>(type)), D2D1::RectF(rr.left + 10, y + 4, rr.right - 50, y + rowH),
                    Font::CaptionStrong, t.textSecondary);
            ui.Text(std::to_wstring(e.count), D2D1::RectF(rr.right - 60, y + 4, rr.right - 10, y + rowH), Font::Caption,
                    t.textTertiary, DWRITE_TEXT_ALIGNMENT_TRAILING);
            if (h) ui.Tooltip(std::wstring(L"Show only ") + Lower(sqc::ObjectTypePlural(static_cast<sqc::ObjectType>(type))));
            continue;
        }
        const sqc::ObjectInfo& o = *e.object;
        if (ui.Behavior(MakeId("schema.obj", i), rr, &h, &p)) app.ShowObject(o);
        const bool on = app.browsed.schema == o.schema && app.browsed.name == o.name && app.browsed.type == o.type;
        if (on)
            ui.FillRound(rr, 4, t.navSelected);
        else if (h)
            ui.FillRound(rr, 4, p ? t.subtlePressed : t.subtleHover);
        if (on) ui.FillRound(D2D1::RectF(rr.left, rr.top + 8, rr.left + 3, rr.bottom - 8), 1.5f, t.accent);
        ui.Glyph(ObjectGlyph(o.type), MakeRect(rr.left + 10, y, 18, rowH), t.accentText, Font::IconSmall);
        ui.Text(Widen(o.name), D2D1::RectF(rr.left + 36, y, rr.right - 6, y + rowH), Font::Body, t.text);
        if (h && ui.in.rightReleased) app.ShowObjectMenu(o);
        if (h && !o.detail.empty()) ui.Tooltip(std::wstring(sqc::ObjectTypeName(o.type)) + L"  \u00B7  " + Widen(o.detail));
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("schema.list.scroll"), D2D1::RectF(body.right - 10, body.top, body.right, body.bottom), g_listScroll,
                 contentH, RectHeight(body));
}

void PaintColumns(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const auto& cols = app.browsedColumns;
    if (cols.empty()) {
        ui.Text(L"No columns.", D2D1::RectF(r.left + 12, r.top, r.right, r.top + 30), Font::Body, t.textSecondary);
        return;
    }
    static const TableColumn columns[] = {{L"#", 0.45f, true}, {L"Column", 2.2f}, {L"Type", 1.8f}, {L"Null", 0.9f},
                                          {L"Default", 1.3f}, {L"Key", 0.9f},   {L"Extra", 1.6f}, {L"Comment", 1.8f}};
    const TableEvents ev = ui.Table(MakeId("schema.columns"), r, columns, static_cast<int>(cols.size()), g_columnsTable,
                                    [&](int row, int col, const Rect& cell, bool) {
                                        const sqc::ColumnInfo& c = cols[row];
                                        std::wstring s;
                                        Color ink = t.text;
                                        Font f = Font::Body;
                                        switch (col) {
                                            case 0: s = std::to_wstring(row + 1); ink = t.textTertiary; break;
                                            case 1: s = Widen(c.name); f = c.key == "PRI" ? Font::BodyStrong : Font::Body; break;
                                            case 2: s = Widen(c.type); f = Font::Mono; break;
                                            case 3: s = c.nullable ? L"Yes" : L"No"; ink = c.nullable ? t.textSecondary : t.text; break;
                                            case 4:
                                                if (c.defaultIsNull) {
                                                    s = c.nullable ? L"NULL" : L"";
                                                    ink = t.gridNull;
                                                } else {
                                                    s = Widen(c.defaultValue);
                                                    f = Font::Mono;
                                                }
                                                break;
                                            case 5: s = Widen(c.key); ink = t.accentText; break;
                                            case 6: s = Widen(c.extra); ink = t.textSecondary; break;
                                            case 7: s = Widen(c.comment); ink = t.textSecondary; break;
                                        }
                                        ui.Text(s, cell, f, ink, col == 0 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
                                    });
    if (ev.activated >= 0) {
        if (Document* d = app.ActiveDoc()) d->buffer.Insert(sqc::QuoteIdentifier(Widen(cols[ev.activated].name), app.CurrentDialect()));
        app.Navigate(Page::Editor);
    }
    g_columnsTable.sortColumn = -1;  // the server's column order is the meaningful one
}

void PaintIndexes(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const auto& idx = app.browsedIndexes;
    if (idx.empty()) {
        ui.Text(L"No indexes.", D2D1::RectF(r.left + 12, r.top, r.right, r.top + 30), Font::Body, t.textSecondary);
        return;
    }
    static const TableColumn columns[] = {{L"Index", 2.0f}, {L"Columns", 3.0f}, {L"Type", 1.0f}, {L"Unique", 0.8f}};
    const TableEvents ev = ui.Table(MakeId("schema.indexes"), r, columns, static_cast<int>(idx.size()), g_indexTable,
                                    [&](int row, int col, const Rect& cell, bool) {
                                        const sqc::IndexInfo& i = idx[row];
                                        switch (col) {
                                            case 0: ui.Text(Widen(i.name), cell, i.primary ? Font::BodyStrong : Font::Body, t.text); break;
                                            case 1: ui.Text(Widen(i.columns), cell, Font::Mono, t.text); break;
                                            case 2: ui.Text(Widen(i.type), cell, Font::Body, t.textSecondary); break;
                                            case 3: ui.Text(i.primary ? L"Primary" : i.unique ? L"Yes" : L"No", cell, Font::Body, t.textSecondary); break;
                                        }
                                    });
    // Issue #34: an index is an object of its own on Oracle and SQLite; double-click opens it.
    if (ev.activated >= 0 && app.CurrentDialect() != sqc::Dialect::MySql) {
        sqc::ObjectInfo o{app.browsed.schema, idx[ev.activated].name, sqc::ObjectType::Index, app.browsed.name};
        app.ShowObject(o);
    }
    g_indexTable.sortColumn = -1;
}

// A script tab (DDL, Source, Body): read-only monospaced text that scrolls.
void PaintText(App& app, const Rect& r, const std::string& utf8, float& scroll, std::wstring_view empty) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.FillRound(r, 4, t.editor);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 4, t.controlStroke);
    const std::wstring text = Widen(utf8);
    if (text.empty()) {
        ui.Text(empty, Inflate(r, -14, -10), Font::Body, t.textSecondary);
        return;
    }
    const Rect inner = Inflate(r, -14, -10);
    IDWriteTextFormat* f = ui.Format(Font::Mono);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    const float h = ui.MeasureHeight(text, Font::Mono, RectWidth(inner));
    if (ui.Hovered(MakeId("schema.text"), r)) scroll -= ui.in.wheel * 54;
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, h - RectHeight(inner)));
    ui.PushClip(inner);
    ui.dc->DrawText(text.c_str(), static_cast<UINT32>(text.size()), f,
                    D2D1::RectF(inner.left, inner.top - scroll, inner.right, inner.top - scroll + h + 4), ui.Brush(t.text));
    ui.PopClip();
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ui.ScrollBar(MakeId("schema.text.scroll"), D2D1::RectF(r.right - 12, r.top, r.right, r.bottom), scroll, h, RectHeight(inner));
}

// What an empty grid tab means, in words: "Not partitioned." says more than an empty grid.
const wchar_t* EmptyText(DetailTab tab) {
    switch (tab) {
        case DetailTab::Columns: return L"No columns.";
        case DetailTab::Data: return L"No rows.";
        case DetailTab::Constraints: return L"No constraints.";
        case DetailTab::Referential: return L"No foreign keys, in either direction.";
        case DetailTab::Triggers: return L"No triggers.";
        case DetailTab::Partitions: return L"Not partitioned.";
        case DetailTab::Grants: return L"No grants that this login can see.";
        case DetailTab::Synonyms: return L"No synonyms point at it.";
        case DetailTab::Uses: return L"It depends on nothing else.";
        case DetailTab::UsedBy: return L"Nothing depends on it.";
        case DetailTab::Auditing: return L"Not audited.";
        case DetailTab::Arguments: return L"No arguments.";
        case DetailTab::Attributes: return L"No attributes.";
        case DetailTab::Methods: return L"No methods.";
        case DetailTab::Errors: return L"No compile errors.";
        default: return L"Nothing to show.";
    }
}

// A message across the body: a loading ring, or a sentence with an icon.
void BodyMessage(App& app, const Rect& r, wchar_t glyph, const std::wstring& text, Color ink) {
    Ui& ui = app.ui;
    ui.Glyph(glyph, MakeRect(r.left + 8, r.top + 6, 20, 24), ink, Font::IconSmall);
    // Sized to the wrapped text, beside the icon: Text centres vertically in its rect.
    const float w = RectWidth(r) - 48;
    const float h = std::max(24.0f, ui.MeasureHeight(text, Font::BodyWrap, w) + 4);
    ui.Text(text, MakeRect(r.left + 36, r.top + 6, w, h), Font::BodyWrap, ink);
}

// A loaded (or loading) tab that is not Columns, Indexes or DDL.
void PaintDetail(App& app, const Rect& r, DetailTab tab) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    app.LoadBrowsedDetail(tab);
    BrowsedDetail& d = app.browsedDetails[tab];
    if (!d.loaded) {
        ui.ProgressRing(r.left + 24, r.top + 20, 8, t.accent);
        return;
    }
    if (!d.error.empty()) {
        // Usually a privilege (ORA-00942 on a DBA view) or an older server: say which, plainly.
        BodyMessage(app, r, L'\uE946', L"This tab could not be read: " + Widen(d.error), t.textSecondary);
        return;
    }
    if (sqc::IsTextTab(tab)) {
        const float bw = ui.ButtonWidth(L"Copy", L'\uE8C8');
        if (!d.text.empty() &&
            ui.Button(MakeId("schema.copytext", static_cast<int>(tab)), MakeRect(r.right - bw, r.top, bw, 32), L"Copy", L'\uE8C8',
                      ButtonStyle::Subtle))
            SetClipboardText(Widen(d.text));
        PaintText(app, D2D1::RectF(r.left, r.top + 40, r.right, r.bottom), d.text, d.textScroll, L"No source available.");
        return;
    }
    if (d.result.data.rows.empty()) {
        BodyMessage(app, r, L'\uE946', EmptyText(tab), t.textSecondary);
        return;
    }
    const Rect grid = D2D1::RectF(r.left, r.top, r.right, r.bottom - 26);
    const GridEvents ev = DataGrid(ui, MakeId("schema.detail", static_cast<int>(tab)), grid, d.result.data, d.result.grid);
    if (ev.openRow >= 0 && !app.OpenDetailRow(d, ev.openRow)) {
        app.OpenValueViewer(nullptr, d.result, ev.openRow, ev.openCol);  // issue #97
    }
    if (ev.contextMenu) {
        // A row that names an object (Triggers, Used by...) gets that object's commands first (issue #41).
        std::vector<MenuItem> leading;
        // Issue #42: with several rows selected (Shift+click, or the row numbers), the commands
        // they all have, for all of them: "Disable 3 triggers".
        std::vector<sqc::ObjectInfo> picked;
        const sqc::CellRange sel = GridSelection(d.result.grid, d.result.data);
        if (!sel.Empty() && sel.row1 > sel.row0)
            for (int row = sel.row0; row <= sel.row1; ++row)
                if (sqc::ObjectInfo o; app.DetailRowObject(d, row, o)) picked.push_back(o);
        sqc::actions::ConstraintInfo constraint;
        sqc::actions::SynonymInfo synonym;
        // Issue #46: Revoke on the Grants rows selected, one or several.
        std::vector<sqc::actions::GrantInfo> grants;
        if (tab == sqc::DetailTab::Grants) {
            const int from = !sel.Empty() ? sel.row0 : d.result.grid.curRow;
            const int to = !sel.Empty() ? sel.row1 : d.result.grid.curRow;
            for (int row = from; row <= to; ++row)
                if (sqc::actions::GrantInfo g; app.DetailRowGrant(d, tab, row, g)) grants.push_back(g);
        }
        if (!grants.empty()) {
            app.AddActionItems(leading, app.browsed, sqc::actions::ActionsForGrants(app.current.engine, grants));
        } else if (app.DetailRowSynonym(d, tab, d.result.grid.curRow, synonym)) {
            app.AddActionItems(leading, app.browsed, sqc::actions::ActionsForSynonym(app.current.engine, synonym));
        } else if (picked.size() > 1) {
            app.AddObjectActions(leading, picked);
        } else if (app.DetailRowConstraint(d, tab, d.result.grid.curRow, constraint)) {
            if (sqc::ObjectInfo o; app.DetailRowObject(d, d.result.grid.curRow, o))  // the other table, in Referential
                leading.push_back({L"Show " + Widen(o.name), {}, false, true, [&app, o] { app.ShowObject(o); }});
            app.AddConstraintActions(leading, constraint);  // issue #44
        } else if (sqc::ObjectInfo o; app.DetailRowObject(d, d.result.grid.curRow, o)) {
            leading.push_back({L"Show " + Widen(o.name), {}, false, true, [&app, o] { app.ShowObject(o); }});
            app.AddObjectActions(leading, o);
        }
        ShowResultGridMenu(app, &d.result, std::move(leading));
    }
    const size_t n = d.result.data.rows.size();
    std::wstring foot = std::to_wstring(n) + (n == 1 ? L" row" : L" rows");
    if (d.result.data.limited) foot = L"First " + foot + L"  \u00B7  Query top rows opens more in the editor";
    if (d.nameColumn >= 0) foot += L"  \u00B7  Double-click a row to open that object";
    ui.Text(foot, D2D1::RectF(r.left + 4, r.bottom - 22, r.right, r.bottom), Font::Caption, t.textTertiary);
}

// The tab strip: underlined text tabs, scrolled sideways with the wheel when they do not fit.
DetailTab PaintTabs(App& app, const Rect& r, const std::vector<DetailTab>& tabs, DetailTab current) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    std::vector<float> widths;
    float total = 0;
    for (DetailTab tab : tabs) {
        widths.push_back(ui.Measure(sqc::DetailTabName(tab), Font::BodyStrong) + 28);
        total += widths.back();
    }
    const float view = RectWidth(r);
    if (ui.Hovered(MakeId("schema.tabstrip"), r)) g_tabScroll -= ui.in.wheel * 60;
    g_tabScroll = std::clamp(g_tabScroll, 0.0f, std::max(0.0f, total - view));
    ui.Line(r.left, r.bottom - 0.5f, r.right, r.bottom - 0.5f, t.divider);
    ui.PushClip(r);
    DetailTab picked = current;
    float x = r.left - g_tabScroll;
    for (size_t i = 0; i < tabs.size(); ++i) {
        const Rect tr = D2D1::RectF(x, r.top, x + widths[i], r.bottom);
        x += widths[i];
        if (tr.right < r.left || tr.left > r.right) continue;
        bool h = false, p = false;
        if (ui.Behavior(MakeId("schema.tab", static_cast<int>(tabs[i])), tr, &h, &p)) picked = tabs[i];
        const bool on = tabs[i] == current;
        if (h && !on) ui.FillRound(Inflate(tr, -2, -4), 4, p ? t.subtlePressed : t.subtleHover);
        ui.Text(sqc::DetailTabName(tabs[i]), tr, on ? Font::BodyStrong : Font::Body, on ? t.text : t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_CENTER);
        if (on) ui.FillRound(D2D1::RectF(tr.left + 10, r.bottom - 3, tr.right - 10, r.bottom), 1.5f, t.accent);
    }
    ui.PopClip();
    if (total > view) {  // fades at a cut edge say "there is more this way"
        if (g_tabScroll > 0) ui.Glyph(L'\uE76B', MakeRect(r.left - 2, r.top, 14, RectHeight(r)), t.textTertiary, Font::IconSmall);
        if (g_tabScroll < total - view)
            ui.Glyph(L'\uE76C', MakeRect(r.right - 12, r.top, 14, RectHeight(r)), t.textTertiary, Font::IconSmall);
    }
    return picked;
}

}  // namespace

void PaintSchemaPage(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const bool have = !app.browsed.name.empty();
    const bool data = have && (app.browsed.type == sqc::ObjectType::Table || app.browsed.type == sqc::ObjectType::View);

    // The object's tabs, and the one showing: the last used for this type of object, so
    // stepping through tables stays on, say, Constraints.
    const std::vector<DetailTab> tabs = sqc::DetailTabsFor(app.current.engine, app.browsed.type);
    DetailTab tab = tabs.front();
    if (auto it = g_tabFor.find(static_cast<int>(app.browsed.type));
        it != g_tabFor.end() && std::find(tabs.begin(), tabs.end(), it->second) != tabs.end())
        tab = it->second;

    // "Script to editor": the script on screen (Source, Body, DDL), else the object's DDL.
    std::string script = app.browsedDdl;
    if (tab == DetailTab::Source || tab == DetailTab::Body) {
        auto it = app.browsedDetails.find(tab);
        script = it != app.browsedDetails.end() ? it->second.text : std::string();
    }
    const Command commands[] = {
        {MakeId("schema.query"), L"Query top rows", L'\uE768', app.Connected() && data, ButtonStyle::Accent},
        {MakeId("schema.toeditor"), L"Script to editor", L'\uE943', app.Connected() && have && !script.empty()},
        {MakeId("schema.refresh"), L"Refresh", L'\uE72C', app.Connected()},
        {MakeId("schema.edit"), L"Edit data", L'\uE70F', app.Connected() && data},  // issue #85
    };
    int clicked = -1;
    std::wstring caption = app.Connected() ? app.current.name + L"  \u00B7  " + app.serverVersion : L"Not connected";
    if (app.Connected() && !app.objectActionNote.empty()) caption += L"  \u00B7  " + app.objectActionNote;  // issue #41
    const float top = PageHeader(app, c, L"Schema browser", caption, commands, &clicked);
    switch (clicked) {
        case 0:
            app.RunInNewTab(sqc::TopRowsQuery(app.QualifiedName(app.browsed), std::min(app.settings.fetchLimit, 1000),
                                              app.CurrentDialect()));
            break;
        case 1: {
            // Oracle's DDL already ends each statement with its terminator (";" or a "/" line
            // after PL/SQL); adding another ";" would break the "/" form.
            std::wstring text = Widen(script);
            const wchar_t last = text.empty() ? L'\0' : text.back();
            text += (last == L';' || last == L'/') ? L"\n" : L";\n";
            app.NewDocument(text, app.browsed.name.empty() ? L"" : Widen(app.browsed.name));
            app.Navigate(Page::Editor);
            break;
        }
        case 2:
            app.RefreshTree();
            if (have) app.ShowObject(app.browsed);
            break;
        case 3:
            app.EditTableData(app.browsed);
            break;
    }

    if (!app.Connected()) {
        const float by = EmptyState(app, D2D1::RectF(c.left, top, c.right, c.bottom), L'\uE8F1', L"Not connected",
                                    L"Connect to a database to browse its tables, views, routines and triggers.");
        const float bw = 140;
        if (ui.Button(MakeId("schema.connect"), MakeRect((c.left + c.right - bw) / 2, by, bw, 32), L"Connect\u2026", 0,
                      ButtonStyle::Accent))
            app.OpenConnections();
        return;
    }

    const Rect list = D2D1::RectF(c.left + 20, top, c.left + 320, c.bottom - 20);
    PaintObjectList(app, list);
    const Rect detail = D2D1::RectF(list.right + 16, top, c.right - 20, c.bottom - 20);
    if (!have) {
        EmptyState(app, detail, L'\uE80A', L"Choose an object",
                   L"Pick a table, view or routine on the left, or search for one with Ctrl+K.");
        return;
    }

    ui.FillRound(detail, 6, t.card);
    ui.StrokeRound(Inflate(detail, -0.5f, -0.5f), 6, t.cardStroke);
    ui.Glyph(ObjectGlyph(app.browsed.type), MakeRect(detail.left + 18, detail.top + 14, 24, 28), t.accentText);
    // The object's actions (issue #41), the same as on right-click, dropping from the button.
    std::vector<MenuItem> actionItems;
    app.AddObjectActions(actionItems, app.browsed);
    float nameRight = detail.right - 20;
    if (!actionItems.empty()) {
        const float bw = ui.ButtonWidth(L"Actions", L'\uE70D');
        const Rect ar = MakeRect(detail.right - bw - 16, detail.top + 14, bw, 32);
        nameRight = ar.left - 12;
        if (ui.Button(MakeId("schema.actions"), ar, L"Actions", L'\uE70D', ButtonStyle::Subtle)) app.ShowMenu(std::move(actionItems), &ar);
    }
    ui.Text(Widen(app.browsed.name), D2D1::RectF(detail.left + 52, detail.top + 12, nameRight, detail.top + 40),
            Font::Subtitle, t.text);
    std::wstring sub = std::wstring(sqc::ObjectTypeName(app.browsed.type)) + L" in " + Widen(app.browsed.schema);
    if (!app.browsed.detail.empty()) sub += L"  \u00B7  " + Widen(app.browsed.detail);
    if (app.browsedLoaded && !app.browsedColumns.empty()) sub += L"  \u00B7  " + std::to_wstring(app.browsedColumns.size()) + L" columns";
    ui.Text(sub, D2D1::RectF(detail.left + 52, detail.top + 40, detail.right - 20, detail.top + 60), Font::Caption, t.textSecondary);

    const DetailTab picked = PaintTabs(app, D2D1::RectF(detail.left + 12, detail.top + 68, detail.right - 12, detail.top + 104),
                                       tabs, tab);
    if (picked != tab) {
        g_tabFor[static_cast<int>(app.browsed.type)] = picked;
        tab = picked;
    }

    const Rect body = D2D1::RectF(detail.left + 12, detail.top + 116, detail.right - 12, detail.bottom - 12);
    const bool table = app.browsed.type == sqc::ObjectType::Table, view = app.browsed.type == sqc::ObjectType::View;
    // Columns, Indexes and DDL arrive with the object (Session::LoadTableDetails); the rest
    // load per tab.
    const bool withObject = tab == DetailTab::Ddl || (tab == DetailTab::Columns && (table || view)) ||
                            (tab == DetailTab::Indexes && table);
    if (!withObject) {
        PaintDetail(app, body, tab);
        return;
    }
    if (app.browsedLoading) {
        ui.ProgressRing(body.left + 24, body.top + 20, 8, t.accent);
        return;
    }
    if (tab == DetailTab::Columns) {
        PaintColumns(app, body);
    } else if (tab == DetailTab::Indexes) {
        PaintIndexes(app, body);
    } else if (!app.browsedDdlError.empty()) {
        BodyMessage(app, body, L'\uE946', L"The server could not produce the DDL: " + Widen(app.browsedDdlError),
                    t.textSecondary);
    } else {
        const float bw = ui.ButtonWidth(L"Copy", L'\uE8C8');
        if (ui.Button(MakeId("schema.copyddl"), MakeRect(body.right - bw, body.top, bw, 32), L"Copy", L'\uE8C8', ButtonStyle::Subtle))
            SetClipboardText(Widen(app.browsedDdl));
        PaintText(app, D2D1::RectF(body.left, body.top + 40, body.right, body.bottom), app.browsedDdl, g_ddlScroll,
                  L"No DDL available.");
    }
}
