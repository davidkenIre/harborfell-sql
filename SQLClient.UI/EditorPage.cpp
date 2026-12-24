// The SQL editor page (issues #6, #7, #8, #9): the mockup's layout - object tree on the left,
// editor tabs and the editor on top, results below a draggable splitter, a status bar.

#include <algorithm>
#include <cmath>

#include "App.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "TerminalProfiles.h"
#include "Text.h"

using sqc::Widen;

namespace {

constexpr float kTabH = 34;
constexpr float kStatusH = 28;
constexpr float kTreeRowH = 28;

// Tree selection and the row under a context menu, as (schema, type, name) - indices would
// go stale every time the tree reloads.
struct TreeKey {
    std::string schema, name;
    int type = -1;  // -1 = the schema row; 100 + type = a group row
    bool operator==(const TreeKey&) const = default;
};
TreeKey g_treeSelected;

struct TreeRow {
    int depth;
    TreeKey key;
    std::wstring label;
    wchar_t glyph;
    bool expandable, expanded, loading;
    SchemaNode* schema;
    const sqc::ObjectInfo* object;  // the object, or the package / type a member row belongs to
    const sqc::ObjectMember* member = nullptr;  // depth 3: a part of a package or type (issue #22)
    std::wstring hint = {};  // drawn dimmed after the label: a signature, a data type, "invalid"
    bool hintIsError = false;
};

std::wstring MemberLabel(const sqc::ObjectMember& m) {
    using K = sqc::ObjectMember::Kind;
    switch (m.kind) {
        case K::Specification: return L"Specification";
        case K::Body: return L"Body";
        case K::Element: return L"Element";
        default: return Widen(m.name);
    }
}

wchar_t MemberGlyph(const sqc::ObjectMember& m) {
    using K = sqc::ObjectMember::Kind;
    switch (m.kind) {
        case K::Specification: return L'\uE8A5';  // document
        case K::Body: return L'\uE70F';           // edit: the code that does the work
        case K::Procedure: return ObjectGlyph(sqc::ObjectType::Procedure);
        case K::Function: return ObjectGlyph(sqc::ObjectType::Function);
        case K::Attribute: return L'\uE8EC';      // tag
        case K::Method:
            return ObjectGlyph(m.detail.find(" RETURN ") != std::string::npos ? sqc::ObjectType::Function
                                                                             : sqc::ObjectType::Procedure);
        case K::Element: return L'\uE8FD';        // list
    }
    return L'\uE8A5';
}

void BuildTreeRows(App& app, std::vector<TreeRow>& rows) {
    for (auto& s : app.schemas) {
        const std::wstring name = Widen(s.name);
        rows.push_back({0, {s.name, {}, -1}, name, L'\uE8F1', true, s.expanded, s.loading, &s, nullptr});
        if (!s.expanded || !s.loaded) continue;
        for (int type = 0; type < sqc::kObjectTypeCount; ++type) {
            int count = 0;
            for (const auto& o : s.objects) count += static_cast<int>(o.type) == type;
            if (count == 0) continue;
            const auto t = static_cast<sqc::ObjectType>(type);
            rows.push_back({1, {s.name, {}, 100 + type},
                            std::wstring(sqc::ObjectTypePlural(t)) + L"  (" + sqc::FormatCount(count) + L")", L'\uE8B7', true,
                            s.groupExpanded[type], false, &s, nullptr});
            if (!s.groupExpanded[type]) continue;
            for (const auto& o : s.objects) {
                if (static_cast<int>(o.type) != type) continue;
                // Packages and types open to their parts (issue #22).
                const auto mit = sqc::HasMembers(t) ? s.members.find(MembersKey(o)) : s.members.end();
                const MembersNode* mn = mit == s.members.end() ? nullptr : &mit->second;
                const bool open = mn && mn->expanded;
                rows.push_back({2, {s.name, o.name, type}, Widen(o.name), ObjectGlyph(t), sqc::HasMembers(t), open,
                                open && mn->loading && !mn->loaded, &s, &o});
                if (!open || !mn->loaded) continue;
                if (mn->members.empty()) {
                    rows.push_back({3, {s.name, o.name + "\x1f-", 1000 + type}, L"(nothing to show)", L'\uE946', false, false,
                                    false, &s, &o});
                    continue;
                }
                for (size_t i = 0; i < mn->members.size(); ++i) {
                    const sqc::ObjectMember& m = mn->members[i];
                    using K = sqc::ObjectMember::Kind;
                    const bool part = m.kind == K::Specification || m.kind == K::Body;
                    rows.push_back({3, {s.name, o.name + "\x1f" + std::to_string(i), 1000 + type}, MemberLabel(m), MemberGlyph(m),
                                    false, false, false, &s, &o, &m, part ? (m.invalid ? L"invalid" : L"") : Widen(m.detail),
                                    part && m.invalid});
                }
            }
        }
    }
}

void PaintTree(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    static float scroll = 0;

    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);
    ui.Text(L"Objects", D2D1::RectF(r.left + 14, r.top, r.right - 80, r.top + 40), Font::BodyStrong, t.text);
    // Issue #117: on SQL Server, the database the tree is in, and a picker for the others. A
    // login with no Database set lands in its default one (master for sa), whose empty dbo
    // read as "no data" while nothing said which database it was.
    if (app.Connected() && !app.databaseName.empty()) {
        const float bx = r.left + 14 + ui.Measure(L"Objects", Font::BodyStrong) + 10;
        const float bw = std::min(ui.ButtonWidth(app.databaseName, L'\uE70D'), r.right - 84 - bx);
        const Rect br = MakeRect(bx, r.top + 4, std::max(0.0f, bw), 32);
        if (bw > 40) {
            if (ui.Button(MakeId("tree.database"), br, app.databaseName, L'\uE70D', ButtonStyle::Subtle)) {
                std::vector<MenuItem> items;
                for (const auto& name : app.databases)
                    items.push_back({name, {}, name == app.databaseName, true, [&app, name] { app.SwitchDatabase(name); }});
                if (items.empty()) items.push_back({L"No other database this login can open", {}, false, false, {}});
                app.ShowMenu(std::move(items), &br);
            }
            if (ui.Hovered(MakeId("tree.database"), br))
                ui.Tooltip(L"Database " + app.databaseName + L": the tree and the editor use it. Pick another to switch both.");
        }
    }
    if (ui.Button(MakeId("tree.refresh"), MakeRect(r.right - 76, r.top + 4, 32, 32), L"", L'\uE72C', ButtonStyle::Subtle,
                  app.Connected()))
        app.RefreshTree();
    if (ui.Hovered(MakeId("tree.refresh"), MakeRect(r.right - 76, r.top + 4, 32, 32))) ui.Tooltip(L"Refresh");
    if (ui.Button(MakeId("tree.hide"), MakeRect(r.right - 40, r.top + 4, 32, 32), L"", L'\uE76B', ButtonStyle::Subtle)) {
        app.settings.treeVisible = false;
        app.SaveSettings();
    }
    if (ui.Hovered(MakeId("tree.hide"), MakeRect(r.right - 40, r.top + 4, 32, 32))) ui.Tooltip(L"Hide the object tree");

    const Rect body = D2D1::RectF(r.left + 4, r.top + 40, r.right - 4, r.bottom - 4);
    if (!app.Connected()) {
        ui.Text(app.connecting ? L"Connecting\u2026" : L"Not connected", D2D1::RectF(body.left + 12, body.top, body.right, body.top + 28),
                Font::Body, t.textSecondary);
        return;
    }
    if (app.schemas.empty()) {
        ui.Text(app.schemasLoading ? L"Loading\u2026" : L"No schemas", D2D1::RectF(body.left + 12, body.top, body.right, body.top + 28),
                Font::Body, t.textSecondary);
        return;
    }

