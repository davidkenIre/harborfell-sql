// The Debug panel (issue #52): the call stack, the locals, the watches, the packages' state and
// DBMS_OUTPUT of a stopped run, in the dock beside the code, as the assistant and source control
// are (#27). It is a dock tab only while a run is showing, and comes forward when one starts.
//
// Everything here is read at the stop, on the command's own thread (DebugRun.cpp's AfterStop),
// so the panel never asks the debugger anything while it paints. Picking a frame, changing a
// value and adding a watch are commands of their own, run like a step: the debugger's session
// does one thing at a time, and the bar's buttons wait while it does.

#include <thread>

#include "App.h"
#include "FileLog.h"
#include "OracleDebugger.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace debug = sqc::debug;

namespace {

void PostToUi(HWND hwnd, std::function<void()> done) {
    auto* posted = new std::function<void()>(std::move(done));
    if (!PostMessageW(hwnd, WM_APP_CALLBACK, 0, reinterpret_cast<LPARAM>(posted))) delete posted;
}

std::string UnitKey(const DebugInspection& in) {
    if (in.frame < 0 || in.frame >= static_cast<int>(in.stack.size())) return {};
    const debug::Frame& f = in.stack[static_cast<size_t>(in.frame)];
    return f.owner + "." + f.name + "." + f.unitType;
}

std::wstring FrameText(const debug::Frame& f) {
    if (f.name.empty()) return L"the block, line " + std::to_wstring(f.line);
    return Widen(f.owner) + L"." + Widen(f.name) + (f.unitType.find("BODY") != std::string::npos ? L" (body)" : L"") +
           L", line " + std::to_wstring(f.line);
}

bool Has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

}  // namespace

void App::OnDebugInspection(const std::shared_ptr<sqc::OracleDebugger>& engine, DebugInspection in) {
    if (!debug_ || debug_->engine != engine) return;
    DebugRun& run = *debug_;
    // What changed since this frame was last seen: a value differing from the one shown before.
    // Keyed by unit as well as name, so another routine's V_TOTAL is not "changed".
    const std::string unit = UnitKey(in);
    std::map<std::string, std::string> now;
    for (const auto& v : in.locals) now["L|" + unit + "|" + v.name] = v.Shown();
    for (const auto& v : in.watches) now["W|" + unit + "|" + v.name] = v.Shown();
    for (const auto& p : in.packages)
        for (const auto& v : p.values) now["P|" + p.owner + "." + p.name + "|" + v.name] = v.Shown();
    run.changed.clear();
    for (const auto& [key, value] : now) {
        if (auto it = run.before.find(key); it != run.before.end() && it->second != value) run.changed.push_back(key);
        run.before[key] = value;
    }
    AppendDebugOutput(in.output);
    in.output.clear();
    run.seen = std::move(in);
    Invalidate();
}

void App::AppendDebugOutput(const std::vector<std::string>& lines) {
    if (lines.empty() || !debug_) return;
    std::wstring text;
    for (const auto& l : lines) {
        debug_->output.push_back(Widen(l));
        text += (text.empty() ? L"" : L"\n") + Widen(l);
    }
    // Also in the tab the run came from, where it stays after the run: that tab's output area.
    if (Workspace* w = FindWorkspaceById(debug_->workspace))
        for (auto& d : w->docs)
            if (d.get() == debug_->origin)
                d->messages.push_back({MessageLine::Kind::Info,
                                       lines.size() == 1 ? L"DBMS_OUTPUT" : L"DBMS_OUTPUT, " + std::to_wstring(lines.size()) + L" lines",
                                       text});
}

