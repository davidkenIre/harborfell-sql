// The assistant changing the database (issue #69): run_statement, commit and rollback.
//
// What may run without asking is decided here, in the app, never by Claude: Core's
// CheckStatement says what a statement does, ApprovalReason whether the chat's mode lets it
// run at once, and anything else opens a dialog first. The system prompt only describes the
// rules, so Claude can say what will happen.
//
// The order of things:
//   1. A call queues (QueueAssistantWrite). Calls go one at a time: each may need a dialog,
//      and the editor's session runs one thing at a time anyway.
//   2. It is checked against the connection's access and the chat's mode. Refused: answered
//      at once with why, so Claude can explain or try something else.
//   3. If it must be asked about, the dialog shows why, what it does, and the SQL, with Run,
//      Put in editor (into the chat's tab, to change or run by hand) and Decline (Esc).
//   4. It runs on the session's query connection: the user's transaction, History, Ctrl+Break.
//      Its events come to OnAssistantRunEvent, not to a tab, so the editor's results stay.
//   5. Claude gets the rows (up to kAssistantRows), the rows affected or the error - with
//      Oracle's compile errors, which OracleConnection already puts in the message - and
//      whether the transaction now holds uncommitted changes.
//
// We considered running the statement in the chat tab's own editor, as if the user had pressed
// F9, which would have shown results in the grid for free. Rejected: it would replace whatever
// the user has open there, and a run Claude started would look like one the user started.

#include <ctime>

#include "App.h"
#include "FileLog.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace assistant = sqc::assistant;

namespace {

constexpr size_t kAssistantRows = 50;  // as run_read_only_query
constexpr size_t kAssistantResultChars = 16000;

std::string OneLine(const std::wstring& sql, size_t max) {
    std::wstring s;
    bool space = false;
    for (wchar_t ch : sql) {
        const bool blank = ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
        if (blank) {
            space = !s.empty();
            continue;
        }
        if (space) s += L' ';
        space = false;
        s += ch;
    }
    if (s.size() > max) s = s.substr(0, max - 1) + L"\u2026";
    return Narrow(s);
}

std::wstring Effect(const assistant::StatementCheck& c, bool autocommit) {
    using assistant::Change;
    switch (c.change) {
        case Change::Read: return L"Reads data.";
        case Change::Data:
            return autocommit ? L"Changes data. Autocommit is on, so it is committed as it runs."
                              : L"Changes data in your session's transaction. It stays uncommitted until you commit.";
        case Change::Structure:
            return c.commitsFirst ? L"Changes the database's structure. On this engine DDL is committed at once."
                                  : L"Changes the database's structure.";
        case Change::Code: return L"Runs code, which can change anything the connection's user may change.";
        case Change::Destructive:
            return c.commitsFirst ? L"Removes or replaces data or structure, and is committed at once."
                                  : L"Removes or replaces data or structure.";
    }
    return {};
}

}  // namespace

sqc::assistant::Mode App::AssistantMode() const {
    if (!Connected()) return assistant::Mode::ReadOnly;
    const int i = FindProfile(current.id);
    return assistant::EffectiveMode(i >= 0 ? profiles[i] : current);
}

void App::SetAssistantMode(assistant::Mode mode) {
    const int i = FindProfile(current.id);
    current.assistantMode = static_cast<int>(mode);
    if (i >= 0) {
        profiles[i].assistantMode = static_cast<int>(mode);
        profileStore.Save(profiles[i]);
    }
    FileLog::Write(L"%s: assistant mode %s", current.name.c_str(), assistant::ModeName(mode));
    Invalidate();
}

void App::QueueAssistantWrite(uint64_t id, const assistant::ToolCall& call) {
    assistantWrites.push_back({id, call});
    // Not now: FinishRound is still filing this round's calls, and an answer given before it
    // returns would find its pending entry missing.
    Defer([this] { NextAssistantWrite(); });
}

