// The Execute / Debug dialog (issue #51): choose a routine (a package has several, an overloaded
// name several more), give each argument a value, and get the block that calls it.
//
// The dialog does not run anything itself. Execute puts the block in a new SQL tab and runs it
// there, so the OUT values, the return value and any ref cursor come back as the tab's results
// (DBMS_SQL.RETURN_RESULT, issue #16) and the call stays in the tab to edit and run again. Debug
// does the same, then starts the debugger on the block (issue #49). Keeping the block visible
// was the point: a dialog that ran the call out of sight would leave no way to see what was
// actually sent, and no way to change one value and go again without reopening it.
//
// The arguments come from ALL_ARGUMENTS on the metadata connection (Session::Query), so
// opening the dialog never waits on, or disturbs, a run in the editor's own session.
//
// SQL Server (issue #122): the same dialog over sys.parameters, building a T-SQL batch instead
// (RoutineCall.h). Execute and Open in editor only: there is no T-SQL debugger.

#include "App.h"
#include "FileLog.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace call = sqc::call;

namespace {

constexpr float kRowH = 62;

std::wstring TypeText(const call::Argument& a) {
    std::wstring t = Widen(a.mode == "OUTPUT" ? "IN OUTPUT" : a.mode) + L"  " + Widen(a.declared.empty() ? a.dataType : a.declared);
    if (a.defaulted) t += L"  (has a default)";
    return t;
}

}  // namespace

void App::OpenCallDialog(const sqc::ObjectInfo& object, const std::string& member, bool debug) {
    if (!Connected() || !session_) return;
    if (current.engine != sqc::EngineKind::Oracle && current.engine != sqc::EngineKind::SqlServer) return;
    if (current.engine != sqc::EngineKind::Oracle) debug = false;  // no T-SQL debugger (issue #122)
    CallDialog& c = callDialog_;
    c = {};
    c.open = true;
    c.loading = true;
    c.debug = debug;
    c.workspace = ws_->id;
    c.profileId = current.id;
    c.object = object;
    c.member = member;
    c.request = nextCallRequest_++;
    c.dialect = CurrentDialect();
    session_->Query(c.request, call::ArgumentsQuery(object, member, c.dialect));
    Invalidate();
}

void App::OnCallArguments(const sqc::SessionEvent& e) {
    CallDialog& c = callDialog_;
    if (!c.open || !c.loading || e.run != c.request || ws_->id != c.workspace) return;  // closed, or an old ask
    c.loading = false;
    if (e.error) {
        c.error = Widen(e.message);
    } else {
        std::vector<std::vector<std::string>> rows;
        for (const sqc::Row& r : e.rows) {
            std::vector<std::string> cells;
            for (const sqc::Cell& cell : r) cells.push_back(cell.null ? std::string() : cell.text);
            rows.push_back(std::move(cells));
        }
        c.routines = call::ParseArguments(c.object, rows, c.dialect);
        if (c.routines.empty())
            c.error = L"No procedure or function found to call. It may not compile, or not be visible to " +
                      current.user + L".";
        else
            SelectCallRoutine(0);
    }
    Invalidate();
}

void App::SelectCallRoutine(int index) {
    CallDialog& c = callDialog_;
    c.selected = index;
    c.fields.clear();
    c.argsScroll = 0;
    const call::Routine& r = c.routines[static_cast<size_t>(index)];
    const auto saved = callValues_.find(call::RoutineKey(c.profileId, r));
    for (const call::Argument& a : r.args) {
        CallDialog::Field f;
        // First time: an argument with a default is left to it, the rest start empty (NULL for
        // a number; Oracle reads '' as NULL too).
        f.value.use = a.defaulted ? call::Value::Use::Default : call::Value::Use::Given;
        if (saved != callValues_.end())
            if (auto v = saved->second.find(a.name); v != saved->second.end()) f.value = v->second;
        if (f.value.use == call::Value::Use::Default && !a.defaulted) f.value.use = call::Value::Use::Given;
        f.state.caret = f.state.anchor = f.value.text.size();
        c.fields.push_back(std::move(f));
    }
    ui.focus = 0;
}

