#pragma once

// GitHub Copilot as the assistant's provider (issue #105): the protocol, with no process and
// no window, so the tests can feed it canned messages.
//
// How it is put together, and why:
//
//   panel --ACP over stdio--> copilot --acp --MCP over stdio--> SQLClient.UI.exe --chat-tools
//                                                                    --named pipe--> the app
//
// - ACP (the Agent Client Protocol, agentclientprotocol.com) is how the Copilot CLI is driven
//   by an editor: "copilot --acp" speaks JSON-RPC 2.0, one message per line, on stdin and
//   stdout. It is documented in "copilot help acp" and is an open standard other agents speak
//   too. The issue's first finding was GitHub's Copilot SDK, which drives the same runtime over
//   its own protocol; ACP was chosen over it because it is the public, documented surface the
//   CLI offers editors, where the SDK's wire protocol is the SDK's internal business and there
//   is no C++ SDK to hide it.
// - The runtime owns the conversation and the agent loop, unlike the Messages API. So the app
//   doesn't send history: it opens a session and sends each question with session/prompt.
// - The app's tools reach Copilot as an MCP server, because ACP has no way for a client to
//   offer tools of its own; it does let the client name MCP servers for the session. The
//   server is the app's own exe started with "--chat-tools", which only relays each call over a
//   named pipe to the running app (as "--mcp" does for issue #98). The call is then checked and
//   run exactly as one of Claude's tool calls is: the same access levels, modes, approvals and
//   the never-change-Production rule, all in the app.
// - Copilot's own tools (shell, file reads and edits, web fetch, sub-agents, skills) are not
//   available to it at all: "--available-tools" names only the app's. That was checked against
//   the CLI (1.0.129): without it, the model listed powershell, view, apply_patch, web_fetch and
//   more; with it, only the named tools. Some built-in reads run without asking the client, so
//   refusing permission requests alone would not have been enough. Permission requests are
//   still answered here, as a second line: allowed for the app's own tools only (their approvals
//   happen in the app), refused for anything else.

#include <set>
#include <string>
#include <vector>

#include "Assistant.h"
#include "Json.h"

namespace sqc::copilot {

// The MCP server's name in the session. Not "harborfell-sql", the agents' server of issue #98,
// which a user may also have added to Copilot's own configuration: the names would collide.
constexpr const char* kToolServer = "harborfell-chat";
constexpr int kProtocolVersion = 1;  // ACP's

// The environment variable that carries a chat's token to the "--chat-tools" helper.
constexpr const wchar_t* kTokenVariable = L"HARBORFELL_CHAT_TOKEN";

// Every tool the assistant can ever offer, as MCP's tools/list wants them. Copilot reads the
// list once, when the session starts, so it is the whole set: each call is checked against
// what the chat may use at that moment (Offered), as Claude's tool list is built per request.
json::Value ChatTools();
std::vector<std::string> ToolNames();
// Whether a tool is offered now, by the rules ToolDefinitions uses. why: for the model.
bool Offered(const std::string& name, const assistant::Context& context, std::string& why);

// The command-line arguments for "copilot": ACP, only the app's tools, no built-in MCP servers
// (GitHub's), no custom instructions from AGENTS.md and the like (the working folder is empty
// anyway), and no self-update while the app drives it.
std::vector<std::wstring> Arguments();

// --- Messages to Copilot -----------------------------------------------------------------------

std::string Initialize(int id, const std::string& appVersion);
// helper: the app's exe; pipe: the chat-tools pipe; token: this chat's.
std::string NewSession(int id, const std::wstring& folder, const std::wstring& helper, const std::wstring& pipe,
                       const std::string& token);
std::string Prompt(int id, const std::string& session, const std::string& text);
std::string Cancel(const std::string& session);  // a notification: no reply
std::string PermissionReply(const json::Value& id, const std::string& optionId);
std::string ErrorReply(const json::Value& id, int code, const std::string& message);

// --- Messages from Copilot ---------------------------------------------------------------------

struct Incoming {
    enum class Kind {
        Response,    // to one of ours: id, result or error
        Update,      // session/update
        Permission,  // session/request_permission: id, toolCallId, title, options
        Request,     // anything else asking for an answer (fs/..., terminal/...): refuse it
        Notification,
        Invalid,
    } kind = Kind::Invalid;
    json::Value id;
    std::string method;
    json::Value result, error;
    std::string session;
    // An update: sessionUpdate's kind ("agent_message_chunk", "tool_call", ...), its text,
    // and for tool calls their id, title and status.
    std::string update, text, toolCallId, title, status;
    json::Value options;  // a permission request's
};
Incoming Parse(const std::string& line);

// The option to answer a permission request with: allow once for a call the app's own tool
// server made (ours holds the toolCallIds whose tool_call update named it), refuse anything
// else. Empty when the request offers neither (then it is answered as cancelled).
std::string PermissionOption(const Incoming& request, const std::set<std::string>& ours);
// Whether a tool_call update is one of the app's tools: its title is "harborfell-chat-<tool>".
bool IsOurToolCall(const Incoming& update);

// A one-line, user-facing reading of an error Copilot answered with. signIn: it is about
// signing in (not signed in, the sign-in expired), so the panel offers to sign in.
std::wstring DescribeError(const json::Value& error, bool& signIn);

// The text sent for one question: the app's context (SystemPrompt) when it differs from the one
// sent last, then the question. ACP has no system prompt, so the context rides with the message.
std::string PromptText(const std::string& context, const std::string& lastContext, const std::string& question);

// --- The "--chat-tools" helper's protocol --------------------------------------------------

struct ToolResult {
    std::string text;
    bool error = false;
};
class ToolBackend {
public:
    virtual ~ToolBackend() = default;
    virtual ToolResult Call(const std::string& name, const json::Value& input) = 0;  // may block for a long time
};
// One MCP message in; the reply, or "" for a notification. Answers initialize, ping, tools/list
// (ChatTools) and tools/call, which goes to the backend whatever its name: the app decides.
std::string HandleToolMessage(const std::string& line, ToolBackend& backend);

}  // namespace sqc::copilot