void App::ReinspectDebug(int frame, std::function<std::wstring(sqc::OracleDebugger&)> first) {
    if (!debug_ || debug_->busy || debug_->state != DebugRun::State::Stopped) return;
    debug_->busy = true;
    const HWND hwnd = hwnd_;
    std::thread([this, hwnd, engine = debug_->engine, frame, first, watches = watches_, expanded = debug_->expanded] {
        std::wstring note;
        try {
            if (first) note = first(*engine);
        } catch (const std::exception& e) {
            note = Widen(e.what());
        }
        DebugInspection in = InspectDebugStop(*engine, frame, watches, false, expanded);
        PostToUi(hwnd, [this, engine, in, note, frame] {
            if (!debug_ || debug_->engine != engine) return;
            debug_->busy = false;
            debug_->note = note;
            OnDebugInspection(engine, in);
            if (frame < static_cast<int>(debug_->seen.stack.size())) {
                // Show the frame's code, its line marked (TabDebugLine reads the picked frame).
                const debug::Frame& f = debug_->seen.stack[static_cast<size_t>(frame)];
                debug::Stop at = debug_->stop;
                at.owner = f.owner;
                at.name = f.name;
                at.unitType = f.unitType;
                at.line = f.line;
                if (frame > 0 || !debug_->seen.stack.empty()) ShowDebugLocation(at);
            }
        });
    }).detach();
    Invalidate();
}

DebugInspection InspectDebugStop(sqc::OracleDebugger& engine, int frame, const std::vector<std::string>& watches,
                                 bool output, const std::set<std::string>& expanded) {
    DebugInspection in;
    in.frame = frame;
    // A failure here is the panel's to show, not the run's: it is still stopped and can go on.
    try {
        in.stack = engine.Stack();
        in.locals = engine.Locals(frame, expanded);
        in.packages = engine.Packages();
        if (!watches.empty()) in.watches = engine.Values(watches, frame);
        if (output) in.output = engine.Output();
    } catch (const std::exception& e) {
        in.error = Widen(e.what());
    }
    return in;
}

void App::SelectDebugFrame(int frame) { ReinspectDebug(frame, {}); }

void App::SetDebugValue(const std::string& name, const std::wstring& value) {
    if (!debug_) return;
    const int frame = debug_->seen.frame;
    // SET_VALUE takes a PL/SQL assignment, so the value is PL/SQL too: 42, 'text', NULL.
    const std::string assignment = name + " := " + Narrow(value) + ";";
    ReinspectDebug(frame, [assignment, name, frame](sqc::OracleDebugger& e) -> std::wstring {
        const int r = e.SetValue(frame, assignment);
        if (r == 0) return {};
        return L"Couldn't change " + Widen(name) + L": " + Widen(debug::ResultText(r)) + L".";
    });
}

void App::AddWatch(const std::wstring& expression) {
    std::wstring e = expression;
    while (!e.empty() && iswspace(e.back())) e.pop_back();
    while (!e.empty() && iswspace(e.front())) e.erase(e.begin());
    if (e.empty()) return;
    const std::string w = Narrow(e);
    if (!Has(watches_, w)) watches_.push_back(w);
    std::wstring all;
    for (const auto& x : watches_) all += Widen(x) + L"\n";
    settings.watches = all;
    SaveSettings();
    if (debug_) ReinspectDebug(debug_->seen.frame, {});
}

void App::ToggleDebugExpand(const std::string& name) {
    if (!debug_) return;
    auto& open = debug_->expanded;
    if (open.erase(name)) {
        // Closing needs no round trip: its rows go, a level deeper and right after it. What was
        // open inside it stays in the set, so opening it again shows it as it was.
        auto& ls = debug_->seen.locals;
        for (size_t i = 0; i < ls.size(); ++i) {
            if (ls[i].name != name || ls[i].more) continue;
            size_t end = i + 1;
            while (end < ls.size() && ls[end].depth > ls[i].depth) ++end;
            ls.erase(ls.begin() + static_cast<std::ptrdiff_t>(i + 1), ls.begin() + static_cast<std::ptrdiff_t>(end));
            break;
        }
        Invalidate();
        return;
    }
    open.insert(name);
    ReinspectDebug(debug_->seen.frame, {});  // its fields are read at the stop, where they are
}

