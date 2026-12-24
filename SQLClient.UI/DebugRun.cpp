// The PL/SQL debugger in the window (issues #49, #50): starting a run from a SQL tab, the
// breakpoints in code tabs, stepping, and ending with Commit or Roll back.
//
// A run starts from a block in a SQL tab - the call of the code to debug - not from the code
// tab itself: the code needs arguments, and until the Execute/Debug dialog (issue #51) builds
// the call, the user writes it, as in SQL*Plus. Breakpoints are set in the code tabs, by source
// line (ALL_SOURCE's numbering, which DBMS_DEBUG speaks), so they stay put when a comment
// header above the CREATE changes how the tab is numbered.
//
// Every command waits for the code to stop again, which may be never (a loop with no
// breakpoint in it), so each runs on a thread of its own and posts its answer back. While one
// is out the bar says Running and only Stop works: Stop then breaks the target's call, since
// the debugger's own session is busy waiting.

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

// Code tabs that can hold a breakpoint: the ones with executable lines. A package or type
// specification has none worth stopping on.
bool Debuggable(const CodeLink& c) {
    using K = sqc::code::Kind;
    return c.kind == K::Procedure || c.kind == K::Function || c.kind == K::Trigger || c.kind == K::PackageBody ||
           c.kind == K::TypeBody;
}

// The tab line of ALL_SOURCE's line 1. Only the head of the tab is read: the CREATE is near
// the top, and this runs every frame.
int TabOffset(const Document& doc) {
    std::wstring head;
    const int n = std::min(doc.buffer.LineCount(), 60);
    for (int i = 0; i < n; ++i) head += doc.buffer.Line(i) + L"\n";
    return debug::SourceStartLine(head);
}

std::wstring BreakpointKey(const std::string& owner, const std::string& name, bool body, int line) {
    return Widen(owner) + L"." + Widen(name) + (body ? L".body:" : L":") + std::to_wstring(line);
}

std::wstring WhereText(const debug::Stop& s) {
    if (s.owner.empty() && s.name.empty()) return L"the block, line " + std::to_wstring(s.line);
    return Widen(s.owner) + L"." + Widen(s.name) + (s.unitType.find("BODY") != std::string::npos ? L" (body)" : L"") +
           L", line " + std::to_wstring(s.line);
}

// What a command hands back to the window.
struct Outcome {
    debug::Stop stop;
    std::map<std::wstring, int> set;  // the breakpoints set, after this command
    std::wstring note;                // a breakpoint refused, or the failure
    bool failed = false;
    bool unchanged = false;           // nothing ran (Run to cursor on a line with no code)
    // Issue #52: the stop's values for the Debug panel, or, once the run has ended, the output
    // it wrote after its last stop.
    bool inspected = false;
    DebugInspection inspection;
    std::vector<std::string> finalOutput;
    std::map<int, int> hits;  // issue #77: DebugRun::hits, after this command
};

// After a command: the stop's values, or the run's last output once it has ended.
void AfterStop(sqc::OracleDebugger& engine, Outcome& out, const std::vector<std::string>& watches,
               const std::set<std::string>& expanded) {
    if (out.failed || out.unchanged) return;
    if (!out.stop.Ended()) {
        out.inspection = InspectDebugStop(engine, 0, watches, true, expanded);
        out.inspected = true;
    } else {
        try {
            out.finalOutput = engine.FinalOutput();
        } catch (const std::exception&) {
            // The run is over either way; only its last lines are lost.
        }
    }
}