void App::NextAssistantWrite() {
    while (!assistantAsking && assistantRun.runId == 0 && assistantTxnTool == 0 && assistantRestoreRun == 0 &&
           !assistantWrites.empty()) {
        AssistantWrite w = std::move(assistantWrites.front());
        assistantWrites.pop_front();
        if (!ToolWaiting(w.tool)) continue;  // the turn was stopped meanwhile
        StartAssistantWrite(w);
    }
    // This runs from Defer, after the frame, so nothing repaints for it: a write answered at
    // once (issue #71's file tools) or a dialog it opened stayed unseen until the mouse next
    // moved - and an unseen dialog's Run button could still be clicked. Found screen-testing #71.
    Invalidate();
}

void App::CancelAssistantWrites() {
    assistantWrites.clear();
    assistantAsking = false;
    if (assistantRun.runId != 0 && session_) session_->Cancel();
}

void App::StartAssistantWrite(const AssistantWrite& w) {
    const uint64_t id = w.tool;
    const std::string& name = w.call.name;
    auto answer = [this, id](const std::string& message, const std::string& summary, bool error) {
        AnswerTool(id, message, summary, error);
    };
    if (!Connected() || !session_) {
        answer("Not connected to a database.", "Skipped " + name + ": not connected", true);
        return;
    }
    const int pi = FindProfile(current.id);
    const bool production = (pi >= 0 ? profiles[pi] : current).environment == sqc::Environment::Production;
    if (production) {
        // Issue #70. AssistantAccess already caps Production below Full, so the tools aren't
        // offered; this is the check that holds even if a call arrives anyway.
        answer("This is a Production connection, which the assistant never changes. Write the SQL for the user instead; "
               "Production changes go through their change-request scripts.",
               "Refused " + name + ": Production", true);
        return;
    }
    const assistant::Access access = AssistantAccess();
    const assistant::Mode mode = AssistantMode();
    std::string error;
    if (!assistant::ValidateToolInput(w.call, access, error, false, mode, ChangeScriptsReady())) {
        answer(error, "Refused " + name + ": " + error, true);
        return;
    }
    if (session_->Busy() || objectAction.runId != 0) {
        answer("A statement the user started is still running on this connection. Tell the user, and try again once "
               "it has finished.",
               "Skipped " + name + ": the editor is busy", true);
        return;
    }
    if (assistant::GroupOf(name) == assistant::ToolGroup::ChangeScripts) {
        StartChangeScriptTool(w);
        return;
    }
    const std::wstring where = production ? L"\n\nThis is " + current.name + L", a Production connection." : L"";
    const uint64_t workspace = ws_->id;
    auto declined = [this, id, name] {
        assistantAsking = false;
        AnswerTool(id, "The user declined. Nothing ran. Don't try this again unless the user asks.", "Declined " + name, false);
        NextAssistantWrite();
    };

    if (name == "commit" || name == "rollback") {
        const bool commit = name == "commit";
        if (!pendingChanges) {
            answer(commit ? "There is nothing to commit: the session has no open transaction."
                          : "There is nothing to roll back: the session has no open transaction.",
                   commit ? "Nothing to commit" : "Nothing to roll back", false);
            return;
        }
        auto go = [this, id, commit, workspace] {
            assistantAsking = false;
            if (!ToolWaiting(id) || !Connected() || ws_->id != workspace || session_->Busy()) {
                if (ToolWaiting(id)) AnswerTool(id, "The connection was busy or had changed; nothing was done.", "Not done", true);
                NextAssistantWrite();
                return;
            }
            assistantTxnTool = id;
            commit ? session_->Commit() : session_->Rollback();
        };
        // Commit always asks (the user chose this for issue #69: the last checkpoint is theirs).
        // Rollback only discards, so the Auto modes run it; Ask mode and Production ask.
        const bool ask = commit || production || mode == assistant::Mode::Ask;
        if (!ask) {
            go();
            return;
        }
        assistantAsking = true;
        const std::wstring what = pendingLocksOnly ? L"the open transaction and the locks it holds" : L"every uncommitted change in this session";
        Confirm(std::wstring(AssistantName()) + (commit ? L" asks to commit" : L" asks to roll back"), commit ? L"COMMIT" : L"ROLLBACK",
                commit ? L"Commit" : L"Roll back", !commit, go, L"Decline", declined);
        dialog_.monospace = true;
        dialog_.note = (commit ? L"Makes permanent " : L"Discards ") + what + L", yours and " + AssistantName() + L"'s alike." + where;
        return;
    }

    // run_statement
    assistant::StatementCheck check;
    if (!assistant::CheckStatement(Widen(w.call.input.Get("sql").AsString()), session_->SqlDialect(), check, error)) {
        answer(error, "Refused a statement: " + error, true);
        return;
    }
    const std::wstring reason = assistant::ApprovalReason(check, mode, production, pendingChanges, autocommit);
    auto run = [this, id, check, workspace] {
        assistantAsking = false;
        if (!ToolWaiting(id)) {
            NextAssistantWrite();
            return;
        }
        if (!Connected() || ws_->id != workspace || session_->Busy() || objectAction.runId != 0) {
            AnswerTool(id, "The connection was busy or had changed by the time the user approved; nothing ran. Try again.",
                       "Not run: the connection was busy", true);
            NextAssistantWrite();
            return;
        }
        assistantRun = {};
        assistantRun.tool = id;
        assistantRun.statement = check.statement;
        sqc::RunOptions options;
        options.fetchLimit = kAssistantRows;
        options.stopOnError = true;
        assistantRun.runId = session_->Run({Narrow(check.statement)}, options);
        FileLog::Write(L"%s: the assistant ran a statement (%S)", current.name.c_str(), OneLine(check.statement, 60).c_str());
        UpdateTimers();
        Invalidate();
    };
    if (reason.empty()) {
        run();
        return;
    }
    assistantAsking = true;
    const bool destructive = check.change == assistant::Change::Destructive;
    const std::wstring title = std::wstring(AssistantName()) +
                               (destructive                                    ? L" asks to run a destructive statement"
                                : check.change == assistant::Change::Structure ? L" asks to change the structure"
                                : check.change == assistant::Change::Code      ? L" asks to run code"
                                                                               : L" asks to change data");
    Confirm(title, check.statement, L"Run", destructive, run, L"Put in editor",
            [this, id, check] {
                assistantAsking = false;
                if (ToolWaiting(id)) {
                    for (auto& d : docs)
                        if (d->chat)
                            for (const auto& p : d->chat->pending)
                                if (p.id == id) ::InsertIntoEditor(*this, *d, check.statement + L";", false);
                    AnswerTool(id,
                               "The user put the statement into the editor to look at or run themselves. It has not run; "
                               "don't run it again unless they ask.",
                               "Put in the editor, not run", false);
                }
                NextAssistantWrite();
            });
    dialog_.monospace = true;  // the statement exactly as it will run; Ctrl+C copies it
    dialog_.note = reason + L"\n\n" + Effect(check, autocommit) + where;
    dialog_.tertiary = L"Decline";
    dialog_.onTertiary = declined;
}