    std::vector<TreeRow> rows;
    BuildTreeRows(app, rows);
    const float contentH = rows.size() * kTreeRowH;
    if (ui.Hovered(MakeId("tree.body"), body)) scroll -= ui.in.wheel * kTreeRowH * 3;
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, contentH - RectHeight(body)));

    ui.PushClip(body);
    const int first = static_cast<int>(scroll / kTreeRowH);
    const int last = std::min(static_cast<int>(rows.size()) - 1, static_cast<int>((scroll + RectHeight(body)) / kTreeRowH));
    for (int i = std::max(0, first); i <= last; ++i) {
        TreeRow& row = rows[i];
        const float y = body.top + i * kTreeRowH - scroll;
        const Rect rr = D2D1::RectF(body.left, y, body.right - 8, y + kTreeRowH);
        bool hov = false, pr = false;
        const Id rid = MakeId("tree.row", std::hash<std::string>{}(row.key.schema + "\x01" + row.key.name) * 7 + row.key.type + 1);
        const bool clicked = ui.Behavior(rid, rr, &hov, &pr);
        const bool selected = row.key == g_treeSelected;
        if (selected)
            ui.FillRound(rr, 4, t.navSelected);
        else if (hov)
            ui.FillRound(rr, 4, pr ? t.subtlePressed : t.subtleHover);
        if (selected) ui.FillRound(D2D1::RectF(rr.left, rr.top + 7, rr.left + 3, rr.bottom - 7), 1.5f, t.accent);

        float x = rr.left + 6 + row.depth * 16;
        // On an object row the chevron is the only place that opens it: a click elsewhere
        // selects and a double-click drops the name into the editor, as before (issue #22).
        const Rect chevron = MakeRect(x - 4, y, 24, kTreeRowH);
        if (row.expandable)
            ui.Glyph(row.expanded ? L'\uE70D' : L'\uE76C', MakeRect(x, y, 16, kTreeRowH), t.textSecondary, Font::IconSmall);
        x += 18;
        ui.Glyph(row.glyph, MakeRect(x, y, 18, kTreeRowH), row.depth == 2 ? t.accentText : t.textSecondary, Font::IconSmall);
        x += 24;
        const bool current = row.depth == 0 && Widen(row.key.schema) == app.schemaName;
        const float textRight = rr.right - (row.loading ? 24.0f : 4.0f);
        const Font labelFont = current ? Font::BodyStrong : Font::Body;
        ui.Text(row.label, D2D1::RectF(x, y, textRight, y + kTreeRowH), labelFont,
                row.depth == 3 && !row.member ? t.textTertiary : t.text);
        if (!row.hint.empty()) {
            const float hx = x + ui.Measure(row.label, labelFont) + 8;
            if (hx < textRight - 24)
                ui.Text(row.hint, D2D1::RectF(hx, y, textRight, y + kTreeRowH), Font::Caption,
                        row.hintIsError ? t.danger : t.textTertiary);
        }
        if (row.loading) ui.ProgressRing(rr.right - 12, y + kTreeRowH / 2, 6, t.accent);
        if (hov && row.member && !row.member->detail.empty())
            ui.Tooltip(row.label + L" " + Widen(row.member->detail));
        else if (hov && row.member && row.member->invalid)
            ui.Tooltip(row.label + L" does not compile");
        else if (hov && row.object && !row.member && row.depth == 2 && !row.object->detail.empty())
            ui.Tooltip(Widen(row.object->detail));

        if (clicked) {
            g_treeSelected = row.key;
            if (row.depth == 2 && row.expandable && Contains(chevron, ui.in.mouseX, ui.in.mouseY)) {
                app.ToggleMembers(*row.schema, *row.object);
            } else if (row.depth == 0) {
                if (row.schema->expanded)
                    row.schema->expanded = false;
                else
                    app.ExpandSchema(*row.schema);
            } else if (row.depth == 1) {
                bool& open = row.schema->groupExpanded[row.key.type - 100];
                open = !open;
            }
        }
        if (hov && ui.in.doubleClick && row.member) {
            // A part: the spec or body opens its code; a routine or attribute goes into the
            // editor, a package routine qualified by its package so it can be called as typed.
            using K = sqc::ObjectMember::Kind;
            const sqc::ObjectMember& m = *row.member;
            const sqc::ObjectInfo object = *row.object;
            if (m.kind == K::Specification || m.kind == K::Body) {
                const bool wantBody = m.kind == K::Body;
                app.Defer([&app, object, wantBody] { app.OpenCode(object, wantBody); });
            } else if (!m.name.empty()) {
                if (Document* d = app.ActiveDoc()) {
                    const std::wstring name = sqc::QuoteIdentifier(Widen(m.name), app.CurrentDialect());
                    d->buffer.Insert(object.type == sqc::ObjectType::Package ? app.QualifiedName(object) + L"." + name : name);
                    d->view.revealCaret = true;
                }
            }
        } else if (hov && ui.in.doubleClick && row.object && !row.member && !Contains(chevron, ui.in.mouseX, ui.in.mouseY)) {
            // Toad's habit: double-click drops the name into the editor at the caret.
            if (Document* d = app.ActiveDoc()) {
                d->buffer.Insert(app.QualifiedName(*row.object));
                d->view.revealCaret = true;
            }
        }
        if (hov && ui.in.rightReleased && row.depth == 0 && !row.object && row.schema)
            app.ShowSchemaMenu(row.schema->name);  // issue #47
        if (hov && ui.in.rightReleased && row.object) {
            g_treeSelected = row.key;
            // A package's routine: its menu can execute or debug just that routine (issue #51).
            using K = sqc::ObjectMember::Kind;
            const bool routine = row.member && (row.member->kind == K::Procedure || row.member->kind == K::Function) &&
                                 row.object->type == sqc::ObjectType::Package;
            app.ShowObjectMenu(*row.object, routine ? row.member->name : std::string());
        }
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("tree.scroll"), D2D1::RectF(body.right - 10, body.top, body.right, body.bottom), scroll, contentH,
                 RectHeight(body));
}

void PaintDocTabs(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    // File buttons on the right.
    struct FileButton {
        const char* id;
        wchar_t glyph;
        const wchar_t* tip;
    };
    const FileButton buttons[] = {{"doc.new", L'\uE710', L"New tab (Ctrl+N)"},
                                  {"doc.open", L'\uE8E5', L"Open script (Ctrl+O)"},
                                  {"doc.save", L'\uE74E', L"Save (Ctrl+S)"}};
    float bx = r.right - 3 * 36;
    for (const auto& b : buttons) {
        const Rect br = MakeRect(bx, r.top + 1, 32, 32);
        if (ui.Button(MakeId(b.id), br, L"", b.glyph, ButtonStyle::Subtle)) {
            if (b.glyph == L'\uE710') {
                app.NewDocument();
            } else if (b.glyph == L'\uE8E5') {
                app.Defer([&app] { app.OpenFile(); });
            } else if (Document* d = app.ActiveDoc()) {
                app.Defer([&app, d] { app.SaveDocument(*d, false); });
            }
        }
        if (ui.Hovered(MakeId(b.id), br)) ui.Tooltip(b.tip);
        bx += 36;
    }

    // The active code tab's status sits between the tabs and the file buttons (issue #65).
    float right = r.right - 3 * 36 - 8;
    if (Document* active = app.ActiveDoc()) {
        const float chipW = PaintCodeStatus(app, *active, right, r);
        if (chipW > 0) right -= chipW + 8;
    }
    float x = r.left;
    const size_t n = app.docs.size();
    const float tabW = std::clamp((right - r.left) / std::max<size_t>(1, n), 90.0f, 200.0f);
    // When not every tab fits, start late enough that the active one is drawn: a narrow row
    // (both side panels open, a status chip beside it, issue #65) left it off the end.
    const size_t fits = std::max<size_t>(1, static_cast<size_t>((right - r.left) / tabW));
    const size_t first = app.activeDoc >= fits ? app.activeDoc - fits + 1 : 0;
    ui.PushClip(D2D1::RectF(r.left, r.top, right, r.bottom));
    for (size_t i = first; i < n && x < right; ++i) {
        Document& d = *app.docs[i];
        const Rect tr = MakeRect(x, r.top, tabW, kTabH);
        const bool on = i == app.activeDoc;
        bool hov = false, pr = false;
        const Rect closeR = MakeRect(tr.right - 30, tr.top + 5, 24, 24);
        const bool overClose = Contains(closeR, ui.in.mouseX, ui.in.mouseY);
        const Id tid = MakeId("doc.tab", reinterpret_cast<uintptr_t>(&d));
        // Over the close button the tab must not run its behaviour at all: Behavior claims
        // `active` on the press, and Hovered() then refuses every other id, so the close button
        // (handled below, after the tab) never saw its own click and the x did nothing. The tab
        // still reports hover there so the button stays drawn.
        if (!overClose || ui.active == tid) {
            if (ui.Behavior(tid, tr, &hov, &pr) && !overClose) app.activeDoc = i;
        } else {
            hov = ui.active == 0 && ui.Hovered(tid, tr);
        }
        if (on) {
            ui.FillRound(D2D1::RectF(tr.left, tr.top, tr.right - 2, tr.bottom + 6), 6, t.editor);
            ui.FillRound(D2D1::RectF(tr.left + 10, tr.top, tr.right - 12, tr.top + 2.5f), 1, t.accent);
        } else if (hov) {
            ui.FillRound(D2D1::RectF(tr.left, tr.top + 2, tr.right - 2, tr.bottom - 2), 4, t.subtleHover);
        }
        float lx = tr.left + 12;
        bool marked = false;
        const Color mark = CodeTabMark(app, d, marked);
        if (marked) {
            ui.FillRound(MakeRect(lx - 6, tr.top + 11, 3, 12), 1.5f, mark);
            lx += 2;
        }
        if (d.running) {
            ui.ProgressRing(lx + 5, (tr.top + tr.bottom) / 2, 5, t.accent);
            lx += 16;
        }
        ui.Text(d.title, D2D1::RectF(lx, tr.top, tr.right - 34, tr.bottom), on ? Font::BodyStrong : Font::Body,
                on ? t.text : t.textSecondary);
        // Dirty dot, which becomes the close button on hover (as in VS Code).
        // Issue #79: the button is drawn while the mouse is over it or it holds the press, not
        // only while the tab reports hover. Pressing it makes it `active`, after which the tab's
        // Hovered() is false; on a background tab the button then vanished before its release,
        // so only the active tab (always drawn) could be closed.
        const Id closeId = MakeId("doc.close", reinterpret_cast<uintptr_t>(&d));
        const bool closeShown = hov || on || ui.active == closeId || (overClose && ui.active == 0);
        if (d.Dirty() && !closeShown)
            ui.FillCircle(closeR.left + 12, closeR.top + 12, 3.5f, t.textSecondary);
        else if (closeShown) {
            if (d.Dirty() && !Contains(closeR, ui.in.mouseX, ui.in.mouseY))
                ui.FillCircle(closeR.left + 12, closeR.top + 12, 3.5f, t.textSecondary);
            else if (ui.Button(closeId, closeR, L"", L'\uE8BB', ButtonStyle::Subtle))
                app.Defer([&app, i] { app.CloseDocument(i); });
        }
        // A middle-click anywhere on a tab closes it, without making it the active one first.
        if (ui.in.middleReleased && ui.active == 0 && Contains(tr, ui.in.mouseX, ui.in.mouseY))
            app.Defer([&app, i] { app.CloseDocument(i); });
        if (hov && !d.path.empty()) ui.Tooltip(d.path);
        x += tabW;
    }
    ui.PopClip();
}

