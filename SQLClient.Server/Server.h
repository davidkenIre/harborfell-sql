#pragma once

// The engine without the window (issue #142): Core's and Data's sessions behind JSON-RPC 2.0,
// for the VS Code extension. One message per line on stdin and stdout, as the MCP helper does
// (McpHost.cpp), rather than LSP's Content-Length framing: a JSON writer never emits a raw
// newline, so a line is a frame, and a test can be read by eye.
//
// The transport is main.cpp's; this class takes a line and answers through `send`, so the
// tests drive it with no process and no pipe.
//
// Threads: Handle is called on one thread (stdin's). Answers that need the database come from
// a session's workers. `send` is therefore called from several threads, one call at a time.
//
// What the client is trusted with: it is the user's own editor, holding the user's own
// passwords, so there is no access control here. What IS enforced here, not left to the
// client, is the Production question (issue #9): a run that may change a Production
// connection is refused with needsConfirmation until it is sent again with confirmed. A new
// command added to the extension later then can't forget to ask.

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine.h"
#include "Json.h"

namespace sqc::server {

// Raised only for a change an older client could not cope with. The extension ships its own
// server, so a mismatch means a broken install, and it says so.
constexpr int kProtocol = 1;

// JSON-RPC's own codes, and one of ours.
constexpr int kParseError = -32700, kInvalidRequest = -32600, kUnknownMethod = -32601, kInvalidParams = -32602;
constexpr int kFailed = -32000;  // the request was understood and failed: message is for the user

class Server {
public:
    using Send = std::function<void(const std::string& line)>;  // without the newline
    explicit Server(Send send);
    // Closes every session, which rolls back what was not committed. Waits for them, but not
    // for ever: a connection stuck in a network timeout must not keep the process alive.
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void Handle(const std::string& line);

private:
    struct Live;     // one open session and the requests waiting on it
    struct Closing;  // the count of sessions being closed in the background

    json::Value Dispatch(const std::string& method, const json::Value& params, const json::Value& id, bool& deferred);
    json::Value Run(Live& live, const json::Value& params, const json::Value& id, bool& deferred);
    void Connect(const json::Value& params, const json::Value& id);
    void Drain(Live& live);
    void Close(const std::string& session);
    std::shared_ptr<Live> Find(const json::Value& params);

    void Reply(const json::Value& id, json::Value result);
    void Fail(const json::Value& id, int code, const std::string& message);
    void Notify(const char* method, json::Value params);
    void Write(const json::Value& message);

    Send send_;
    std::mutex sendLock_;
    std::mutex sessionsLock_;
    std::map<std::string, std::shared_ptr<Live>> sessions_;
    uint64_t next_ = 1;  // session numbers; stdin's thread only
    std::shared_ptr<Closing> closing_;
};

// For the tests as well as the server: a profile as the extension sends it, and back.
ConnectionProfile ProfileFromJson(const json::Value& v);  // throws std::invalid_argument
json::Value ProfileToJson(const ConnectionProfile& p);

// Whether a Production connection asks before this statement. Wider than the desktop app's
// IsModifying: a statement Classify does not know (T-SQL's IF ... DELETE, a bare procedure
// name, MariaDB's ANALYZE DELETE) is asked about too, since "unknown" is not "harmless".
bool AsksOnProduction(std::wstring_view statement);

}  // namespace sqc::server