// Makes the run's breakpoints what the user has asked for: the ones removed since the last
// stop deleted, the new ones set. A refusal (no code on that line, no debug information) is
// reported, not fatal.
void SyncBreakpoints(sqc::OracleDebugger& engine, const std::vector<debug::ObjectBreakpoints>& wanted,
                     std::map<std::wstring, int>& set, std::wstring& note) {
    std::map<std::wstring, debug::Location> want;
    for (const auto& o : wanted)
        for (int line : o.lines) want[BreakpointKey(o.owner, o.name, o.body, line)] = {o.owner, o.name, o.type, o.body, line};
    for (auto it = set.begin(); it != set.end();) {
        if (!want.count(it->first)) {
            engine.DeleteBreakpoint(it->second);
            it = set.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [key, at] : want) {
        if (set.count(key)) continue;
        const int n = engine.SetBreakpoint(at);
        if (n > 0)
            set[key] = n;
        else
            note = L"The breakpoint at " + Widen(at.owner) + L"." + Widen(at.name) + L" line " + std::to_wstring(at.line) +
                   L" was refused: " + Widen(debug::ResultText(-n)) + L".";
    }
}

// Issue #77: the options of the breakpoints set in the run, by DBMS_DEBUG's number.
std::map<int, debug::BreakpointOptions> OptionsByNumber(const std::vector<debug::ObjectBreakpoints>& wanted,
                                                        const std::map<std::wstring, int>& set) {
    std::map<int, debug::BreakpointOptions> out;
    for (const auto& o : wanted)
        for (const auto& [line, opt] : o.options)
            if (const auto it = set.find(BreakpointKey(o.owner, o.name, o.body, line)); it != set.end()) out[it->second] = opt;
    return out;
}

}  // namespace

bool App::CanDebug() const { return Connected() && current.engine == sqc::EngineKind::Oracle && !debug_; }

bool App::HasBreakpointGutter(const Document& doc) const {
    return doc.code && Debuggable(*doc.code) && current.engine == sqc::EngineKind::Oracle;
}

bool App::DebugBarVisible() const { return debug_ && ws_->id == debug_->workspace; }

std::vector<int> App::TabBreakpoints(const Document& doc) const {
    std::vector<int> out;
    if (!doc.code || !Debuggable(*doc.code) || current.engine != sqc::EngineKind::Oracle) return out;
    const auto& o = doc.code->object;
    const int offset = TabOffset(doc);
    for (const auto& b : breakpoints_)
        if (b.profileId == current.id && b.owner == o.schema && b.name == o.name && b.body == doc.code->body)
            for (int line : b.lines) out.push_back(line - 1 + offset);
    return out;
}

void App::ToggleBreakpoint(Document& doc, int tabLine) {
    if (!doc.code || !Debuggable(*doc.code)) return;
    const int line = tabLine - TabOffset(doc) + 1;
    if (line < 1) return;  // above the CREATE: not the object's source
    const auto& o = doc.code->object;
    auto it = std::find_if(breakpoints_.begin(), breakpoints_.end(), [&](const debug::ObjectBreakpoints& b) {
        return b.profileId == current.id && b.owner == o.schema && b.name == o.name && b.body == doc.code->body;
    });
    if (it == breakpoints_.end()) {
        breakpoints_.push_back({current.id, o.schema, o.name, o.type, doc.code->body, {}});
        it = breakpoints_.end() - 1;
    }
    auto& lines = it->lines;
    if (auto at = std::find(lines.begin(), lines.end(), line); at != lines.end()) {
        lines.erase(at);
        it->options.erase(line);  // issue #77: a breakpoint added there again starts plain
    } else
        lines.insert(std::upper_bound(lines.begin(), lines.end(), line), line);
    if (lines.empty()) breakpoints_.erase(it);
    // Applied to a run at its next command (SyncBreakpoints): the debugger's session may be busy.
    settings.breakpoints = debug::SaveBreakpoints(breakpoints_);
    SaveSettings();
    Invalidate();
}

std::vector<int> App::TabConditionalBreakpoints(const Document& doc) const {
    std::vector<int> out;
    if (!doc.code || !Debuggable(*doc.code) || current.engine != sqc::EngineKind::Oracle) return out;
    const auto& o = doc.code->object;
    const int offset = TabOffset(doc);
    for (const auto& b : breakpoints_)
        if (b.profileId == current.id && b.owner == o.schema && b.name == o.name && b.body == doc.code->body)
            for (const auto& [line, opt] : b.options)
                if (opt.Any()) out.push_back(line - 1 + offset);
    return out;
}

