#pragma once

// The app's half of the MCP server (issue #98; the protocol and the design are in Core's
// Mcp.h): a named pipe the "--mcp" helper asks, and the code that answers it - which
// connections are switched on, and running a read-only tool on one.
//
// The pipe is the trust boundary, so it is shut to everyone but the user:
// - its DACL grants only the user's own SID (no Everyone, no Administrators, no app
//   containers), and it carries Windows' default medium integrity label, so a sandboxed
//   low-integrity process of the same user (a browser's renderer) cannot open it either;
// - PIPE_REJECT_REMOTE_CLIENTS: never over the network (SMB), whatever the DACL says;
// - FILE_FLAG_FIRST_PIPE_INSTANCE, and the name carries the user's SID: the app never joins a
//   pipe someone else made first, and the helper checks that the process at the other end runs
//   as the same user before sending anything, so another account can't squat the name and
//   listen in. The helper opens it at identification level only, so the app can't impersonate
//   it either.
// And everything that arrives is checked again here, as if the helper were hostile: it is just
// a program anyone of this user can start, so the app decides - which connection, which tool,
// which access - and never trusts what the helper says it already checked.

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Engine.h"
#include "Mcp.h"

namespace sqc {

// "\\.\pipe\HarborfellSQL-mcp-<the user's SID>".
std::wstring McpPipeName();

// One request, one reply: connects, checks the server runs as this user, writes, reads, closes.
// False with error set when the app isn't there (or the check fails).
bool McpPipeRequest(const std::wstring& pipe, const std::string& request, std::string& reply, std::string& error);

// What the host did, for the app's log and History.
struct McpCallRecord {
    std::wstring connection;  // the profile's name
    std::string tool;
    std::string input;  // the arguments, as JSON
    std::string summary;
    double seconds = 0;
    bool ok = true;
};

class McpHost {
public:
    using Profiles = std::function<std::vector<ConnectionProfile>()>;
    using Report = std::function<void(const McpCallRecord&)>;
    // profiles: read for every request, so a connection switched off is off at once. report is
    // called on the pipe thread.
    McpHost(Profiles profiles, Report report);
    ~McpHost();  // stops

    // Serves the pipe on its own thread. If another instance has it already, keeps trying
    // every few seconds, so the next instance takes over when that one closes.
    void Start(const std::wstring& pipe = McpPipeName());
    void Stop();

    // One request from the helper, answered. Public for the tests; the pipe thread calls it.
    //   {"op":"connections"}  -> {"connections":[{"name","engine","environment","access","dialect"}]}
    //   {"op":"call","connection":name,"tool":name,"input":{...}} -> {"text","error"}
    std::string Answer(const std::string& request);

private:
    void Serve(std::wstring pipe);

    Profiles profiles_;
    Report report_;
    std::map<std::wstring, std::unique_ptr<Connection>> open_;  // by profile id; the pipe thread's only
    std::thread thread_;
    std::wstring pipe_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> serving_{false};  // the thread holds the pipe (not another instance)
};

// The helper's Backend: asks the running app over the pipe. Throws std::runtime_error with a
// message for the agent when the app isn't running.
class McpPipeBackend : public mcp::Backend {
public:
    explicit McpPipeBackend(std::wstring pipe = McpPipeName()) : pipe_(std::move(pipe)) {}
    std::vector<mcp::Connection> Connections() override;
    mcp::Result Call(const mcp::Connection& connection, const assistant::ToolCall& call) override;

private:
    json::Value Ask(const json::Value& request);
    std::wstring pipe_;
};

// The "--mcp" helper: MCP over stdin and stdout until stdin closes. Returns the exit code.
int RunMcpHelper();

// --- The assistant's tools for GitHub Copilot (issue #105; the design is in Core's Copilot.h) --

// The app's pipe for the "--chat-tools" helper Copilot starts. One for the whole app; each chat
// has its own random token, which its helper sends with every call, so a call is always for one
// chat and a call with no live chat's token is refused. The pipe is shut as McpHost's is (only
// this user's SID, local clients only, the client checked to run as this user), and its name
// carries a random part as well, so it can't be guessed ahead of time.
// A call waits, on its own thread, until the app answers it: that may take minutes when the
// user is asked to approve a change.
class ChatToolPipe {
public:
    struct Call {
        uint64_t id = 0;
        std::string token, tool;
        json::Value input;
    };
    explicit ChatToolPipe(std::function<void()> notify);
    ~ChatToolPipe();
    ChatToolPipe(const ChatToolPipe&) = delete;
    ChatToolPipe& operator=(const ChatToolPipe&) = delete;

    const std::wstring& Name() const { return name_; }
    void Take(std::vector<Call>& calls);
    void Answer(uint64_t id, std::string text, bool error);

private:
    struct State;
    std::shared_ptr<State> state_;
    std::wstring name_;
    std::thread accept_;
};

// A new random token for a chat: 32 hex digits.
std::string NewChatToken();

// The "--chat-tools <pipe>" helper: MCP over stdin and stdout, every tools/call relayed to the
// app with the token from the environment (copilot::kTokenVariable). Returns the exit code.
int RunChatToolsHelper(const std::wstring& pipe);

}  // namespace sqc