// The editor's and the grid's right-click menus (issue #30: app-drawn, were TrackPopupMenuEx).
void ShowEditorMenu(App& app, Document* d) {
    const bool sel = d->buffer.HasSelection();
    sqc::TextBuffer* b = &d->buffer;
    auto recase = [b](bool upper) {
        std::wstring s = b->SelectedText();
        for (auto& c : s) c = upper ? static_cast<wchar_t>(towupper(c)) : static_cast<wchar_t>(towlower(c));
        const sqc::TextPos a = b->SelStart();
        b->Insert(s);
        b->Select(a, b->caret);
    };
    std::vector<MenuItem> items;
    if (app.AssistantAvailable()) {
        items.push_back({L"Ask " + std::wstring(app.AssistantName()) + L" about the selection", {}, false, sel, [&app, b] { app.AskAssistant(L"", b->SelectedText(), false); }});
        items.push_back(MenuItem::Separator());
    }
    items.push_back({sel ? L"Execute selection" : L"Execute statement", L"F9", false, true, [&app] { app.ExecuteCurrent(); }});
    items.push_back({L"Run as script", L"F5", false, true, [&app] { app.RunScript(); }});
    // Issue #40: the same tab run by the connection's own client, for what only it understands
    // (SET, SPOOL and @ in SQL*Plus, DELIMITER and SOURCE in mysql); and the selection typed
    // into the terminal shown.
    if (app.Connected())
        items.push_back({L"Run in " + sqc::term::ConnectedClient(app.current).clientName, {}, false, true,
                         [&app] { app.RunTabInClient(); }});
    items.push_back({L"Send selection to terminal", {}, false, sel && !app.terminals.empty(), [&app] { app.SendSelectionToTerminal(); }});
    items.push_back({L"Explain plan", L"Shift+F9", false, true, [&app] { app.Explain(); }});
    items.push_back({L"Explain with statistics", L"Ctrl+Shift+F9", false, sqc::plan::CanRunWithStatistics(app.PlanServer()),
                     [&app] { app.Explain(true); }});  // issue #96
    items.push_back(MenuItem::Separator());
    items.push_back({L"Find\u2026", L"Ctrl+F", false, true, [&app] { app.OpenEditorFind(false); }});
    items.push_back({L"Replace\u2026", L"Ctrl+H", false, true, [&app] { app.OpenEditorFind(true); }});
    // Issue #122: a SQL Server code tab's procedure or function can be executed too (no debugger).
    if (app.Connected() && app.current.engine == sqc::EngineKind::SqlServer && d->code &&
        (d->code->object.type == sqc::ObjectType::Procedure || d->code->object.type == sqc::ObjectType::Function)) {
        const sqc::ObjectInfo o = d->code->object;
        items.push_back(MenuItem::Separator());
        items.push_back({L"Execute...", {}, false, true, [&app, o] { app.OpenCallDialog(o, {}, false); }});
    }
    // Issue #50: debugging, on Oracle. A SQL tab starts a run from its block; a code tab has
    // the breakpoints, toggled on the caret's line as well as in the gutter.
    if (app.Connected() && app.current.engine == sqc::EngineKind::Oracle) {
        items.push_back(MenuItem::Separator());
        if (!d->code) items.push_back({L"Debug", {}, false, app.CanDebug(), [&app] { app.StartDebug(); }});
        // A code tab's routine (or package): the Execute / Debug dialog builds the call (issue #51).
        using T = sqc::ObjectType;
        if (d->code && (d->code->object.type == T::Procedure || d->code->object.type == T::Function ||
                        d->code->object.type == T::Package)) {
            const sqc::ObjectInfo o = d->code->object;
            items.push_back({L"Execute...", {}, false, true, [&app, o] { app.OpenCallDialog(o, {}, false); }});
            items.push_back({L"Debug...", {}, false, app.CanDebug(), [&app, o] { app.OpenCallDialog(o, {}, true); }});
        }
        if (app.HasBreakpointGutter(*d))
            for (auto& item : app.BreakpointMenuItems(*d, d->buffer.caret.line)) items.push_back(std::move(item));
        if (app.DebugBarVisible()) {
            items.push_back({L"Run to cursor", L"Ctrl+F10", false, true, [&app] { app.DebugRunToCursor(); }});
            items.push_back({L"Stop debugging", L"Shift+F5", false, true, [&app] { app.StopDebug(); }});
        }
    }
    items.push_back(MenuItem::Separator());
    items.push_back({L"Cut", L"Ctrl+X", false, sel, [b] {
                         SetClipboardText(b->SelectedText());
                         b->Insert(L"");
                     }});
    items.push_back({L"Copy", L"Ctrl+C", false, sel, [b] { SetClipboardText(b->SelectedText()); }});
    items.push_back({L"Paste", L"Ctrl+V", false, true, [b] { b->Insert(GetClipboardText(false)); }});
    items.push_back({L"Select all", L"Ctrl+A", false, true, [b] { b->SelectAll(); }});
    items.push_back(MenuItem::Separator());
    items.push_back({L"Toggle comment", L"Ctrl+/", false, true, [b] { b->ToggleComment(L"-- "); }});
    items.push_back({sel ? L"Format selection" : L"Format SQL", L"Ctrl+Shift+F", false, true, [&app] { app.FormatSql(); }});
    items.push_back({L"Upper case", L"Ctrl+Shift+U", false, sel, [recase] { recase(true); }});
    items.push_back({L"Lower case", L"Ctrl+U", false, sel, [recase] { recase(false); }});
    app.ShowMenu(std::move(items));
}