std::vector<MenuItem> App::BreakpointMenuItems(Document& doc, int tabLine) {
    std::vector<MenuItem> items;
    if (!HasBreakpointGutter(doc)) return items;
    const int line = tabLine - TabOffset(doc) + 1;
    if (line < 1) return items;
    const auto& o = doc.code->object;
    debug::BreakpointOptions now;
    bool has = false;
    for (const auto& b : breakpoints_)
        if (b.profileId == current.id && b.owner == o.schema && b.name == o.name && b.body == doc.code->body) {
            has = std::find(b.lines.begin(), b.lines.end(), line) != b.lines.end();
            if (const auto it = b.options.find(line); it != b.options.end()) now = it->second;
        }
    Document* d = &doc;
    items.push_back({has ? L"Remove breakpoint" : L"Add breakpoint", {}, false, true,
                     [this, d, tabLine] { ToggleBreakpoint(*d, tabLine); }});
    std::wstring shown = now.condition;
    if (shown.size() > 28) shown = shown.substr(0, 27) + L"\u2026";
    items.push_back({L"Condition...", shown, false, true, [this, d, tabLine, now, line] {
        Prompt(L"Breakpoint condition",
               L"Line " + std::to_wstring(line) + L" stops only when this is true, as an IF would test it: a PL/SQL "
               L"condition over the variables there, such as  i = 3  or  v_total > 100. Leave it empty to stop "
               L"every time.",
               now.condition, L"PL/SQL condition", L"OK", [this, d, tabLine, now](std::wstring text) {
                   debug::BreakpointOptions next = now;
                   next.condition = std::wstring(sqc::TrimView(text));
                   SetBreakpointOptions(*d, tabLine, next);
               });
    }});
    items.push_back({L"Hit count...", now.hitCount > 1 ? L"from hit " + std::to_wstring(now.hitCount) : L"", false, true,
                     [this, d, tabLine, now, line] {
        Prompt(L"Breakpoint hit count",
               L"Line " + std::to_wstring(line) + L" stops from this hit on - counting only the hits where its "
               L"condition, if it has one, is true. Leave it empty to stop on the first.",
               now.hitCount > 1 ? std::to_wstring(now.hitCount) : L"", L"Number of hits", L"OK",
               [this, d, tabLine, now](std::wstring text) {
                   text = std::wstring(sqc::TrimView(text));
                   debug::BreakpointOptions next = now;
                   next.hitCount = 0;
                   if (!text.empty()) {
                       if (text.find_first_not_of(L"0123456789") != std::wstring::npos || text.size() > 9) {
                           ShowMessage(L"Hit count", L"A hit count is a whole number, such as 10.");
                           return;
                       }
                       next.hitCount = _wtoi(text.c_str());
                   }
                   SetBreakpointOptions(*d, tabLine, next);
               });
    }});
    if (now.Any())
        items.push_back({L"Clear condition and hit count", {}, false, true,
                         [this, d, tabLine] { SetBreakpointOptions(*d, tabLine, {}); }});
    return items;
}

void App::SetBreakpointOptions(Document& doc, int tabLine, const debug::BreakpointOptions& options) {
    if (!doc.code || !Debuggable(*doc.code)) return;
    const int line = tabLine - TabOffset(doc) + 1;
    if (line < 1) return;
    const auto& o = doc.code->object;
    auto find = [&] {
        return std::find_if(breakpoints_.begin(), breakpoints_.end(), [&](const debug::ObjectBreakpoints& b) {
            return b.profileId == current.id && b.owner == o.schema && b.name == o.name && b.body == doc.code->body;
        });
    };
    auto it = find();
    const bool has = it != breakpoints_.end() && std::find(it->lines.begin(), it->lines.end(), line) != it->lines.end();
    if (!has && !options.Any()) return;  // clearing a line with nothing: nothing to do
    if (!has) {
        ToggleBreakpoint(doc, tabLine);  // a condition on a line without a breakpoint adds one
        it = find();
        if (it == breakpoints_.end()) return;
    }
    if (options.Any())
        it->options[line] = options;
    else
        it->options.erase(line);
    // New options count their hits afresh. The run's copy comes back with the next command, so
    // a change made while it is running is seen from the stop after that.
    if (debug_)
        if (const auto at = debug_->set.find(BreakpointKey(o.schema, o.name, doc.code->body, line)); at != debug_->set.end())
            debug_->hits.erase(at->second);
    settings.breakpoints = debug::SaveBreakpoints(breakpoints_);
    SaveSettings();
    Invalidate();
}