bool App::OnAssistantRunEvent(const sqc::SessionEvent& e) {
    using T = sqc::SessionEvent::Type;
    if (e.type == T::TransactionEnded && assistantTxnTool != 0) {
        const uint64_t id = assistantTxnTool;
        assistantTxnTool = 0;
        pendingChanges = e.pendingChanges;
        pendingLocksOnly = e.locksOnly;
        AnswerTool(id, e.error ? "It failed: " + e.message : e.message, e.error ? "Failed: " + e.message : e.message, e.error);
        Defer([this] { NextAssistantWrite(); });
        return false;  // the editor still shows it, as for the user's own Commit
    }
    if (assistantRestoreRun != 0 && e.run == assistantRestoreRun) {
        // Putting CURRENT_SCHEMA back after a step: nothing to show.
        if (e.type == T::RunFinished) {
            assistantRestoreRun = 0;
            if (!e.schema.empty()) schemaName = Widen(e.schema);
            Defer([this] { NextAssistantWrite(); });
        }
        return true;
    }
    if (assistantRun.runId == 0 || e.run != assistantRun.runId) return false;
    if (assistantRun.step) {
        FinishAssistantStep(e);
        return true;
    }
    AssistantRun& r = assistantRun;
    switch (e.type) {
        case T::ResultStarted:
            r.results = true;
            r.columns = e.columns;
            r.rows.clear();
            return true;
        case T::Rows:
            for (const auto& row : e.rows)
                if (r.rows.size() < kAssistantRows) r.rows.push_back(row);
            return true;
        case T::ResultFinished:
            r.more = r.more || e.limited;
            return true;
        case T::StatementFinished: {
            r.error = e.error;
            r.message = e.message;
            r.affected = e.affected;
            r.elapsed = e.elapsed;
            sqc::HistoryEntry h;
            h.when = static_cast<int64_t>(std::time(nullptr));
            h.connection = current.name;
            h.sql = r.statement;
            h.seconds = e.elapsed;
            h.ok = !e.error;
            h.message = Widen(e.message);
            h.rows = r.results ? static_cast<int64_t>(r.rows.size()) : e.affected;
            history.Add(h);
            ++historyRevision;
            return true;
        }
        case T::RunFinished:
            break;
        default:
            return true;
    }

    pendingChanges = e.pendingChanges;
    pendingLocksOnly = e.locksOnly;
    const AssistantRun done = std::move(assistantRun);
    assistantRun = {};
    const std::string line = "`" + OneLine(done.statement, 48) + "`";
    std::string message, summary;
    bool error = false;
    if (e.cancelled) {
        message = "The statement was cancelled before it finished. Check what it did before running anything else.";
        summary = "Cancelled " + line;
        error = true;
    } else if (done.error) {
        message = "The statement failed: " + done.message;
        summary = "Ran " + line + ": failed";
        error = true;
    } else if (done.results) {
        std::string out;
        for (size_t i = 0; i < done.columns.size(); ++i) out += (i ? "\t" : "") + done.columns[i].name;
        out += "\n";
        for (const auto& row : done.rows) {
            for (size_t i = 0; i < row.size(); ++i) out += (i ? "\t" : "") + (row[i].null ? std::string("NULL") : row[i].text);
            out += "\n";
        }
        if (done.more) out += "[stopped at " + std::to_string(kAssistantRows) + " rows; there are more]\n";
        message = out;
        summary = "Ran " + line + " (" + std::to_string(done.rows.size()) + (done.more ? "+" : "") +
                  (done.rows.size() == 1 ? " row)" : " rows)");
    } else {
        message = done.message.empty() ? std::string("Done.") : done.message;
        if (done.affected >= 0) message += " Rows affected: " + std::to_string(done.affected) + ".";
        summary = "Ran " + line + (done.affected >= 0 ? " (" + std::to_string(done.affected) + (done.affected == 1 ? " row)" : " rows)") : "");
    }
    if (!e.cancelled && pendingChanges)
        message += pendingLocksOnly ? "\nThe session now holds locks in an open transaction until it is committed or rolled back."
                                    : "\nThe session's transaction has uncommitted changes; they are not permanent until committed.";
    if (message.size() > kAssistantResultChars) message = message.substr(0, kAssistantResultChars) + "\n[cut short]";
    AnswerTool(done.tool, message, summary, error);
    // Structure may have changed: the tree and the schema browser show the database as it is now.
    if (!done.results) RefreshTree();
    Defer([this] { NextAssistantWrite(); });
    Invalidate();
    return true;
}