// leading: a page's own commands for the row (Kill session, issue #59), above a separator.
void ShowGridMenu(App& app, ResultSet* rs, std::vector<MenuItem> leading = {}) {
    std::vector<MenuItem> items = std::move(leading);
    if (!items.empty()) items.push_back(MenuItem::Separator());
    items.push_back({L"Copy", L"Ctrl+C", false, true, [&app, rs] {
                         SetClipboardText(sqc::ToTsv(rs->data, GridSelection(rs->grid, rs->data), false));
                     }});
    items.push_back({L"Copy with headers", L"Ctrl+Shift+C", false, true, [&app, rs] {
                         SetClipboardText(sqc::ToTsv(rs->data, GridSelection(rs->grid, rs->data), true));
                     }});
    items.push_back({L"Copy as INSERT statements", {}, false, true, [&app, rs] {
                         // The grid does not know which table a result came from; a placeholder
                         // name the user replaces is more honest than a guess from the SQL.
                         const sqc::CellRange sel = GridSelection(rs->grid, rs->data);
                         std::wstring cols;
                         for (int c = sel.col0; c <= sel.col1; ++c) {
                             if (!cols.empty()) cols += L", ";
                             cols += sqc::QuoteIdentifier(Widen(rs->data.columns[c].name), app.CurrentDialect());
                         }
                         std::wstring out;
                         for (int r = sel.row0; r <= sel.row1 && !sel.Empty(); ++r) {
                             std::string values;
                             for (int c = sel.col0; c <= sel.col1; ++c) {
                                 if (!values.empty()) values += ", ";
                                 values += sqc::SqlLiteral(rs->data.rows[r][c], rs->data.columns[c].numeric);
                             }
                             out += L"INSERT INTO table_name (" + cols + L") VALUES (" + Widen(values) + L");\r\n";
                         }
                         SetClipboardText(out);
                     }});
    items.push_back({L"Copy all rows", {}, false, true, [&app, rs] { app.CopyResult(*rs, true); }});
    items.push_back(MenuItem::Separator());
    items.push_back({L"View value\u2026", L"Enter", false, true, [&app, rs] {
                         // Issue #97: the viewer works out whether rs is one of a tab's results.
                         if (!GridSelection(rs->grid, rs->data).Empty())
                             app.OpenValueViewer(app.ActiveDoc(), *rs, rs->grid.curRow, rs->grid.curCol);
                     }});
    items.push_back({L"Export\u2026", {}, false, true, [&app, rs] { app.ExportResult(*rs); }});
    app.ShowMenu(std::move(items));
}
void PaintMessages(App& app, Document& d, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    static float scroll = 0;
    ui.Fill(r, t.grid);
    if (d.messages.empty()) {
        ui.Text(d.running ? L"Running\u2026" : L"No messages.", D2D1::RectF(r.left + 16, r.top + 8, r.right, r.top + 36), Font::Body,
                t.textSecondary);
        return;
    }
    const float itemH = 50;
    const float contentH = d.messages.size() * itemH + 8;
    if (ui.Hovered(MakeId("messages"), r)) scroll -= ui.in.wheel * itemH * 2;
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, contentH - RectHeight(r)));
    ui.PushClip(r);
    for (size_t i = 0; i < d.messages.size(); ++i) {
        const MessageLine& m = d.messages[i];
        const float y = r.top + 4 + i * itemH - scroll;
        if (y + itemH < r.top || y > r.bottom) continue;
        const Rect row = D2D1::RectF(r.left + 4, y, r.right - 16, y + itemH);
        // Hover only, not Behavior: a row that took the press would become `active` and make
        // the Explain button on it unclickable. Still hovered while that button is held, so
        // the button stays drawn until its release.
        const bool hov = ui.layer == ui.inputLayer && Contains(row, ui.in.mouseX, ui.in.mouseY) &&
                         (ui.active == 0 || ui.active == MakeId("message.explain", i));
        if (hov) ui.FillRound(row, 4, t.subtleHover);
        const wchar_t glyph = m.kind == MessageLine::Kind::Error ? L'\uEA39' : m.kind == MessageLine::Kind::Ok ? L'\uE930' : L'\uE946';
        const Color c = m.kind == MessageLine::Kind::Error ? t.danger : m.kind == MessageLine::Kind::Ok ? t.success : t.textSecondary;
        ui.Glyph(glyph, MakeRect(row.left + 8, y + 6, 20, 20), c);
        ui.Text(m.text, D2D1::RectF(row.left + 40, y + 4, row.right - 8, y + 26),
                m.kind == MessageLine::Kind::Error ? Font::BodyStrong : Font::Body, m.kind == MessageLine::Kind::Error ? t.danger : t.text);
        // "Explain this error" (issue #13): the error and the statement go to the assistant.
        const bool explainable = m.kind == MessageLine::Kind::Error && app.AssistantAvailable() &&
                                 !(app.Connected() && app.AssistantAccess() == sqc::assistant::Access::Off);
        const float textRight = explainable && hov ? row.right - 96 : row.right - 8;
        if (!m.sql.empty()) {
            // One line of a fixed-height row: line breaks drawn as arrows, so a statement's or
            // DBMS_OUTPUT's later lines (issue #52) are not cut off unseen. Double-click shows them.
            std::wstring shown;
            for (size_t k = 0; k < m.sql.size() && shown.size() < 400; ++k) {
                if (m.sql[k] == L'\r') continue;
                if (m.sql[k] == L'\n')
                    shown += L"  \u21B5  ";
                else
                    shown += m.sql[k];
            }
            ui.Text(shown, D2D1::RectF(row.left + 40, y + 26, textRight, y + 44), Font::Mono, t.textSecondary);
        }
        bool overExplain = false;
        if (explainable && hov) {
            const Rect er = MakeRect(row.right - 90, y + 9, 84, 30);
            overExplain = Contains(er, ui.in.mouseX, ui.in.mouseY);
            if (ui.Button(MakeId("message.explain", i), er, L"Explain", L'\uE8BD', ButtonStyle::Standard)) {
                const std::wstring sql = m.sql.rfind(L"(", 0) == 0 ? std::wstring() : m.sql;  // "(object browser)" is not SQL
                app.AskAssistant(L"This failed with:\n" + m.text + L"\nExplain the error and how to fix it.", sql, true);
            }
            if (overExplain) ui.Tooltip(L"Ask " + std::wstring(app.AssistantName()) + L" to explain this error");
        }
        if (hov && !overExplain && ui.in.doubleClick)
            app.ShowValue(m.kind == MessageLine::Kind::Error ? L"Error" : L"Message", m.text + L"\n\n" + m.sql);
        if (hov && ui.in.rightReleased) SetClipboardText(m.text);
        if (hov && !overExplain) ui.Tooltip(L"Double-click to see it in full; right-click copies the message");
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("messages.scroll"), D2D1::RectF(r.right - 12, r.top, r.right, r.bottom), scroll, contentH, RectHeight(r));
}