int App::TabDebugLine(const Document& doc) const {
    if (!DebugBarVisible() || debug_->state != DebugRun::State::Stopped) return -1;
    // A caller picked in the Debug panel's stack (issue #52): its line, where the call is.
    debug::Stop s = debug_->stop;
    const auto& in = debug_->seen;
    if (in.frame > 0 && in.frame < static_cast<int>(in.stack.size())) {
        const debug::Frame& f = in.stack[static_cast<size_t>(in.frame)];
        s.owner = f.owner;
        s.name = f.name;
        s.unitType = f.name.empty() ? std::string() : f.unitType;
        s.line = f.line;
    }
    if (s.line <= 0) return -1;
    if (s.owner.empty() && s.name.empty()) return &doc == debug_->origin ? debug_->originLine + s.line - 1 : -1;
    sqc::ObjectType type;
    bool body = false;
    if (!doc.code || !debug::UnitObject(s.unitType, type, body)) return -1;
    if (doc.code->object.schema != s.owner || doc.code->object.name != s.name || doc.code->body != body) return -1;
    return TabOffset(doc) + s.line - 1;
}

void App::StartDebug() {
    if (debug_) {
        if (!DebugBarVisible()) ShowMessage(L"A debug run is going", L"Only one debug run at a time: stop the one on " + debug_->title + L" first.");
        return;
    }
    if (!Connected() || current.engine != sqc::EngineKind::Oracle) {
        ShowMessage(L"Debugging needs Oracle",
                    L"The PL/SQL debugger works on Oracle connections. MySQL and MariaDB have no server debugging interface, "
                    L"and SQLite has no stored code.");
        return;
    }
    Document* d = ActiveDoc();
    if (!d) return;
    if (d->code) {
        ShowMessage(L"Start the run from a SQL tab",
                    L"A debug run starts from a block that calls the code, in a SQL tab - for example\n\n    BEGIN " +
                        Widen(d->code->object.schema) + L"." + Widen(d->code->object.name) +
                        L"(...); END;\n\nPut the caret in it and choose Debug. The breakpoints set in this tab apply to it.");
        return;
    }
    sqc::TextBuffer& b = d->buffer;
    const std::wstring text = b.GetText();
    uint32_t begin = 0, end = 0;
    if (b.HasSelection()) {
        begin = static_cast<uint32_t>(b.OffsetOf(b.SelStart()));
        end = static_cast<uint32_t>(b.OffsetOf(b.SelEnd()));
    } else if (!sqc::StatementAtCaret(text, CurrentDialect(), b.OffsetOf(b.caret), begin, end)) {
        d->runSummary = L"No statement at the caret to debug";
        Invalidate();
        return;
    }
    const std::wstring statement = text.substr(begin, end - begin);
    const std::wstring block = debug::AsBlock(statement);
    if (block.empty()) {
        ShowMessage(L"Debug runs PL/SQL",
                    L"Put the caret in a BEGIN ... END; block, or an EXEC or CALL of the program to debug. A plain SQL "
                    L"statement has no lines to step through.");
        return;
    }
    while (begin < end && iswspace(text[begin])) ++begin;
    int originLine = b.PosOf(begin).line;
    // EXEC and CALL are wrapped as BEGIN / call / END: the call, line 2, is the tab's line.
    const std::wstring first = sqc::ToUpperAscii(statement.substr(statement.find_first_not_of(L" \t\r\n"), 4));
    if (first.rfind(L"EXEC", 0) == 0 || first.rfind(L"CALL", 0) == 0) originLine -= 1;

    auto go = [this, d, block, originLine] {
        debug_ = std::make_unique<DebugRun>();
        debug_->workspace = ws_->id;
        debug_->profileId = current.id;
        debug_->title = d->DisplayTitle();
        debug_->origin = d;
        debug_->originLine = originLine;
        debug_->busy = true;
        debug_->where = L"Connecting\u2026";
        std::vector<debug::ObjectBreakpoints> mine;
        for (const auto& bp : breakpoints_)
            if (bp.profileId == current.id) mine.push_back(bp);
        const sqc::ConnectionProfile profile = current;
        const HWND hwnd = hwnd_;
        std::thread([this, hwnd, profile, mine, block] {
            std::shared_ptr<sqc::OracleDebugger> engine;
            std::wstring error;
            std::string missing;
            std::vector<debug::ObjectBreakpoints> lacking;
            try {
                engine = std::make_shared<sqc::OracleDebugger>(profile);
                missing = engine->MissingPrerequisites();
                if (missing.empty()) lacking = engine->WithoutDebugInfo(mine);
            } catch (const std::exception& e) {
                error = Widen(e.what());
            }
            PostToUi(hwnd, [this, engine, error, missing, lacking, block] {
                if (!debug_) return;
                debug_->busy = false;
                if (!error.empty() || !missing.empty()) {
                    debug_.reset();
                    ShowMessage(L"Can't start debugging", error.empty() ? Widen(missing) : error);
                    return;
                }
                debug_->engine = engine;
                if (lacking.empty()) {
                    BeginDebugRun(Narrow(block), {});
                    return;
                }
                std::wstring names;
                for (const auto& o : lacking)
                    names += L"\n    " + Widen(o.owner) + L"." + Widen(o.name) + (o.body ? L" (body)" : L"");
                Confirm(L"Compile with debug information?",
                        L"These have breakpoints but were compiled without the debug information the debugger needs to "
                        L"stop in them and show their variables:\n" + names +
                            L"\n\nCompiling them with debug runs ALTER ... COMPILE DEBUG. It is DDL, run on the debugger's own "
                            L"session, so it commits nothing of yours.",
                        L"Compile and debug", false, [this, block, lacking] { BeginDebugRun(Narrow(block), lacking); },
                        L"Cancel", [this] { debug_.reset(); });
            });
        }).detach();
        Invalidate();
    };
    // Production asks first (issue #9): a stopped run holds the target's locks and transaction.
    if (settings.confirmProduction && current.environment == sqc::Environment::Production) {
        Confirm(L"Debug on Production?",
                L"This runs the block on " + current.name +
                    L", a Production connection, under the debugger. While it is stopped its session keeps the locks it "
                    L"has taken, and other sessions that need those rows wait. What the code changes is kept only if you "
                    L"choose Commit at the end.",
                L"Debug", true, go);
        return;
    }
    go();
}