void App::FinishCallDialog(CallAction action) {
    CallDialog& c = callDialog_;
    if (c.selected < 0) return;
    const call::Routine& r = c.routines[static_cast<size_t>(c.selected)];
    std::vector<call::Value> values;
    auto& keep = callValues_[call::RoutineKey(c.profileId, r)];
    keep.clear();
    for (size_t i = 0; i < r.args.size(); ++i) {
        values.push_back(c.fields[i].value);
        if (r.args[i].In()) keep[r.args[i].name] = c.fields[i].value;
    }
    if (keep.empty()) callValues_.erase(call::RoutineKey(c.profileId, r));
    settings.callValues = call::SaveValues(callValues_);
    SaveSettings();

    const std::wstring block = call::CallBlock(r, values);
    std::wstring title = Widen(r.name);
    for (size_t i = 1; i < title.size(); ++i) title[i] = static_cast<wchar_t>(towlower(title[i]));
    c.open = false;
    ui.focus = 0;
    Document& d = NewDocument(block, (action == CallAction::Debug ? L"Debug " : L"Run ") + title);
    Navigate(Page::Editor);
    if (action == CallAction::Execute) {
        StartRun(d, {block}, false);
    } else if (action == CallAction::Debug) {
        d.buffer.caret = d.buffer.anchor = {};  // the debugger takes the statement at the caret: the block
        Defer([this] { StartDebug(); });
    }
    Invalidate();
}

bool App::CallDialogKey(UINT key) {
    CallDialog& c = callDialog_;
    if (key == VK_ESCAPE) {
        c.open = false;
        ui.focus = 0;
    } else if (key == VK_RETURN && !c.loading && c.selected >= 0) {
        FinishCallDialog(c.debug ? CallAction::Debug : CallAction::Execute);
    } else if ((key == VK_UP || key == VK_DOWN) && c.routines.size() > 1 && ui.focus == 0) {
        const int n = static_cast<int>(c.routines.size());
        SelectCallRoutine(std::clamp(c.selected + (key == VK_DOWN ? 1 : -1), 0, n - 1));
    } else {
        // Typing goes to the focused value box; F5, F9 and the rest of the shortcuts must not
        // reach the editor underneath, so they stop here unless a box wants them.
        return ui.focus == 0 || key == VK_F5 || key == VK_F9;
    }
    Invalidate();
    return true;
}