void PaintResults(App& app, Document& d, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const int nResults = static_cast<int>(d.results.size());
    // Issue #104: a script run as text has one Output tab (-1) in place of its results' tabs.
    d.resultTab = d.textOutput && d.resultTab < nResults ? -1 : std::clamp(d.resultTab, 0, nResults);
    std::vector<int> shownTabs;
    if (d.textOutput)
        shownTabs = {-1, nResults};
    else
        for (int i = 0; i <= nResults; ++i) shownTabs.push_back(i);

    // Result tabs: Result 1..n (or Explain plan), Messages, then the terminals (issue #36).
    Terminal* term = app.ShownTerminal();
    auto resultLabel = [&](int i) -> std::wstring {
        if (i == -1) return L"Output";
        if (i == nResults) return L"Messages";
        // Issue #121: an explain with statistics on SQL Server has the query's own rows too.
        if (d.results[i]->explain && (nResults == 1 || d.running || app.PlanOf(d, *d.results[i])))
            return nResults == 1 ? L"Explain plan" : L"Explain " + std::to_wstring(i + 1);
        return L"Result " + std::to_wstring(i + 1);
    };
    auto termLabel = [](const Terminal& tm) { return tm.exited ? tm.name + L" (ended)" : tm.name; };
    const float ew = ui.ButtonWidth(L"Export", L'\uEDE1'), cw = ui.ButtonWidth(L"Copy", L'\uE8C8');

    // Issue #110: the tabs stop short of the + and of what is on the right - the terminal's
    // full-page button, or Copy and Export. With two or three terminals in a narrow dock the
    // last tab ran under the full-page button and its x sat on top of it, so a click meant to
    // enlarge the terminal closed it. Too many to fit: the widest are narrowed first, down to
    // a floor that keeps a terminal tab's icon and x (the label trims with an ellipsis), and
    // whatever still overflows is clipped rather than drawn under another control.
    const float rightReserve = term ? 36.0f : ew + cw + 4;
    const float tabsRight = r.right - rightReserve - 8 - 36;  // the + button's 32, and a gap
    std::vector<float> widths, floors;
    for (int i : shownTabs) {
        const bool errors = i == nResults && d.runFailed > 0;
        widths.push_back(ui.Measure(resultLabel(i), Font::BodyStrong) + (errors ? 44.0f : 28.0f));
        floors.push_back(std::min(widths.back(), errors ? 70.0f : 56.0f));
    }
    for (const auto& tp : app.terminals) {
        const float w = ui.Measure(termLabel(*tp), Font::BodyStrong) + 30 + 30;  // icon at the left, close at the right
        widths.push_back(tp->renaming ? std::max(w, 180.0f) + 2 : w);
        floors.push_back(tp->renaming ? widths.back() : std::min(w, 96.0f));
    }
    const float space = tabsRight - r.left - 2.0f * static_cast<float>(widths.size());
    float total = 0;
    for (float w : widths) total += w;
    if (total > space && !widths.empty()) {
        // The cap: the widest width such that every tab at min(natural, max(cap, floor)) fits.
        auto fitted = [&](float cap) {
            float s = 0;
            for (size_t k = 0; k < widths.size(); ++k) s += std::min(widths[k], std::max(cap, floors[k]));
            return s;
        };
        float lo = 0, hi = *std::max_element(widths.begin(), widths.end());
        for (int it = 0; it < 30; ++it) {
            const float mid = (lo + hi) / 2;
            (fitted(mid) <= space ? lo : hi) = mid;
        }
        for (size_t k = 0; k < widths.size(); ++k) widths[k] = std::min(widths[k], std::max(lo, floors[k]));
    }
    ui.PushClip(D2D1::RectF(r.left, r.top, tabsRight, r.top + kTabH));
    size_t slot = 0;
    float x = r.left;
    for (int i : shownTabs) {
        const std::wstring label = resultLabel(i);
        const bool on = i == d.resultTab && !term;
        const bool errors = i == nResults && d.runFailed > 0;
        const float w = widths[slot++];
        if (x >= tabsRight) {  // clipped off entirely (issue #110): nothing to draw or click
            x += w + 2;
            continue;
        }
        const Rect tr = MakeRect(x, r.top, std::min(w, tabsRight - x), kTabH);
        bool hov = false, pr = false;
        if (ui.Behavior(MakeId("result.tab", i), tr, &hov, &pr)) {
            d.resultTab = i;
            app.shownTerminal = -1;
            app.terminalMaximized = false;
        }
        if (hov && !on) ui.FillRound(D2D1::RectF(tr.left, tr.top + 3, tr.right, tr.bottom - 3), 4, t.subtleHover);
        ui.Text(label, D2D1::RectF(tr.left + 14, tr.top, tr.right, tr.bottom), on ? Font::BodyStrong : Font::Body,
                on ? t.text : t.textSecondary);
        if (errors) ui.FillCircle(tr.right - 18, (tr.top + tr.bottom) / 2, 4, t.danger);
        if (on) ui.FillRound(D2D1::RectF(tr.left + 12, tr.bottom - 3, tr.right - 12, tr.bottom), 1.5f, t.accent);
        if (hov && i >= 0 && i < nResults) ui.Tooltip(d.results[i]->statement.substr(0, 200));
        if (hov && i == -1) ui.Tooltip(L"The script's results as text. Double-click a table to open it in a grid");
        x += w + 2;
    }
    // A terminal's tab: its program's name, and a close button that shows on the selected or
    // hovered one, as on the editor's tabs.
    for (size_t i = 0; i < app.terminals.size(); ++i) {
        Terminal& tm = *app.terminals[i];
        const std::wstring label = termLabel(tm);
        const bool on = term == &tm;
        const float w = widths[slot++];
        // Renaming (issue #39): a box in the tab's place until Enter, Escape or a click away.
        if (tm.renaming) {
            const Id rid = MakeId("term.rename", tm.id);
            const Rect box = MakeRect(x + 2, r.top + 3, w - 2, kTabH - 6);
            ui.TextBox(rid, box, tm.renameText, tm.renameState, L"Name");
            if (!ui.IsFocused(rid)) app.FinishRenameTerminal(tm, true);
            x += w + 2;
            continue;
        }
        if (x >= tabsRight) {  // clipped off entirely (issue #110)
            x += w + 2;
            continue;
        }
        const Rect tr = MakeRect(x, r.top, std::min(w, tabsRight - x), kTabH);
        const Rect xr = MakeRect(tr.right - 30, tr.top + 6, 22, kTabH - 12);
        bool hov = false, pr = false;
        const bool overClose = Contains(xr, ui.in.mouseX, ui.in.mouseY);
        const Id tabId = MakeId("term.tab", tm.id);
        const Id closeId = MakeId("term.close", tm.id);
        // Issue #103: the same trap the code tabs fell into. Over the x the tab must not run its
        // behaviour: Behavior claims `active` on the press, Hovered() then refuses every other id,
        // and the close button (after the tab) never saw its own click - so the x did nothing on
        // any terminal, and only the right-click menu's Close worked. The tab still reports hover
        // there so the button stays drawn.
        if (!overClose || ui.active == tabId) {
            if (ui.Behavior(tabId, tr, &hov, &pr) && !overClose) {
                app.shownTerminal = static_cast<int>(i);
                ui.ClaimFocus(TerminalId(tm));
            }
        } else {
            hov = ui.active == 0 && ui.Hovered(tabId, tr);
        }
        // Double-click renames; right-click is the terminal's menu (issue #39).
        if (hov && !overClose && ui.in.doubleClick) {
            const size_t index = i;
            app.Defer([&app, index] { app.StartRenameTerminal(index); });
        }
        if (hov && ui.in.rightReleased) {
            const size_t index = i;
            app.shownTerminal = static_cast<int>(i);
            app.Defer([&app, index, tr] { app.ShowTerminalContextMenu(index, &tr); });
        }
        if (hov && !on) ui.FillRound(D2D1::RectF(tr.left, tr.top + 3, tr.right, tr.bottom - 3), 4, t.subtleHover);
        // Logged in to a connection (issue #38): the icon in its environment's colour, so a
        // Production session is as plain here as in the title bar.
        const bool tagged = tm.environment != sqc::Environment::None;
        ui.Glyph(tm.database ? L'\uE968' : L'\uE756', MakeRect(tr.left + 10, tr.top, 16, kTabH),
                 tagged ? t.EnvironmentColor(tm.environment) : on ? t.text : t.textSecondary, Font::IconSmall);
        ui.Text(label, D2D1::RectF(tr.left + 30, tr.top, tr.right - 26, tr.bottom), on ? Font::BodyStrong : Font::Body,
                on ? t.text : t.textSecondary);
        // Drawn while it holds the press too, or a background tab's x would vanish before its
        // release (issue #79 on the code tabs).
        if (on || hov || ui.active == closeId || (overClose && ui.active == 0)) {
            bool xh = false, xp = false;
            if (ui.Behavior(closeId, xr, &xh, &xp)) {
                const size_t index = i;
                app.Defer([&app, index] { app.CloseTerminal(index); });
            }
            if (xh) ui.FillRound(xr, 4, xp ? t.subtlePressed : t.subtleHover);
            ui.Glyph(L'\uE711', xr, t.textSecondary, Font::IconSmall);
            if (xh) ui.Tooltip(tm.exited ? L"Close" : L"Close - ends the program");
        }
        if (on)
            ui.FillRound(D2D1::RectF(tr.left + 12, tr.bottom - 3, tr.right - 12, tr.bottom), 1.5f,
                         tm.environment == sqc::Environment::Production ? t.EnvironmentColor(tm.environment) : t.accent);
        if (hov && !overClose && !tm.screen.Title().empty()) ui.Tooltip(tm.screen.Title());
        x += w + 2;
    }
    ui.PopClip();
    {
        const Rect nr = MakeRect(std::min(x, tabsRight) + 2, r.top + 2, 32, 30);
        // Issue #37: a choice of profiles - the shells and database clients found here, and the
        // user's own - rather than PowerShell alone.
        if (ui.Button(MakeId("term.new"), nr, L"", L'\uE710', ButtonStyle::Subtle)) app.Defer([&app, nr] { app.ShowTerminalMenu(nr); });
        if (ui.Hovered(MakeId("term.new"), nr)) ui.Tooltip(L"New terminal");
    }
    if (term) {
        // The terminal over the whole editor, and back (issue #36's "full page").
        const Rect mr = MakeRect(r.right - 36, r.top + 1, 36, 32);
        if (ui.Button(MakeId("term.max"), mr, L"", app.terminalMaximized ? L'\uE73F' : L'\uE740', ButtonStyle::Subtle))
            app.terminalMaximized = !app.terminalMaximized;
        if (ui.Hovered(MakeId("term.max"), mr)) ui.Tooltip(app.terminalMaximized ? L"Show the editor again" : L"Full page");
        PaintTerminal(app, *term, D2D1::RectF(r.left, r.top + kTabH, r.right, r.bottom));
        return;
    }
    // Copy / Export on the right, for the visible result set.
    // The Output tab (issue #104): Copy takes the whole log; there is nothing to export as CSV.
    const bool outputTab = d.resultTab == -1;
    ResultSet* rs = d.resultTab >= 0 && d.resultTab < nResults ? d.results[d.resultTab].get() : nullptr;
    if (ui.Button(MakeId("result.export"), MakeRect(r.right - ew, r.top + 1, ew, 32), L"Export", L'\uEDE1', ButtonStyle::Subtle,
                  rs && !rs->data.columns.empty()))
        app.ExportResult(*rs);
    if (ui.Button(MakeId("result.copy"), MakeRect(r.right - ew - cw - 4, r.top + 1, cw, 32), L"Copy", L'\uE8C8',
                  ButtonStyle::Subtle, (rs && !rs->data.columns.empty()) || (outputTab && !d.output.empty()))) {
        if (rs)
            app.CopyResult(*rs, true);
        else
            CopyScriptOutput(d);
    }

    const Rect body = D2D1::RectF(r.left, r.top + kTabH, r.right, r.bottom);
    if (outputTab) {
        PaintScriptOutput(app, d, body);
    } else if (d.resultTab == nResults && (nResults > 0 || !d.messages.empty())) {
        PaintMessages(app, d, body);
    } else if (rs) {
        if (rs->explain && PaintPlanView(app, d, *rs, body)) return;  // issue #96: the plan as a tree
        // Issue #89: the filter, record view and fetch buttons above the grid.
        PaintResultStrip(app, d, *rs, D2D1::RectF(body.left, body.top, body.right, body.top + ResultStripHeight()));
        const Rect gridR = D2D1::RectF(body.left, body.top + ResultStripHeight(), body.right, body.bottom);
        if (rs->recordView) {
            PaintRecordView(app, &d, *rs, gridR);
            return;
        }
        // Issue #85: while editing, the rows keep their places (the edits are kept by row number),
        // so no sorting; the grid tints what has changed.
        const bool editing = rs->edit.status == ResultEdit::Status::On;
        rs->grid.sortable = !d.running && !editing;
        if (editing) {
            ResultEdit* e = &rs->edit;
            rs->grid.mark = [e](int row, int col) {
                if (e->deleted.count(row)) return 3;
                if (static_cast<size_t>(row) >= e->fetchedRows) return 2;
                return e->originals.count({row, col}) ? 1 : 0;
            };
        } else {
            rs->grid.mark = nullptr;
        }
        const GridEvents ev = DataGrid(ui, MakeId("grid", reinterpret_cast<uintptr_t>(rs)), gridR, rs->data, rs->grid);
        if (editing) {
            if (ev.openRow >= 0 && !d.running) app.BeginCellEdit(*rs, ev.openRow, ev.openCol);
            if (ev.deletePressed && !d.running) app.DeleteEditRows(*rs);
            if (!d.running && ui.in.ctrl && ui.IsFocused(MakeId("grid", reinterpret_cast<uintptr_t>(rs))) &&
                std::find(ui.in.keys.begin(), ui.in.keys.end(), static_cast<UINT>('0')) != ui.in.keys.end()) {
                app.BeginCellEdit(*rs, rs->grid.curRow, rs->grid.curCol);
                app.FinishCellEdit(*rs, true, true);
            }
            PaintCellEditor(app, d, *rs);
            if (ev.contextMenu) {
                ResultSet* p = rs;
                std::vector<MenuItem> lead;
                lead.push_back({L"Edit cell", L"F2", false, !d.running, [&app, p] { app.BeginCellEdit(*p, p->grid.curRow, p->grid.curCol); }});
                lead.push_back({L"Set to NULL", L"Ctrl+0", false, !d.running, [&app, p] {
                                    app.BeginCellEdit(*p, p->grid.curRow, p->grid.curCol);
                                    app.FinishCellEdit(*p, true, true);
                                }});
                lead.push_back({L"Add row", {}, false, !d.running, [&app, p] { app.AddEditRow(*p); }});
                lead.push_back({L"Delete rows", L"Delete", false, !d.running, [&app, p] { app.DeleteEditRows(*p); }});
                ShowGridMenu(app, rs, std::move(lead));
            }
            return;
        }
        if (ev.sortClicked >= 0) {
            // Ascending, descending, then back to the order fetched.
            sqc::RowView& v = rs->view;
            if (v.sortColumn != ev.sortClicked) {
                v.sortColumn = ev.sortClicked;
                v.descending = false;
            } else if (!v.descending) {
                v.descending = true;
            } else {
                v.sortColumn = -1;
            }
            app.ApplyResultView(*rs);
            rs->grid.curCol = rs->grid.ancCol = ev.sortClicked;
        }
        if (ev.openRow >= 0) app.OpenValueViewer(&d, *rs, ev.openRow, ev.openCol);  // issue #97
        if (ev.contextMenu) ShowGridMenu(app, rs);
    }
    if (nResults == 0 && d.messages.empty() && !outputTab) {
        ui.Fill(body, t.grid);
        const wchar_t* hint = d.running ? L"Running\u2026"
                              : app.Connected() ? L"Run the statement at the caret with F9 (or Ctrl+Enter), the whole script with F5."
                                                : L"Connect to a database to run SQL: click \u201CNot connected\u201D at the top.";
        ui.Text(hint, D2D1::RectF(body.left, body.top, body.right, body.bottom), Font::Body, t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_CENTER);
    }
}