void App::BeginDebugRun(const std::string& block, std::vector<sqc::debug::ObjectBreakpoints> compile) {
    if (!debug_ || !debug_->engine) return;
    debug_->busy = true;
    debug_->state = DebugRun::State::Starting;
    debug_->where = L"Starting\u2026";
    std::vector<debug::ObjectBreakpoints> mine;
    for (const auto& bp : breakpoints_)
        if (bp.profileId == debug_->profileId) mine.push_back(bp);
    // The Debug panel comes forward for the run (issue #52), and the dock goes back to what it
    // was when the run ends.
    settings.beforeDebugTab = debug_->returnTab = settings.dockTab;
    settings.beforeDebugVisible = settings.dockVisible;
    debug_->returnHidden = !settings.dockVisible;
    settings.dockTab = Settings::DockTab::Debug;
    settings.dockVisible = true;
    const HWND hwnd = hwnd_;
    std::thread([this, hwnd, engine = debug_->engine, block, compile, mine, watches = watches_, expanded = debug_->expanded] {
        Outcome out;
        try {
            for (const auto& o : compile) engine->CompileWithDebug(o);
            out.stop = engine->Start(block);
            if (!out.stop.Ended()) {
                SyncBreakpoints(*engine, mine, out.set, out.note);
                // With breakpoints, run to the first; without, stop on the block's first line,
                // so a run always shows where it is before it is gone.
                std::string why;
                out.stop = engine->ContinueWith(out.set.empty() ? debug::Step::Into : debug::Step::Run,
                                                OptionsByNumber(mine, out.set), out.hits, why);
                if (!why.empty()) out.note = Widen(why);
            }
            AfterStop(*engine, out, watches, expanded);
        } catch (const std::exception& e) {
            out.failed = true;
            out.note = Widen(e.what());
        }
        PostToUi(hwnd, [this, engine, out] {
            if (out.inspected) OnDebugInspection(engine, out.inspection);
            AppendDebugOutput(out.finalOutput);
            if (debug_ && debug_->engine == engine) debug_->hits = out.hits;
            OnDebugOutcome(engine, out.stop, out.set, out.note, out.failed);
        });
    }).detach();
    Invalidate();
}