void App::PaintCallDialog(float w, float h) {
    const Theme& t = theme;
    CallDialog& c = callDialog_;
    ui.Fill(D2D1::RectF(0, 0, w, h), t.overlay);

    const bool list = c.routines.size() > 1;
    const float dw = std::min(list ? 900.0f : 640.0f, w - 48);
    const float dh = std::min(620.0f, h - 64);
    const float footerH = 80;
    const Rect d = MakeRect(std::round((w - dw) / 2), std::round((h - dh) / 2), dw, dh);
    for (int i = 1; i <= 6; ++i)
        ui.FillRound(Inflate(D2D1::RectF(d.left, d.top + 4, d.right, d.bottom + 4), i * 2.5f, i * 2.5f), 8 + i * 2.5f,
                     Rgb(0x000000, 0.035f));
    ui.FillRound(d, 8, t.dialog);
    ui.PushClip(D2D1::RectF(d.left, d.bottom - footerH, d.right, d.bottom));
    ui.FillRound(d, 8, t.dialogFooter);
    ui.PopClip();
    ui.Line(d.left, d.bottom - footerH, d.right, d.bottom - footerH, t.divider);
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);

    std::wstring name = Widen(c.object.schema) + L"." + Widen(c.object.name);
    if (!c.member.empty()) name += L"." + Widen(c.member);
    ui.Text((c.debug ? L"Debug " : L"Execute ") + name, D2D1::RectF(d.left + 24, d.top + 24, d.right - 24, d.top + 52),
            Font::Subtitle, t.text);
    const bool tsql = c.dialect == sqc::Dialect::SqlServer;
    ui.Text(tsql ? L"The call goes into a new SQL tab, to read, change and run again. What the routine returns comes back "
                   L"first; then the return code and OUTPUT values as one row."
                 : L"The call goes into a new SQL tab, to read, change and run again. OUT values and the return value come back "
                   L"as one row; each cursor as a result of its own.",
            D2D1::RectF(d.left + 24, d.top + 56, d.right - 24, d.top + 92), Font::BodyWrap, t.textSecondary,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    const Rect body = D2D1::RectF(d.left + 24, d.top + 100, d.right - 24, d.bottom - footerH - 16);

    if (c.loading || !c.error.empty()) {
        ui.Text(c.loading ? L"Reading the arguments..." : c.error, body, Font::BodyWrap, c.loading ? t.textSecondary : t.danger,
                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    } else {
        Rect args = body;
        if (list) {
            // The package's routines, overloads apart by their arguments.
            const Rect lr = D2D1::RectF(body.left, body.top, body.left + 300, body.bottom);
            args.left = lr.right + 16;
            ui.FillRound(lr, 4, t.editor);
            ui.StrokeRound(Inflate(lr, -0.5f, -0.5f), 4, t.controlStroke);
            const float itemH = 30, content = itemH * c.routines.size() + 8;
            if (ui.Hovered(MakeId("call.list"), lr)) c.listScroll -= ui.in.wheel * 54;
            c.listScroll = std::clamp(c.listScroll, 0.0f, std::max(0.0f, content - RectHeight(lr)));
            ui.PushClip(Inflate(lr, -1, -1));
            for (size_t i = 0; i < c.routines.size(); ++i) {
                const Rect ir = D2D1::RectF(lr.left + 4, lr.top + 4 + itemH * i - c.listScroll, lr.right - 14,
                                            lr.top + 4 + itemH * (i + 1) - c.listScroll);
                if (ir.bottom < lr.top || ir.top > lr.bottom) continue;
                bool hov = false;
                if (ui.Behavior(MakeId("call.item", reinterpret_cast<uint64_t>(&c.routines[i])), ir, &hov)) SelectCallRoutine(static_cast<int>(i));
                if (static_cast<int>(i) == c.selected)
                    ui.FillRound(ir, 4, WithAlpha(t.accent, 0.18f));
                else if (hov)
                    ui.FillRound(ir, 4, WithAlpha(t.text, 0.06f));
                const std::wstring label = c.routines[i].Label();
                ui.Text(label, Inflate(ir, -8, 0), Font::Body, t.text);
                if (hov) ui.Tooltip(label);
            }
            ui.PopClip();
            ui.ScrollBar(MakeId("call.list.scroll"), D2D1::RectF(lr.right - 12, lr.top, lr.right, lr.bottom), c.listScroll,
                         content, RectHeight(lr));
        }
        const call::Routine& r = c.routines[static_cast<size_t>(c.selected)];
        // The name and what it returns; the arguments are the rows below (the whole Label is in
        // the list, where there is one, and clipped there).
        std::wstring head = Widen(r.name);
        if (r.table) head += L"  returns a table";
        else if (r.function) head += L"  returns " + Widen(r.result.declared.empty() ? r.result.dataType : r.result.declared);
        ui.Text(head, D2D1::RectF(args.left, args.top, args.right, args.top + 22), Font::BodyStrong, t.text);
        args.top += 30;
        if (r.args.empty()) {
            ui.Text(L"No arguments: the call is just its name.", args, Font::Body, t.textSecondary,
                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        } else {
            const float content = kRowH * r.args.size();
            if (ui.Hovered(MakeId("call.args"), args)) c.argsScroll -= ui.in.wheel * 54;
            c.argsScroll = std::clamp(c.argsScroll, 0.0f, std::max(0.0f, content - RectHeight(args)));
            ui.PushClip(args);
            for (size_t i = 0; i < r.args.size(); ++i) {
                const call::Argument& a = r.args[i];
                CallDialog::Field& f = c.fields[i];
                const float top = args.top + kRowH * i - c.argsScroll;
                if (top + kRowH < args.top || top > args.bottom) continue;
                const float right = args.right - 14;
                ui.Text(Widen(a.name), D2D1::RectF(args.left, top, right - 260, top + 20), Font::CaptionStrong, t.text);
                ui.Text(TypeText(a), D2D1::RectF(right - 420, top, right, top + 20), Font::Caption, t.textSecondary,
                        DWRITE_TEXT_ALIGNMENT_TRAILING);
                const Rect row = D2D1::RectF(args.left, top + 22, right, top + 22 + 32);
                if (!a.In()) {
                    const wchar_t* note = a.kind == call::Kind::Cursor    ? L"Comes back as a result of its own"
                                          : a.kind == call::Kind::Complex ? L"A record, collection or object: not shown"
                                                                          : L"Comes back in the results";
                    ui.Text(note, row, Font::Body, t.textSecondary);
                    continue;
                }
                if (a.kind == call::Kind::Complex || a.declared.empty()) {
                    ui.Text(tsql ? L"A table: passed empty unless you fill it in the tab"
                                 : L"Can't be typed in: passed as NULL, or edit the block in the tab",
                            row, Font::Body, t.textSecondary);
                    continue;
                }
                using U = call::Value::Use;
                if (a.kind == call::Kind::Boolean) {
                    std::vector<std::wstring_view> opts{L"TRUE", L"FALSE", L"NULL"};
                    if (a.defaulted) opts.push_back(L"Default");
                    int sel = f.value.use == U::Null      ? 2
                              : f.value.use == U::Default ? 3
                              : sqc::ToUpperAscii(f.value.text) == L"FALSE" ? 1
                              : sqc::ToUpperAscii(f.value.text) == L"TRUE"  ? 0
                                                                            : 2;
                    const Rect sr = D2D1::RectF(row.left, row.top, row.left + 80.0f * opts.size(), row.bottom);
                    const int now = ui.Segmented(MakeId("call.bool", reinterpret_cast<uint64_t>(&f)), sr, opts, sel);
                    if (now != sel || (sel == 2 && f.value.use == U::Given)) {
                        f.value.use = now == 2 ? U::Null : now == 3 ? U::Default : U::Given;
                        f.value.text = now == 0 ? L"TRUE" : now == 1 ? L"FALSE" : L"";
                    }
                    continue;
                }
                std::vector<std::wstring_view> opts{L"Value", L"NULL"};
                if (a.defaulted) opts.push_back(L"Default");
                const int sel = f.value.use == U::Null ? 1 : f.value.use == U::Default ? 2 : 0;
                const float segW = 76.0f * opts.size();
                const Rect sr = D2D1::RectF(row.right - segW, row.top, row.right, row.bottom);
                const int now = ui.Segmented(MakeId("call.use", reinterpret_cast<uint64_t>(&f)), sr, opts, sel);
                if (now != sel) {
                    f.value.use = now == 1 ? U::Null : now == 2 ? U::Default : U::Given;
                    if (now == 0) ui.ClaimFocus(MakeId("call.value", reinterpret_cast<uint64_t>(&f)));
                }
                const Rect tr = D2D1::RectF(row.left, row.top, sr.left - 8, row.bottom);
                if (f.value.use == U::Given) {
                    const wchar_t* hint = a.kind == call::Kind::Number ? L"a number, or an expression"
                                          : tsql ? L"text, quoted as N'...' for you; =expression for T-SQL"
                                                 : L"text, quoted for you; =expression for SQL";
                    ui.TextBox(MakeId("call.value", reinterpret_cast<uint64_t>(&f)), tr, f.value.text, f.state, hint);
                } else {
                    ui.FillRound(tr, 4, WithAlpha(t.text, 0.03f));
                    ui.Text(f.value.use == U::Null ? L"NULL" : L"its declared default", Inflate(tr, -10, 0), Font::Body,
                            t.textSecondary);
                }
            }
            ui.PopClip();
            ui.ScrollBar(MakeId("call.args.scroll"), D2D1::RectF(args.right - 12, args.top, args.right, args.bottom),
                         c.argsScroll, content, RectHeight(args));
        }
    }

    // Execute, Debug, Open in editor | Cancel. Enter does the main one: Debug when opened as Debug.
    const bool ready = !c.loading && c.selected >= 0;
    const float by = d.bottom - footerH + 24;
    float x = d.left + 24;
    auto button = [&](const char* id, std::wstring_view label, bool main) {
        const float bw = std::max(110.0f, ui.ButtonWidth(label, 0) + 24);
        const bool hit = ui.Button(MakeId(id), MakeRect(x, by, bw, 32), label, 0,
                                   main ? ButtonStyle::Accent : ButtonStyle::Standard, ready);
        x += bw + 8;
        return hit;
    };
    if (button("call.execute", L"Execute", !c.debug)) Defer([this] { FinishCallDialog(CallAction::Execute); });
    if (!tsql && button("call.debug", L"Debug", c.debug)) Defer([this] { FinishCallDialog(CallAction::Debug); });
    if (button("call.editor", L"Open in editor", false)) Defer([this] { FinishCallDialog(CallAction::Editor); });
    if (ui.Button(MakeId("call.cancel"), MakeRect(d.right - 24 - 110, by, 110, 32), L"Cancel")) {
        c.open = false;
        ui.focus = 0;
    }
}