void PaintStatusBar(App& app, Document& d, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.Line(r.left, r.top + 0.5f, r.right, r.top + 0.5f, t.divider);
    float x = r.left + 4;
    std::wstring left;
    if (d.running) {
        ui.ProgressRing(x + 6, (r.top + r.bottom) / 2, 5, t.accent);
        x += 18;
        left = L"Running\u2026  " + sqc::FormatDuration(app.Now() - d.runStarted);
        if (d.runStatements.size() > 1)
            left += L"  \u00B7  statement " + std::to_wstring(std::min<size_t>(d.runOk + d.runFailed + 1, d.runStatements.size())) +
                    L" of " + std::to_wstring(d.runStatements.size());
    } else {
        left = d.runSummary;
    }
    std::vector<std::wstring> parts;
    if (!left.empty()) parts.push_back(left);
    // The good news the banner leaves out (issue #17): the tab and the database agree.
    if (d.code && d.code->state == CodeLink::State::Same && !d.running) {
        const std::wstring branch = app.git.BranchLabel();
        parts.push_back(d.path.empty() || branch.empty() ? L"Matches the database" : L"Matches the database  \u00B7  git " + branch);
    }
    const ResultSet* rs = d.resultTab >= 0 && d.resultTab < static_cast<int>(d.results.size()) ? d.results[d.resultTab].get() : nullptr;
    if (rs && !d.running) {
        if (rs->data.limited)
            parts.push_back(L"More rows available \u2014 fetch limit " + sqc::FormatCount(app.settings.fetchLimit));
        else if (rs->data.complete)
            parts.push_back(L"All rows fetched");
        const std::wstring figures = SelectionFigures(*rs);  // issue #89
        if (!figures.empty()) parts.push_back(figures);
    }
    std::wstring status;
    for (const auto& p : parts) status += (status.empty() ? L"" : L"  \u00B7  ") + p;
    ui.Text(status, D2D1::RectF(x, r.top, r.right - 320, r.bottom), Font::Caption,
            d.runFailed > 0 && !d.running ? t.danger : t.textSecondary);

    std::wstring right = L"Ln " + std::to_wstring(d.buffer.caret.line + 1) + L", Col " + std::to_wstring(d.buffer.caret.col + 1);
    if (rs && !rs->data.rows.empty())
        right += L"  \u00B7  Row " + sqc::FormatCount(rs->grid.curRow + 1) + L" of " + sqc::FormatCount(rs->data.rows.size()) +
                 (rs->view.filter.empty() ? L"" : L" (filtered)");
    ui.Text(right, D2D1::RectF(r.right - 320, r.top, r.right - 8, r.bottom), Font::Caption, t.textSecondary,
            DWRITE_TEXT_ALIGNMENT_TRAILING);
}

// The drag handle on the right edge of a left-hand panel - the assistant's splitter, mirrored
// (issue #20).
// `split` is the gap beside the panel, `panelLeft` where the panel starts; `width` is the
// setting it writes, saved when the drag ends.
void LeftSplitter(App& app, Id id, const Rect& split, float panelLeft, float& width, float minW, float maxW) {
    Ui& ui = app.ui;
    bool hov = false, pr = false;
    // Read before Behavior: it clears `active` on the release, so asking afterwards whether
    // this handle was the one let go never says yes, and the new width was not saved.
    const bool dragging = ui.active == id;
    ui.Behavior(id, split, &hov, &pr);
    if (ui.active == id && ui.in.leftDown) {
        width = std::clamp(ui.in.mouseX - panelLeft - 6, minW, maxW);
        ui.RequestAnimationFrame();
    }
    if (dragging && ui.in.leftReleased) app.SaveSettings();
    if (hov || ui.active == id) {
        ui.SetCursorShape(IDC_SIZEWE);
        const float cx = (split.left + split.right) / 2, cy = (split.top + split.bottom) / 2;
        ui.FillRound(D2D1::RectF(cx - 1.5f, cy - 20, cx + 1.5f, cy + 20), 1.5f, app.theme.textTertiary);
    }
}

}  // namespace