void App::OnDebugOutcome(const std::shared_ptr<sqc::OracleDebugger>& engine, const sqc::debug::Stop& stop,
                         const std::map<std::wstring, int>& set, const std::wstring& note, bool failed) {
    if (!debug_ || debug_->engine != engine) return;  // a run ended meanwhile
    debug_->busy = false;
    debug_->set = set;
    debug_->note = note;
    if (failed) FileLog::Write(L"Debugger: %s", note.c_str());
    debug_->stop = stop;
    if (failed || stop.Ended()) {
        EndDebugRun(failed ? note : std::wstring());
        return;
    }
    debug_->state = DebugRun::State::Stopped;
    debug_->where = WhereText(stop);
    if (stop.reason == "exception" || stop.reason == "unhandled")
        debug_->note = L"Stopped on an exception: ORA-" + std::to_wstring(stop.oer) + L", raised at " + WhereText(stop) + L".";
    else if (stop.result != 0)
        debug_->note = L"The debugger says: " + Widen(debug::ResultText(stop.result)) + L".";

    ShowDebugLocation(stop);
}

void App::ShowDebugLocation(const sqc::debug::Stop& stop) {
    // Show where it stopped: the block's own tab, or the object's code tab, opened if need be.
    Workspace* w = FindWorkspaceById(debug_->workspace);
    if (!w) return;
    WorkspaceScope scope(*this, *w);
    if (stop.owner.empty() && stop.name.empty()) {
        for (size_t i = 0; i < docs.size(); ++i)
            if (docs[i].get() == debug_->origin) activeDoc = i;
    } else {
        sqc::ObjectType type;
        bool body = false;
        if (debug::UnitObject(stop.unitType, type, body)) {
            bool open = false;
            for (size_t i = 0; i < docs.size(); ++i) {
                const Document& d = *docs[i];
                if (d.code && d.code->object.schema == stop.owner && d.code->object.name == stop.name && d.code->body == body) {
                    activeDoc = i;
                    open = true;
                }
            }
            if (!open) OpenCode({stop.owner, stop.name, type, ""}, body);
        }
    }
    if (Document* d = ActiveDoc(); d && d->code && d->Dirty())
        debug_->note = L"This tab has changed since it was compiled: its lines may not be the ones running.";
    Navigate(Page::Editor);
    Invalidate();
}

void App::DebugStep(sqc::debug::Step step) {
    if (!debug_ || debug_->busy || debug_->state != DebugRun::State::Stopped) return;
    RunDebugCommand(step, {});
}

void App::RunDebugCommand(sqc::debug::Step step, std::optional<sqc::debug::Location> runTo) {
    debug_->busy = true;
    debug_->state = DebugRun::State::Running;
    debug_->note.clear();
    std::vector<debug::ObjectBreakpoints> mine;
    for (const auto& bp : breakpoints_)
        if (bp.profileId == debug_->profileId) mine.push_back(bp);
    const HWND hwnd = hwnd_;
    std::thread([this, hwnd, engine = debug_->engine, set = debug_->set, hits = debug_->hits, mine, step, runTo,
                 watches = watches_, expanded = debug_->expanded]() mutable {
        Outcome out;
        out.set = std::move(set);
        out.hits = std::move(hits);
        try {
            SyncBreakpoints(*engine, mine, out.set, out.note);
            // Run to cursor: a breakpoint for this one run, deleted at the stop it causes.
            int temporary = 0;
            if (runTo) {
                temporary = engine->SetBreakpoint(*runTo);
                if (temporary <= 0) {
                    out.note = L"Can't run to that line: " + Widen(debug::ResultText(-temporary)) + L".";
                    out.unchanged = true;
                }
            }
            if (!out.unchanged) {
                std::string why;
                out.stop = engine->ContinueWith(step, OptionsByNumber(mine, out.set), out.hits, why);
                if (!why.empty()) out.note = Widen(why);
                if (temporary > 0 && !out.stop.Ended()) engine->DeleteBreakpoint(temporary);
            }
            AfterStop(*engine, out, watches, expanded);
        } catch (const std::exception& e) {
            out.failed = true;
            out.note = Widen(e.what());
        }
        PostToUi(hwnd, [this, engine, out] {
            if (out.inspected) OnDebugInspection(engine, out.inspection);
            AppendDebugOutput(out.finalOutput);
            if (debug_ && debug_->engine == engine) debug_->hits = out.hits;
            if (out.unchanged && debug_ && debug_->engine == engine) {
                debug_->busy = false;
                debug_->state = DebugRun::State::Stopped;
                debug_->set = out.set;
                debug_->note = out.note;
                Invalidate();
                return;
            }
            OnDebugOutcome(engine, out.stop, out.set, out.note, out.failed);
        });
    }).detach();
    Invalidate();
}

