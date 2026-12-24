// GitHub Copilot as the assistant's provider (issue #105): the panel's side of an ACP session.
// The protocol is Core's Copilot.h, the process CopilotClient, the tools' pipe McpHost's
// ChatToolPipe; the chat, its entries, the tools and their approvals are the panel's own, shared
// with Claude (AssistantPanel.cpp).
//
// One Copilot process per chat, started with the chat's first question: initialize, then
// session/new, then each question as session/prompt. Copilot streams the reply as session/update
// notifications, asks before each tool call (session/request_permission), and answers the
// prompt request when the turn is over. The tools themselves arrive over the pipe, from the
// "--chat-tools" helper Copilot started, and run through DispatchToolCall like Claude's.

#include <windows.h>

#include "App.h"
#include "AppPaths.h"
#include "AppVersion.h"
#include "Copilot.h"
#include "FileLog.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace json = sqc::json;
namespace copilot = sqc::copilot;

namespace {

constexpr wchar_t kCopilotSignIn[] = L"harborfell:copilot-login";  // as AssistantPanel.cpp's

std::wstring Trimmed(const std::wstring& s) { return std::wstring(sqc::TrimView(s)); }

// Copilot's working folder: an empty one of the app's own. Its file tools are switched off
// (Copilot.h), and this keeps it away from any project folder whatever it does.
std::wstring CopilotFolder() {
    std::wstring dir = sqc::LocalDataFolder();
    if (dir.empty()) return {};
    dir += L"\\Copilot";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring OwnExe() {
    wchar_t path[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return n > 0 && n < std::size(path) ? std::wstring(path, n) : std::wstring();
}

}  // namespace

std::unique_ptr<Chat> App::MakeChat() const {
    auto c = std::make_unique<Chat>();
    c->copilot = UsingCopilot();
    if (c->copilot) c->token = sqc::NewChatToken();
    return c;
}

sqc::ChatToolPipe& App::ChatTools() {
    if (!chatTools_) {
        const HWND hwnd = hwnd_;
        auto pending = assistantPending_;
        chatTools_ = std::make_unique<sqc::ChatToolPipe>([hwnd, pending] {
            if (!pending->exchange(true)) PostMessageW(hwnd, WM_APP_ASSISTANT, 0, 0);
        });
    }
    return *chatTools_;
}

void App::SetAssistantProvider(int provider) {
    provider = provider == 1 ? 1 : 0;
    if (provider == settings.assistantProvider) return;
    auto apply = [this, provider] {
        for (auto& d : docs)
            if (d->chat && d->chat->busy) StopChat(*d, L"Stopped.");
        for (auto& d : docs) d->chat.reset();  // a Copilot chat's process ends here
        settings.assistantProvider = provider;
        if (provider == 1) copilotPath = sqc::FindCopilot();
        SaveSettings();
        FileLog::Write(L"Assistant provider: %s", provider == 1 ? L"GitHub Copilot" : L"Claude");
        Invalidate();
    };
    bool open = false;
    for (const auto& d : docs)
        if (d->chat && !d->chat->entries.empty()) open = true;
    if (!open) {
        apply();
        return;
    }
    Confirm(provider == 1 ? L"Switch the assistant to GitHub Copilot?" : L"Switch the assistant to Claude?",
            L"The assistant uses one provider at a time. Open chats are closed.", L"Switch", false, apply);
}

void App::StartCopilotTurn(Document& doc, const std::string& content) {
    Chat& c = *doc.chat;
    c.requestStarted = Now();
    const std::string context = sqc::assistant::SystemPrompt(AssistantContext());
    const std::string text = copilot::PromptText(context, c.lastContext, content);
    if (c.agent && !c.session.empty()) {
        c.lastContext = context;
        SendCopilotPrompt(c, text);
        return;
    }
    c.queued = text;
    c.lastContext = context;  // sent with the queued prompt
    if (c.agent) return;      // still opening its session: the prompt goes when it is open

    if (c.entries.size() > 1) {
        // An earlier session ended (Copilot exited): this one starts with no memory of it.
        ChatEntry n;
        n.kind = ChatEntry::Kind::Notice;
        n.text = L"A new Copilot session: it doesn't remember the earlier questions in this chat.";
        c.entries.insert(c.entries.end() - 1, std::move(n));
    }
    const std::wstring folder = CopilotFolder();
    const HWND hwnd = hwnd_;
    auto pending = assistantPending_;
    c.agent = std::make_unique<sqc::CopilotProcess>(copilotPath, copilot::Arguments(), folder, [hwnd, pending] {
        if (!pending->exchange(true)) PostMessageW(hwnd, WM_APP_ASSISTANT, 0, 0);
    });
    if (!c.agent->Started()) {
        const std::wstring why = c.agent->StartError();
        c.agent.reset();
        FailTurn(doc, why, true);
        return;
    }
    FileLog::Write(L"Copilot: started %s", copilotPath.c_str());
    ChatTools();  // the pipe is open before the helper first asks
    c.initId = c.nextId++;
    c.agent->Send(copilot::Initialize(c.initId, Narrow(AppVersion())));
    UpdateTimers();
    Invalidate();
}

void App::SendCopilotPrompt(Chat& c, const std::string& text) {
    c.promptId = c.nextId++;
    c.ourCalls.clear();
    CopilotThinking(c);
    c.agent->Send(copilot::Prompt(c.promptId, c.session, text));
    UpdateTimers();
    Invalidate();
}

// An empty reply entry, so the panel shows "Thinking..." until Copilot's text arrives. Always
// the last entry: EndCopilotReply removes it, if it stayed empty, before anything follows it.
void App::CopilotThinking(Chat& c) {
    if (c.replyEntry >= 0) return;
    ChatEntry e;
    e.kind = ChatEntry::Kind::Assistant;
    e.streaming = true;
    c.entries.push_back(std::move(e));
    c.replyEntry = static_cast<int>(c.entries.size()) - 1;
}

void App::EndCopilotReply(Chat& c) {
    if (c.replyEntry >= 0 && c.replyEntry < static_cast<int>(c.entries.size())) {
        ChatEntry& e = c.entries[c.replyEntry];
        e.streaming = false;
        if (Trimmed(e.text).empty()) c.entries.erase(c.entries.begin() + c.replyEntry);
    }
    c.replyEntry = -1;
}

void App::OnCopilotLine(Document& doc, const std::string& line) {
    Chat& c = *doc.chat;
    const copilot::Incoming in = copilot::Parse(line);
    using Kind = copilot::Incoming::Kind;
    switch (in.kind) {
        case Kind::Response: {
            const int64_t id = in.id.IsNumber() ? static_cast<int64_t>(in.id.AsDouble()) : -1;
            if (id == c.initId && c.initId) {
                c.initId = 0;
                if (!in.error.IsNull()) {
                    bool signIn = false;
                    const std::wstring m = copilot::DescribeError(in.error, signIn);
                    c.agent.reset();
                    if (c.busy) FailTurn(doc, m, true);
                    return;
                }
                const int64_t version = static_cast<int64_t>(in.result.Get("protocolVersion").AsDouble());
                if (version != copilot::kProtocolVersion) {
                    c.agent.reset();
                    if (c.busy)
                        FailTurn(doc,
                                 L"This GitHub Copilot CLI speaks version " + std::to_wstring(version) +
                                     L" of the Agent Client Protocol, and Harborfell SQL speaks version 1. Update both, then ask again.",
                                 true);
                    return;
                }
                const json::Value& agent = in.result.Get("agentInfo");
                FileLog::Write(L"Copilot: %s %s, ACP %lld", Widen(agent.Get("name").AsString()).c_str(),
                               Widen(agent.Get("version").AsString()).c_str(), static_cast<long long>(version));
                c.newId = c.nextId++;
                c.agent->Send(copilot::NewSession(c.newId, CopilotFolder(), OwnExe(), ChatTools().Name(), c.token));
                return;
            }
            if (id == c.newId && c.newId) {
                c.newId = 0;
                c.session = in.result.Get("sessionId").AsString();
                if (!in.error.IsNull() || c.session.empty()) {
                    bool signIn = false;
                    const std::wstring m = in.error.IsNull() ? L"Copilot didn't open a session." : copilot::DescribeError(in.error, signIn);
                    FileLog::Write(L"Copilot: session/new failed: %s", m.c_str());
                    c.agent.reset();  // the next question starts afresh, signed in by then perhaps
                    c.session.clear();
                    c.lastContext.clear();
                    if (c.busy) FailTurn(doc, m, true, signIn ? sqc::assistant::ErrorAction{L"Sign in to Copilot", kCopilotSignIn} : sqc::assistant::ErrorAction{});
                    return;
                }
                if (!c.queued.empty() && c.busy) SendCopilotPrompt(c, c.queued);
                c.queued.clear();
                return;
            }
            if (id == c.promptId && c.promptId) {
                c.promptId = 0;
                const json::Value& usage = in.result.Get("usage");
                // Tokens only for the panel's count: Copilot bills by requests against the
                // account's plan, not tokens, so the month's Claude usage in Settings isn't touched.
                c.usage.input += static_cast<uint64_t>(usage.Get("inputTokens").AsDouble());
                c.usage.output += static_cast<uint64_t>(usage.Get("outputTokens").AsDouble());
                const std::string stop = in.result.Get("stopReason").AsString();
                FileLog::Write(L"Copilot: turn ended (%s), %.0f input / %.0f output tokens, %.1f s",
                               Widen(stop.empty() ? std::string("error") : stop).c_str(), usage.Get("inputTokens").AsDouble(),
                               usage.Get("outputTokens").AsDouble(), Now() - c.requestStarted);
                if (!in.error.IsNull()) {
                    bool signIn = false;
                    const std::wstring m = copilot::DescribeError(in.error, signIn);
                    FailTurn(doc, m, true, signIn ? sqc::assistant::ErrorAction{L"Sign in to Copilot", kCopilotSignIn} : sqc::assistant::ErrorAction{});
                    return;
                }
                if (stop == "refusal") {
                    FailTurn(doc, L"Copilot declined to answer this. Rephrase the question, or start a new chat.", true);
                    return;
                }
                EndCopilotReply(c);
                std::wstring note;
                if (stop == "max_tokens") note = L"The reply reached its length limit. Ask Copilot to continue.";
                else if (stop == "max_turn_requests") note = L"Copilot stopped after many steps. Ask it to continue.";
                if (!note.empty()) {
                    ChatEntry n;
                    n.kind = ChatEntry::Kind::Notice;
                    n.text = note;
                    c.entries.push_back(std::move(n));
                }
                // Anything still waiting belongs to a turn that is over.
                for (const auto& p : c.pending)
                    if (p.bridge && !p.done) ChatTools().Answer(p.bridge, "The question is over, so the tool didn't run.", true);
                c.pending.clear();
                c.busy = false;
                return;
            }
            return;  // an answer to something we no longer wait for (a stopped turn's prompt)
        }
        case Kind::Update: {
            // Only while a question is being answered, and only for our session: Copilot sends
            // notes of its own when a session opens ("Warning: ... skills ...") that aren't replies.
            if (!c.busy || !c.promptId || in.session != c.session) return;
            if (in.update == "agent_message_chunk") {
                if (in.text.empty()) return;
                CopilotThinking(c);
                ChatEntry& e = c.entries[c.replyEntry];
                e.text += Widen(in.text);
            } else if (in.update == "tool_call") {
                // The tool's own entry comes from the pipe; the text before it is finished.
                EndCopilotReply(c);
                if (copilot::IsOurToolCall(in)) c.ourCalls.insert(in.toolCallId);
            }
            return;
        }
        case Kind::Permission: {
            const std::string option = copilot::PermissionOption(in, c.ourCalls);
            const bool allowed = c.ourCalls.count(in.toolCallId) > 0 && !option.empty() &&
                                 option.find("allow") != std::string::npos;
            c.agent->Send(copilot::PermissionReply(in.id, option));
            if (!allowed) {
                // Copilot's own tools are hidden from it (Copilot.h), so this should never happen;
                // if it does, the user sees it.
                FileLog::Write(L"Copilot: refused its request to use %s", Widen(in.title).c_str());
                ChatEntry n;
                n.kind = ChatEntry::Kind::Notice;
                n.text = L"Copilot asked to use \u201C" + Widen(in.title) +
                         L"\u201D, which isn't one of Harborfell SQL's tools. Refused.";
                c.entries.push_back(std::move(n));
            }
            return;
        }
        case Kind::Request:
            // fs/..., terminal/...: the app offered none of them at initialize.
            c.agent->Send(copilot::ErrorReply(in.id, -32601, "Harborfell SQL doesn't offer " + in.method + "."));
            return;
        default:
            return;
    }
}

void App::OnChatToolCalls() {
    if (!chatTools_) return;
    std::vector<sqc::ChatToolPipe::Call> calls;
    chatTools_->Take(calls);
    for (auto& call : calls) {
        Document* owner = nullptr;
        for (auto& d : docs)
            if (d->chat && d->chat->copilot && !call.token.empty() && d->chat->token == call.token) owner = d.get();
        // A call is answered only for a chat that is answering a question now: a helper left
        // over from a closed chat, or anything else that found the pipe, gets nothing run.
        if (!owner || !owner->chat->busy || !owner->chat->promptId) {
            FileLog::Write(L"Copilot: refused a %s call for no question in progress", Widen(call.tool).c_str());
            chatTools_->Answer(call.id, "No question is being answered in Harborfell SQL, so the tool didn't run.", true);
            continue;
        }
        sqc::assistant::ToolCall tc;
        tc.id = "copilot-" + std::to_string(call.id);
        tc.name = call.tool;
        tc.input = std::move(call.input);
        EndCopilotReply(*owner->chat);
        DispatchToolCall(*owner, tc, call.id);
    }
    if (!calls.empty()) Invalidate();
}