// The results grid's menu, for other grids built on ResultSet (the schema browser's tabs, issue #34).
void ShowResultGridMenu(App& app, ResultSet* rs, std::vector<MenuItem> leading) { ShowGridMenu(app, rs, std::move(leading)); }

void PaintEditorPage(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    Document* doc = app.ActiveDoc();
    const bool connected = app.Connected();
    const bool running = doc && doc->running;

    // Caption: what this connection is, and the transaction state - the line Toad users read
    // before every commit.
    std::wstring caption;
    if (connected) {
        caption = app.serverVersion;
        if (!app.schemaName.empty())
            caption += (app.current.engine == sqc::EngineKind::Sqlite ? L"  \u00B7  " : L"  \u00B7  default schema ") + app.schemaName;
        if (!app.databaseName.empty()) caption += L"  \u00B7  database " + app.databaseName;  // issue #117
        caption += app.autocommit ? L"  \u00B7  autocommit on" : L"  \u00B7  autocommit off";
        caption += L"  \u00B7  " + (app.pendingChanges ? TransactionWords(true, app.pendingLocksOnly) : std::wstring(L"no open transaction"));
    } else if (app.connecting) {
        caption = L"Connecting to " + app.current.name + L"\u2026";
    } else {
        caption = L"Not connected";
    }
    const Command commands[] = {
        {MakeId("cmd.exec"), L"Execute", L'\uE768', connected && !running, ButtonStyle::Accent, L"Execute the statement at the caret (F9)"},
        {MakeId("cmd.script"), L"Run script", L'\uE8FD', connected && !running, ButtonStyle::Subtle, L"Run every statement (F5)"},
        {MakeId("cmd.stop"), L"Stop", L'\uE71A', running, ButtonStyle::Subtle, L"Cancel the running statement (Ctrl+Break)"},
        {MakeId("cmd.explain"), L"Explain", L'\uE9D9', connected && !running, ButtonStyle::Subtle, L"Show the plan (Shift+F9); run it with statistics: Ctrl+Shift+F9"},
        {MakeId("cmd.commit"), L"Commit", L'\uE73E', connected && !running && !app.autocommit, ButtonStyle::Subtle, L"Commit the transaction"},
        {MakeId("cmd.rollback"), L"Rollback", L'\uE7A7', connected && !running && !app.autocommit, ButtonStyle::Subtle, L"Roll back the transaction"},
    };
    int clicked = -1;
    const float top = PageHeader(app, c, L"SQL editor", caption, commands, &clicked);
    switch (clicked) {
        case 0: app.ExecuteCurrent(); break;
        case 1: app.RunScript(); break;
        case 2: app.StopRun(); break;
        case 3: app.Explain(); break;
        case 4: app.Commit(); break;
        case 5: app.Rollback(); break;
    }

    const Rect area = D2D1::RectF(c.left + 20, top, c.right - 20, c.bottom - kStatusH);
    if (doc && app.terminalMaximized && app.ShownTerminal()) {
        // The terminal full page (issue #36): the whole work area, past the object tree and the
        // dock. The editor is not drawn, so it must not keep the keyboard either.
        const Id editorId = MakeId("editor", reinterpret_cast<uintptr_t>(doc));
        if (ui.focus == 0 || ui.focus == editorId) ui.ClaimFocus(TerminalId(*app.ShownTerminal()));
        PaintResults(app, *doc, D2D1::RectF(area.left, area.top, area.right, area.bottom - 4));
        PaintStatusBar(app, *doc, D2D1::RectF(c.left + 20, c.bottom - kStatusH, c.right - 20, c.bottom));
        return;
    }
    // The open connections first: the tabs and tree to their right are the selected one's.
    // Both left panels size like the assistant: the 12px gap to a panel's right is its handle.
    // Together they leave the editor at least kKeepForEditor, besides whatever the assistant
    // takes: capped one at a time at a share of the window, two wide panels and the assistant
    // squeezed the editor until its result-tab labels ran into each other.
    constexpr float kKeepForEditor = 420;
    constexpr float kTreeStripW = 48;  // the hidden object tree's strip: as wide as the collapsed Connections one
    const float panelBottom = area.bottom - 8;
    const float assistantTakes = app.settings.dockVisible ? std::max(280.0f, app.settings.assistantWidth) + 12 : kTreeStripW + 12;  // the dock, or its strip (issue #133)
    const float spare = std::max(0.0f, RectWidth(area) - kKeepForEditor - assistantTakes - 24);  // 24: the two gaps
    const float treeShown = app.settings.treeVisible ? std::clamp(app.settings.treeWidth, 180.0f, 640.0f) : kTreeStripW;
    const float connMax = std::clamp(spare - treeShown, 160.0f, 480.0f);
    const float connW = PaintConnectionsPanel(app, D2D1::RectF(area.left, area.top, area.right, panelBottom), connMax);
    float left = area.left + connW;
    if (app.settings.connectionsExpanded)
        LeftSplitter(app, MakeId("conns.split"), D2D1::RectF(left, area.top, left + 12, panelBottom), area.left,
                     app.settings.connectionsWidth, 160.0f, connMax);
    left += 12;
    if (app.settings.treeVisible) {
        const float treeMax = std::clamp(spare - connW, 180.0f, 640.0f);
        const float treeW = std::round(std::clamp(app.settings.treeWidth, 180.0f, treeMax));
        PaintTree(app, D2D1::RectF(left, area.top, left + treeW, panelBottom));
        LeftSplitter(app, MakeId("tree.split"), D2D1::RectF(left + treeW, area.top, left + treeW + 12, panelBottom), left,
                     app.settings.treeWidth, 180.0f, treeMax);
        left += treeW + 12;
    } else {
        // Issues #129 and #130: hidden, the tree was a bare button at left - 8, inside the gap
        // after the Connections strip and on the page's own background. Next to that strip it
        // read as a darker half of it rather than a second panel, and nothing said what it
        // would show. Now it is a strip of its own, drawn as the collapsed Connections panel
        // is (card fill and stroke, the toggle at the top, its name written down it), with the
        // same 12 px gap either side as the expanded tree has. A click anywhere on it shows the tree.
        const Rect strip = D2D1::RectF(left, area.top, left + kTreeStripW, panelBottom);
        ui.FillRound(strip, 6, t.card);
        ui.StrokeRound(Inflate(strip, -0.5f, -0.5f), 6, t.cardStroke);
        bool show = false;
        const Rect button = MakeRect(strip.left + 8, strip.top + 4, 32, 32);
        show |= ui.Button(MakeId("tree.show"), button, L"", L'\uE76C', ButtonStyle::Subtle);
        const Rect rest = D2D1::RectF(strip.left, button.bottom, strip.right, strip.bottom);
        bool hov = false, pr = false;
        show |= ui.Behavior(MakeId("tree.strip"), rest, &hov, &pr);
        if (hov) ui.FillRound(Inflate(rest, -6, -4), 6, pr ? t.subtlePressed : t.subtleHover);
        constexpr std::wstring_view kName = L"Object Panel";
        const float len = std::ceil(ui.Measure(kName, Font::Body)) + 2;
        if (button.bottom + 8 + len <= strip.bottom - 4)
            ui.TextVertical(kName, D2D1::RectF(strip.left + 14, button.bottom + 12, strip.right - 10, button.bottom + 12 + len), Font::Body,
                            t.textSecondary);
        if (ui.Hovered(MakeId("tree.show"), button) || hov) ui.Tooltip(L"Show the object tree");
        if (show) {
            app.settings.treeVisible = true;
            app.SaveSettings();
        }
        left += kTreeStripW + 12;
    }
    if (!doc) return;

    // The dock on the right, opposite the object tree, with a splitter to size it: the
    // assistant (issue #13) and source control (issue #27) as tabs. Source control was a page
    // of its own, which meant leaving the editor to see what a save had changed or to commit;
    // here it sits beside the code it is about. Without an API key the assistant leaves no
    // trace (issue #15), so the dock is source control alone.
    float right = area.right;
    {
        if (app.settings.dockVisible) {
            const float maxW = std::max(300.0f, (area.right - left) * 0.6f);
            const float panelW = std::round(std::clamp(app.settings.assistantWidth, 280.0f, maxW));
            const Rect panel = D2D1::RectF(area.right - panelW, area.top, area.right, area.bottom - 8);
            const Rect split = D2D1::RectF(panel.left - 12, area.top, panel.left, area.bottom - 8);
            bool sh = false, sp = false;
            const Id splitId = MakeId("assistant.split");
            const bool dragging = ui.active == splitId;  // before Behavior clears it (see LeftSplitter)
            ui.Behavior(splitId, split, &sh, &sp);
            if (ui.active == splitId && ui.in.leftDown) {
                app.settings.assistantWidth = std::clamp(area.right - ui.in.mouseX - 6, 280.0f, maxW);
                ui.RequestAnimationFrame();
            }
            if (dragging && ui.in.leftReleased) app.SaveSettings();
            if (sh || ui.active == splitId) {
                ui.SetCursorShape(IDC_SIZEWE);
                const float cx = (split.left + split.right) / 2, cy = (split.top + split.bottom) / 2;
                ui.FillRound(D2D1::RectF(cx - 1.5f, cy - 20, cx + 1.5f, cy + 20), 1.5f, t.textTertiary);
            }
            if (app.settings.dockTab == Settings::DockTab::Debug && app.DebugBarVisible())
                PaintDebugPanel(app, panel);  // issue #52
            else if (app.settings.dockTab == Settings::DockTab::Assistant && app.AssistantAvailable())
                PaintAssistantPanel(app, *doc, panel);
            else
                PaintSourceControlPanel(app, panel);
            right = split.left;
        } else {
            // Issue #133: collapsed, the dock was a button per tab on the page's own background,
            // half outside the window's content edge. Source control's icon (U+E895) is the
            // sync arrows, so on its own it read as a refresh button, and it looked nothing like
            // the collapsed Connections and Object panels opposite. Now it is the same strip
            // as those (card fill and stroke, the toggle at the top, its name down it, 12 px from
            // the editor), and a click anywhere on it shows the dock on the tab it had last.
            // Without an API key the dock is source control alone (issue #15), so it says so.
            const Rect strip = D2D1::RectF(area.right - kTreeStripW, area.top, area.right, panelBottom);
            ui.FillRound(strip, 6, t.card);
            ui.StrokeRound(Inflate(strip, -0.5f, -0.5f), 6, t.cardStroke);
            bool show = false;
            const Rect button = MakeRect(strip.left + 8, strip.top + 4, 32, 32);
            show |= ui.Button(MakeId("dock.show"), button, L"", L'\uE76B', ButtonStyle::Subtle);
            const Rect rest = D2D1::RectF(strip.left, button.bottom, strip.right, strip.bottom);
            bool hov = false, pr = false;
            show |= ui.Behavior(MakeId("dock.strip"), rest, &hov, &pr);
            if (hov) ui.FillRound(Inflate(rest, -6, -4), 6, pr ? t.subtlePressed : t.subtleHover);
            const bool assistant = app.AssistantAvailable();
            const std::wstring_view name = assistant ? L"Assistant & Source Control" : L"Source Control";
            const float len = std::ceil(ui.Measure(name, Font::Body)) + 2;
            if (button.bottom + 8 + len <= strip.bottom - 4)
                ui.TextVertical(name, D2D1::RectF(strip.left + 14, button.bottom + 12, strip.right - 10, button.bottom + 12 + len),
                                Font::Body, t.textSecondary);
            if (ui.Hovered(MakeId("dock.show"), button) || hov)
                ui.Tooltip(assistant ? L"Show the assistant and source control" : L"Show source control");
            if (show) {
                if (app.settings.dockTab == Settings::DockTab::Assistant && assistant)
                    app.ShowAssistant(false);
                else if (app.settings.dockTab == Settings::DockTab::Debug && app.DebugBarVisible()) {
                    app.settings.dockVisible = true;
                    app.SaveSettings();
                } else
                    app.ShowSourceControl();
            }
            right = strip.left - 12;
        }
    }

    const Rect work = D2D1::RectF(left, area.top, right, area.bottom);
    PaintDocTabs(app, D2D1::RectF(work.left, work.top, work.right, work.top + kTabH));

    // Editor and results, split by a draggable bar.
    // How a code tab compares with the database (issue #17) is in the tab row now (issue #65), so
    // the editor starts at the same place whatever the status.
    const float splitTop = work.top + kTabH, splitH = work.bottom - splitTop;
    const float editorH = std::round(std::clamp(splitH * app.settings.editorSplit, 80.0f, splitH - 120));
    Rect editor = D2D1::RectF(work.left, splitTop, work.right, splitTop + editorH);
    // A debug run in this workspace: its bar over the editor (issue #50).
    if (app.DebugBarVisible()) {
        app.PaintDebugBar(D2D1::RectF(editor.left, editor.top + 2, editor.right, editor.top + 40));
        editor.top += 44;
    }
    doc->view.breakpointGutter = app.HasBreakpointGutter(*doc);
    doc->view.breakpoints = app.TabBreakpoints(*doc);
    doc->view.conditional = app.TabConditionalBreakpoints(*doc);
    doc->view.debugLine = app.TabDebugLine(*doc);
    const Id editorId = MakeId("editor", reinterpret_cast<uintptr_t>(doc));
    // The editor has the keyboard unless something else asked for it, as in Toad.
    // Switching tabs (Ctrl+N, Ctrl+Tab, a click on a tab) left the focus on the previous tab's
    // editor, which is no longer drawn, so typing went nowhere. If the keyboard was with the
    // last tab's editor, hand it to this one. The old pointer is only hashed, never followed.
    static const Document* shownDoc = nullptr;
    if (shownDoc != doc) {
        if (shownDoc && ui.focus == MakeId("editor", reinterpret_cast<uintptr_t>(shownDoc))) ui.focus = 0;
        shownDoc = doc;
    }
    if (ui.focus == 0 && ui.inputLayer == 0) ui.ClaimFocus(editorId);
    // The find bar (issue #83): its matches found before the editor draws them, and its place
    // given to the editor so the mouse over it is the bar's.
    app.UpdateEditorFind(*doc);
    const Rect findBar = app.editorFind.open ? app.EditorFindRect(editor) : Rect{};
    // The completion list (issue #84) is over the editor too: a click on it is the list's.
    doc->view.overlay = app.CompletionOverlay(*doc).right > 0 ? app.CompletionOverlay(*doc) : findBar;
    const std::wstring typed = ui.in.chars;  // what this frame types, for completion
    doc->view.topInset = app.editorFind.open ? RectHeight(findBar) + 6 : 0;
    const EditorEvents ev = CodeEditor(ui, editorId, editor, doc->buffer, doc->view, app.CurrentDialect());
    ui.StrokeRound(Inflate(editor, -0.5f, -0.5f), 2, t.cardStroke);
    if (app.editorFind.open) app.PaintEditorFind(*doc, findBar);
    if (ui.IsFocused(editorId)) app.UpdateCompletion(*doc, typed);
    else app.CloseCompletion();
    app.PaintCompletion(*doc, editor);
    if (ev.contextMenu) ShowEditorMenu(app, doc);
    if (ev.breakpointClicked >= 0) app.ToggleBreakpoint(*doc, ev.breakpointClicked);
    if (ev.breakpointMenu >= 0) {
        auto items = app.BreakpointMenuItems(*doc, ev.breakpointMenu);
        if (!items.empty()) app.ShowMenu(std::move(items));
    }

    const Rect splitter = D2D1::RectF(work.left, editor.bottom, work.right, editor.bottom + 8);
    bool sh = false, sp = false;
    const Id splitId = MakeId("editor.split");
    const bool dragging = ui.active == splitId;  // before Behavior clears it (see LeftSplitter)
    ui.Behavior(splitId, splitter, &sh, &sp);
    if (ui.active == splitId && ui.in.leftDown) {
        app.settings.editorSplit = std::clamp((ui.in.mouseY - splitTop) / splitH, 0.15f, 0.85f);
        ui.RequestAnimationFrame();
    }
    if (dragging && ui.in.leftReleased) app.SaveSettings();
    if (sh || ui.active == splitId) {
        ui.SetCursorShape(IDC_SIZENS);
        const float cx = (splitter.left + splitter.right) / 2, cy = (splitter.top + splitter.bottom) / 2;
        ui.FillRound(D2D1::RectF(cx - 20, cy - 1.5f, cx + 20, cy + 1.5f), 1.5f, t.textTertiary);
    }

    PaintResults(app, *doc, D2D1::RectF(work.left, splitter.bottom, work.right, work.bottom - 4));
    PaintStatusBar(app, *doc, D2D1::RectF(c.left + 20, c.bottom - kStatusH, c.right - 20, c.bottom));
}