void App::DebugRunToCursor() {
    if (!debug_ || debug_->busy || debug_->state != DebugRun::State::Stopped) return;
    Document* d = ActiveDoc();
    if (!d || !d->code || !Debuggable(*d->code)) {
        debug_->note = L"Run to cursor works in a code tab: put the caret on a line of the procedure, function, trigger or body.";
        Invalidate();
        return;
    }
    const int line = d->buffer.caret.line - TabOffset(*d) + 1;
    if (line < 1) return;
    const auto& o = d->code->object;
    RunDebugCommand(debug::Step::Run, debug::Location{o.schema, o.name, o.type, d->code->body, line});
}

void App::StopDebug() {
    if (!debug_) return;
    debug_->stopping = true;
    if (debug_->busy) {
        // The debugger's session is waiting for a stop that may never come: break the target's
        // call instead, which ends it, and the waiting command comes back with the end.
        if (debug_->engine) debug_->engine->Interrupt();
        debug_->note = L"Stopping\u2026";
        Invalidate();
        return;
    }
    if (debug_->state == DebugRun::State::Stopped) RunDebugCommand(debug::Step::Abort, {});
}

void App::EndDebugRun(const std::wstring& failure) {
    debug_->state = DebugRun::State::Ending;
    debug_->busy = true;
    const auto engine = debug_->engine;
    std::wstring error = failure.empty() && engine ? Widen(engine->TargetError()) : failure;
    // Stop ends the target's call with an error of its own - ORA-06543 "execution aborted" after
    // an abort, ORA-01013 after a break - and that is what was asked for, not a failure.
    if (debug_->stopping && (error.find(L"ORA-06543") != std::wstring::npos || error.find(L"ORA-01013") != std::wstring::npos))
        error.clear();
    auto finish = [this, engine](bool commit) {
        const HWND hwnd = hwnd_;
        std::thread([this, hwnd, engine, commit] {
            std::wstring problem;
            try {
                if (engine) engine->Finish(commit);
            } catch (const std::exception& e) {
                problem = Widen(e.what());
            }
            PostToUi(hwnd, [this, engine, problem, commit] {
                if (!debug_ || debug_->engine != engine) return;
                const DebugRun run = std::move(*debug_);
                debug_.reset();
                if (settings.dockTab == Settings::DockTab::Debug) {  // issue #52: the dock as it was
                    settings.dockTab = run.returnTab;
                    if (run.returnHidden) settings.dockVisible = false;
                }
                if (!problem.empty()) ShowMessage(commit ? L"Commit failed" : L"Roll back failed", problem);
                if (Workspace* w = FindWorkspaceById(run.workspace))
                    for (auto& d : w->docs)
                        if (d.get() == run.origin) d->runSummary = commit ? L"Debug run ended, committed" : L"Debug run ended";
                Invalidate();
            });
        }).detach();
    };
    const std::wstring ended = error.empty() ? L"The block ran to its end." : L"The block failed:\n\n" + error;
    // Issue #49: the target's transaction ends by choice, never left open and never committed unasked.
    if (engine && engine->TargetHasTransaction()) {
        Confirm(L"The debug run has ended",
                ended + L"\n\nIt left changes that are not committed. Commit them, or roll them back?", L"Commit", false,
                [finish] { finish(true); }, L"Roll back", [finish] { finish(false); });
    } else {
        if (!error.empty()) ShowMessage(L"The debug run has ended", ended);
        finish(false);
    }
    Invalidate();
}