void App::RemoveWatch(size_t index) {
    if (index >= watches_.size()) return;
    watches_.erase(watches_.begin() + static_cast<std::ptrdiff_t>(index));
    std::wstring all;
    for (const auto& x : watches_) all += Widen(x) + L"\n";
    settings.watches = all;
    SaveSettings();
    if (debug_) {
        auto& ws = debug_->seen.watches;
        if (index < ws.size()) ws.erase(ws.begin() + static_cast<std::ptrdiff_t>(index));
    }
    Invalidate();
}

void PaintDebugPanel(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    DebugRun& run = *app.debug_;
    DebugInspection& in = run.seen;
    const bool stopped = !run.busy && run.state == DebugRun::State::Stopped;

    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);
    PaintDockTabs(app, D2D1::RectF(r.left, r.top, r.right - 44, r.top + 40));
    const Rect hideR = MakeRect(r.right - 40, r.top + 4, 32, 32);
    if (ui.Button(MakeId("debug.hide"), hideR, L"", L'\uE76C', ButtonStyle::Subtle)) {
        app.settings.dockVisible = false;
        app.Invalidate();
    }
    if (ui.Hovered(MakeId("debug.hide"), hideR)) ui.Tooltip(L"Hide the panel");

    const Rect body = D2D1::RectF(r.left + 1, r.top + 44, r.right - 1, r.bottom - 1);
    const float x0 = body.left + 14, x1 = body.right - 16, w = x1 - x0;
    const float nameW = std::round(w * 0.42f);
    const float rowH = 24;
    if (ui.Hovered(MakeId("debug.panel"), body)) run.panelScroll -= ui.in.wheel * 54;
    ui.PushClip(body);
    float y = body.top + 4 - run.panelScroll;
    const float top = y;

    auto section = [&](const std::wstring& title, const std::wstring& note = {}) {
        y += 6;
        ui.Text(title, D2D1::RectF(x0, y, x1, y + 22), Font::BodyStrong, t.text);
        if (!note.empty())
            ui.Text(note, D2D1::RectF(x0 + ui.Measure(title, Font::BodyStrong) + 10, y, x1, y + 22), Font::Caption,
                    t.textSecondary);
        y += 26;
    };
    auto muted = [&](const std::wstring& text) {
        ui.Text(text, D2D1::RectF(x0, y, x1, y + rowH), Font::Caption, t.textSecondary);
        y += rowH;
    };
    // A name and its value; changed values in the accent colour, bold, as Toad and VS Code do.
    auto valueRow = [&](const std::string& key, const debug::Variable& v, bool editable) {
        const Rect row = D2D1::RectF(x0 - 6, y, x1, y + rowH);
        const bool changed = Has(run.changed, key);
        const std::wstring shown = Widen(v.Readable() || v.value.empty() ? v.Shown() : v.value);
        // Issue #78: fields and elements indented under their record or collection, named by
        // what they add to it - "A" for R.A, "(3)" for T(3) - with a chevron on what opens.
        const float indent = 16.0f * static_cast<float>(std::min(v.depth, 6));
        if (v.more) {
            ui.Text(Widen(v.value), D2D1::RectF(x0 + indent + 16, y, x1, y + rowH), Font::Caption, t.textSecondary);
            y += rowH;
            return;
        }
        std::string label = v.name;
        if (v.depth > 0) {
            if (!label.empty() && label.back() == ')') {
                int depth = 0;
                for (size_t i = label.size(); i-- > 0;) {
                    if (label[i] == ')') ++depth;
                    if (label[i] == '(' && --depth == 0) {
                        label = label.substr(i);
                        break;
                    }
                }
            } else if (const size_t dot = label.rfind('.'); dot != std::string::npos) {
                label = label.substr(dot + 1);
            }
        }
        const float nameX = x0 + indent + 16;
        if (v.Expandable()) {
            const bool open = run.expanded.count(v.name) > 0;
            const Rect chevron = MakeRect(x0 + indent - 2, y, 18, rowH);
            ui.Glyph(open ? L'\uE70D' : L'\uE76C', chevron, t.textSecondary, Font::IconSmall);
            bool hov = false;
            if (ui.Behavior(MakeId("debug.expand", std::hash<std::string>{}(v.name)),
                            D2D1::RectF(x0 - 6, y, x0 + nameW - 8, y + rowH), &hov)) {
                const std::string name = v.name;
                app.Defer([&app, name] { app.ToggleDebugExpand(name); });
            }
            if (hov) ui.FillRound(D2D1::RectF(x0 - 6, y, x0 + nameW - 8, y + rowH), 4, t.subtleHover);
        }
        ui.Text(Widen(label), D2D1::RectF(nameX, y, x0 + nameW - 8, y + rowH), Font::Mono, t.text);
        // A record or collection has no value of its own to change; its fields and elements do.
        editable = editable && v.kind == debug::Variable::Kind::Scalar;
        const Rect vr = D2D1::RectF(x0 + nameW, y, x1, y + rowH);
        if (editable && run.editing == v.name) {
            ui.TextBox(MakeId("debug.edit"), Inflate(vr, 0, -1), run.editText, run.editState, L"PL/SQL: 42, 'text', NULL");
            const bool focused = ui.IsFocused(MakeId("debug.edit"));
            auto pressed = [&](UINT k) { return std::find(ui.in.keys.begin(), ui.in.keys.end(), k) != ui.in.keys.end(); };
            if (focused && pressed(VK_RETURN)) {
                const std::string name = v.name;
                const std::wstring value = run.editText;
                run.editing.clear();
                app.Defer([&app, name, value] { app.SetDebugValue(name, value); });
            } else if (pressed(VK_ESCAPE) || (!focused && ui.in.leftPressed && !Contains(vr, ui.in.mouseX, ui.in.mouseY))) {
                run.editing.clear();
            }
        } else {
            const bool summary = v.kind != debug::Variable::Kind::Scalar || v.value.rfind("string keys", 0) == 0;
            ui.Text(shown, vr, summary ? Font::Caption : Font::Mono,
                    changed ? t.accentText : v.Readable() && !summary ? t.text : t.textSecondary);
            bool hov = false;
            const Id id = MakeId("debug.value", std::hash<std::string>{}(key));
            ui.Behavior(id, v.Expandable() ? vr : row, &hov);  // the name part opens it (issue #78)
            if (hov) {
                ui.FillRound(v.Expandable() ? vr : row, 4, t.subtleHover);
                if (RectWidth(vr) < ui.Measure(shown, Font::Mono) + 4) ui.Tooltip(shown);
            }
            // Double-click a local to change it (SET_VALUE), when stopped.
            if (editable && stopped && hov && ui.in.doubleClick) {
                run.editing = v.name;
                run.editText = v.result == 0 ? (v.value.empty() ? L"" : Widen(v.value)) : L"NULL";
                run.editState.caret = run.editState.anchor = run.editText.size();
                ui.ClaimFocus(MakeId("debug.edit"));
            }
        }
        y += rowH;
    };

    if (!stopped)
        muted(run.state == DebugRun::State::Starting ? L"Starting\u2026" : L"Running: the values are from the last stop.");
    if (!in.error.empty()) {
        const float hh = ui.MeasureHeight(in.error, Font::BodyWrap, w);
        ui.Text(in.error, D2D1::RectF(x0, y, x1, y + hh), Font::BodyWrap, t.danger, DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        y += hh + 6;
    }

    // The call stack, innermost first; picking a caller shows its code and its variables.
    section(L"Call stack");
    for (size_t i = 0; i < in.stack.size(); ++i) {
        const Rect row = D2D1::RectF(x0 - 6, y, x1, y + rowH);
        bool hov = false;
        if (ui.Behavior(MakeId("debug.frame", i), row, &hov) && stopped && static_cast<int>(i) != in.frame) {
            const int frame = static_cast<int>(i);
            app.Defer([&app, frame] { app.SelectDebugFrame(frame); });
        }
        if (static_cast<int>(i) == in.frame)
            ui.FillRound(row, 4, WithAlpha(t.accent, 0.16f));
        else if (hov)
            ui.FillRound(row, 4, t.subtleHover);
        ui.Text(FrameText(in.stack[i]), D2D1::RectF(x0, y, x1, y + rowH), Font::Body, t.text);
        y += rowH;
    }
    if (in.stack.empty()) muted(L"Not stopped yet.");

    const std::wstring frameNote = in.frame > 0 ? L"in the caller picked above" : L"double-click a value to change it";
    section(L"Locals", frameNote);
    const std::string unit = UnitKey(in);
    for (const auto& v : in.locals) valueRow("L|" + unit + "|" + v.name, v, true);
    if (in.locals.empty()) muted(in.stack.empty() ? L"" : L"No variables here.");

    // Watches: any name GET_VALUE takes - a variable, rec.field, tab(3), pkg.var.
    section(L"Watches");
    for (size_t i = 0; i < app.watches_.size(); ++i) {
        debug::Variable v;
        v.name = app.watches_[i];
        v.result = 3;
        for (const auto& s : in.watches)
            if (s.name == v.name) v = s;
        // GET_VALUE reads names - a variable, rec.field, tab(3), pkg.var - not expressions:
        // v_total * 10 comes back as an error code that would mean nothing shown as one.
        if (v.result == 3)
            v.value = "(not in scope here)";
        else if (!v.Readable())
            v.value = "(can't be read: a watch is a name, rec.field or tab(2), not an expression)";
        const float rowTop = y;
        valueRow("W|" + unit + "|" + v.name, v, false);
        const Rect xr = MakeRect(x1 - 22, rowTop + 1, 22, 22);
        if (ui.Hovered(MakeId("debug.value", std::hash<std::string>{}("W|" + unit + "|" + v.name)),
                       D2D1::RectF(x0 - 6, rowTop, x1, rowTop + rowH)) ||
            ui.Hovered(MakeId("debug.unwatch", i), xr)) {
            if (ui.Button(MakeId("debug.unwatch", i), xr, L"", L'\uE711', ButtonStyle::Subtle))
                app.Defer([&app, i] { app.RemoveWatch(i); });
        }
    }
    ui.TextBox(MakeId("debug.watch"), MakeRect(x0, y + 2, w, 30), run.watchText, run.watchState,
               L"Add a watch: a name, rec.field, tab(2)");
    if (ui.IsFocused(MakeId("debug.watch")) &&
        std::find(ui.in.keys.begin(), ui.in.keys.end(), static_cast<UINT>(VK_RETURN)) != ui.in.keys.end()) {
        const std::wstring e = run.watchText;
        run.watchText.clear();
        run.watchState = {};
        app.Defer([&app, e] { app.AddWatch(e); });
    }
    y += 38;

    // The packages on the stack: their variables, specification and body.
    for (const auto& p : in.packages) {
        section(Widen(p.name), L"package state");
        for (const auto& v : p.values) valueRow("P|" + p.owner + "." + p.name + "|" + v.name, v, false);
        if (p.values.empty()) muted(L"No package variables.");
    }

    // DBMS_OUTPUT so far, newest last; it is in the tab's Messages too, where it stays.
    section(L"Output", L"DBMS_OUTPUT");
    if (run.output.empty()) muted(L"Nothing yet.");
    const size_t from = run.output.size() > 200 ? run.output.size() - 200 : 0;
    for (size_t i = from; i < run.output.size(); ++i) {
        ui.Text(run.output[i], D2D1::RectF(x0, y, x1, y + 20), Font::Mono, t.text);
        y += 20;
    }
    y += 8;

    const float content = y - top;
    run.panelScroll = std::clamp(run.panelScroll, 0.0f, std::max(0.0f, content - RectHeight(body)));
    ui.PopClip();
    ui.ScrollBar(MakeId("debug.panel.scroll"), D2D1::RectF(body.right - 12, body.top, body.right, body.bottom),
                 run.panelScroll, content, RectHeight(body));
}