bool App::DebugKey(UINT key) {
    if (!DebugBarVisible()) return false;
    const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    switch (key) {
        case VK_F5:
            shift ? StopDebug() : DebugStep(debug::Step::Run);
            return true;
        case VK_F10:
            ctrl ? DebugRunToCursor() : DebugStep(debug::Step::Over);
            return true;
        case VK_F11:
            DebugStep(shift ? debug::Step::Out : debug::Step::Into);
            return true;
    }
    return false;
}

void App::PaintDebugBar(const Rect& r) {
    const Theme& t = theme;
    ui.FillRound(r, 4, WithAlpha(t.warning, 0.16f));
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 4, WithAlpha(t.warning, 0.6f));
    const bool stopped = !debug_->busy && debug_->state == DebugRun::State::Stopped;
    std::wstring caption;
    switch (debug_->state) {
        case DebugRun::State::Starting: caption = debug_->where; break;
        case DebugRun::State::Running: caption = L"Running\u2026"; break;
        case DebugRun::State::Stopped: caption = L"Stopped at " + debug_->where; break;
        case DebugRun::State::Ending: caption = L"Ending\u2026"; break;
    }
    struct Command {
        const char* id;
        const wchar_t* label;
        const wchar_t* tip;
        bool enabled;
        std::function<void()> run;
    };
    const Command commands[] = {
        {"debug.run", L"Continue", L"Run to the next breakpoint (F5)", stopped, [this] { DebugStep(debug::Step::Run); }},
        {"debug.over", L"Step over", L"The next line here, over calls (F10)", stopped, [this] { DebugStep(debug::Step::Over); }},
        {"debug.into", L"Step into", L"The next line, into a call (F11)", stopped, [this] { DebugStep(debug::Step::Into); }},
        {"debug.out", L"Step out", L"Back to the caller (Shift+F11)", stopped, [this] { DebugStep(debug::Step::Out); }},
        {"debug.cursor", L"Run to cursor", L"Run to the caret's line in a code tab (Ctrl+F10)", stopped, [this] { DebugRunToCursor(); }},
        {"debug.stop", L"Stop", L"End the run; then Commit or Roll back (Shift+F5)",
         debug_->state != DebugRun::State::Ending, [this] { StopDebug(); }},
    };
    // A narrow editor (the dock and the object tree both open) has no room for all six: they
    // ran on past the bar's left edge over the object tree (seen testing issue #51). The least
    // used go first - their keys still work, and the editor menu has Run to cursor - and what
    // is left is clipped to the bar.
    bool shown[std::size(commands)];
    std::fill(std::begin(shown), std::end(shown), true);
    auto needed = [&] {
        float w = 6;
        for (size_t i = 0; i < std::size(commands); ++i)
            if (shown[i]) w += ui.ButtonWidth(commands[i].label, 0) + 6;
        return w;
    };
    for (int drop : {4, 3, 2})
        if (needed() > RectWidth(r) - 12) shown[drop] = false;
    ui.PushClip(r);
    float x = r.right - 6;
    for (int i = static_cast<int>(std::size(commands)) - 1; i >= 0; --i) {
        if (!shown[i]) continue;
        const Command& c = commands[i];
        const float w = ui.ButtonWidth(c.label, 0);
        x -= w;
        const Rect br = D2D1::RectF(x, r.top + 4, x + w, r.bottom - 4);
        if (ui.Button(MakeId(c.id), br, c.label, 0, i == 5 ? ButtonStyle::Danger : ButtonStyle::Standard, c.enabled)) Defer(c.run);
        if (ui.Hovered(MakeId(c.id), br)) ui.Tooltip(c.tip);
        x -= 6;
    }
    ui.PopClip();
    const Rect text = D2D1::RectF(r.left + 12, r.top, std::max(r.left + 12, x - 8), r.bottom);
    ui.PushClip(text);
    const float cw = ui.Measure(caption, Font::BodyStrong);
    ui.Text(caption, text, Font::BodyStrong, t.text);
    if (!debug_->note.empty())
        ui.Text(debug_->note, D2D1::RectF(text.left + cw + 14, r.top, text.right, r.bottom), Font::Caption, t.textSecondary);
    ui.PopClip();
}
