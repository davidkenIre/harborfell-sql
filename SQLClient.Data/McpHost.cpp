#include "McpHost.h"

#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <random>
#include <stdexcept>

#include "Copilot.h"

#include "AssistantTools.h"
#include "Engines.h"
#include "Text.h"

namespace sqc {

namespace {

using json::Value;

constexpr DWORD kMaxMessage = 4 * 1024 * 1024;  // a request is small; a reply is capped near 16 KB

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle() {
        if (h != INVALID_HANDLE_VALUE && h) CloseHandle(h);
    }
};

// The SID of the user a token belongs to, as "S-1-5-21-...", or empty.
std::wstring TokenSid(HANDLE token) {
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (!size) return {};
    std::vector<BYTE> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) return {};
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) return {};
    std::wstring sid = text;
    LocalFree(text);
    return sid;
}

std::wstring ProcessSid(DWORD pid) {
    Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    if (!process.h) return {};
    Handle token;
    if (!OpenProcessToken(process.h, TOKEN_QUERY, &token.h)) return {};
    return TokenSid(token.h);
}

std::wstring UserSid() {
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h)) return {};
    return TokenSid(token.h);
}

// One message from a message-mode pipe.
bool ReadMessage(HANDLE h, std::string& out) {
    out.clear();
    char buffer[16384];
    for (;;) {
        DWORD got = 0;
        const BOOL ok = ReadFile(h, buffer, sizeof buffer, &got, nullptr);
        out.append(buffer, got);
        if (out.size() > kMaxMessage) return false;
        if (ok) return true;
        if (GetLastError() != ERROR_MORE_DATA) return false;
    }
}

bool WriteAll(HANDLE h, const std::string& s) {
    DWORD wrote = 0;
    return WriteFile(h, s.data(), static_cast<DWORD>(s.size()), &wrote, nullptr) && wrote == s.size();
}

const char* EnvironmentWord(Environment e) {
    switch (e) {
        case Environment::Development: return "Development";
        case Environment::Test: return "Test";
        case Environment::Production: return "Production";
        default: return "";
    }
}

Value Error(const std::string& text) {
    Value v = Value::MakeObject();
    v["text"] = text;
    v["error"] = true;
    return v;
}

}  // namespace

std::wstring McpPipeName() { return L"\\\\.\\pipe\\HarborfellSQL-mcp-" + UserSid(); }

bool McpPipeRequest(const std::wstring& pipe, const std::string& request, std::string& reply, std::string& error) {
    Handle h;
    // The app answers one call at a time, so a busy pipe is waited for - up to a minute, long
    // enough for another agent's query to finish.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    for (;;) {
        // SECURITY_IDENTIFICATION: the server may learn who we are, never act as us.
        h.h = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                          SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h.h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY || std::chrono::steady_clock::now() > until) {
            error = "Harborfell SQL isn't running, so there is nothing to ask. Ask the user to open it (the connections and "
                    "their settings are there), then try again.";
            return false;
        }
        WaitNamedPipeW(pipe.c_str(), 2000);
    }
    // Only a server running as this same user is spoken to (see McpHost.h).
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(h.h, &pid) || ProcessSid(pid) != UserSid() || UserSid().empty()) {
        error = "The Harborfell SQL pipe is held by a process that isn't running as this user. Nothing was sent.";
        return false;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(h.h, &mode, nullptr, nullptr) || !WriteAll(h.h, request) || !ReadMessage(h.h, reply)) {
        error = "Harborfell SQL stopped answering.";
        return false;
    }
    return true;
}

// --- The host, in the app --------------------------------------------------------------------

McpHost::McpHost(Profiles profiles, Report report) : profiles_(std::move(profiles)), report_(std::move(report)) {}

McpHost::~McpHost() { Stop(); }

void McpHost::Start(const std::wstring& pipe) {
    if (thread_.joinable()) return;
    stop_ = false;
    pipe_ = pipe;
    thread_ = std::thread([this, pipe] { Serve(pipe); });
}

void McpHost::Stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    // ConnectNamedPipe blocks; a connection of our own wakes it. Only if it is ours: when
    // another instance holds the name, the thread is in its retry sleep and sees stop_ there.
    if (serving_) {
        HANDLE h = CreateFileW(pipe_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    thread_.join();
}

void McpHost::Serve(std::wstring pipe) {
    // Only this user's SID, full access; P: protected, so nothing is inherited onto it.
    const std::wstring sddl = L"D:P(A;;GA;;;" + UserSid() + L")";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return;
    SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
    HANDLE h = INVALID_HANDLE_VALUE;
    while (!stop_) {
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateNamedPipeW(pipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                                 65536, 0, &sa);
            if (h == INVALID_HANDLE_VALUE) {
                // Another instance has it (or someone else does: then the helper's owner check
                // refuses to talk to them). Try again in a few seconds.
                for (int i = 0; i < 30 && !stop_; ++i) Sleep(100);
                continue;
            }
            serving_ = true;
        }
        const bool connected = ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
        if (stop_) break;
        std::string request;
        if (connected && ReadMessage(h, request)) {
            std::string reply;
            try {
                reply = Answer(request);
            } catch (const std::exception& e) {
                reply = json::Dump(Error(std::string("Harborfell SQL failed: ") + e.what()));
            }
            WriteAll(h, reply);
            FlushFileBuffers(h);
        }
        DisconnectNamedPipe(h);
    }
    serving_ = false;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    LocalFree(sd);
    open_.clear();
}

std::string McpHost::Answer(const std::string& request) {
    Value msg;
    try {
        msg = json::Parse(request);
    } catch (...) {
        return json::Dump(Error("Not a request."));
    }
    const std::string op = msg.Get("op").AsString();
    // The switched-on connections, read fresh: one turned off is off for the very next call.
    std::vector<std::pair<ConnectionProfile, assistant::Access>> on;
    for (auto& p : profiles_()) {
        if (!p.mcp) continue;
        const assistant::Access a = mcp::Cap(assistant::EffectiveAccess(p));
        if (a != assistant::Access::Off) on.emplace_back(std::move(p), a);
    }
    if (op == "connections") {
        Value list = Value::MakeArray();
        for (const auto& [p, a] : on) {
            Value c = Value::MakeObject();
            c["name"] = Narrow(p.name);
            c["engine"] = Narrow(EngineName(p.engine));
            c["environment"] = EnvironmentWord(p.environment);
            c["access"] = static_cast<double>(a);
            c["dialect"] = static_cast<double>(DialectOf(p.engine));
            list.Push(std::move(c));
        }
        Value out = Value::MakeObject();
        out["connections"] = std::move(list);
        return json::Dump(out);
    }
    if (op != "call") return json::Dump(Error("Unknown request."));

    const std::wstring name = Widen(msg.Get("connection").AsString());
    const std::pair<ConnectionProfile, assistant::Access>* target = nullptr;
    for (const auto& entry : on)
        if (entry.first.name == name) target = &entry;
    if (!target) return json::Dump(Error("No connection named \"" + Narrow(name) + "\" is switched on for AI agents."));
    const ConnectionProfile& p = target->first;
    const assistant::Access access = target->second;

    McpCallRecord record;
    record.connection = p.name;
    assistant::ToolCall call;
    call.id = "mcp";
    call.name = record.tool = msg.Get("tool").AsString();
    call.input = msg.Get("input");
    if (!call.input.IsObject()) call.input = Value::MakeObject();
    record.input = json::Dump(call.input);
    // Checked again here, whatever the helper did: a database tool, allowed at this access,
    // with exactly its arguments. RunAssistantTool checks once more, and runs it read-only.
    std::string why;
    if (!assistant::ValidateToolInput(call, access, why) || assistant::GroupOf(call.name) != assistant::ToolGroup::Database) {
        record.ok = false;
        record.summary = "Refused: " + (why.empty() ? std::string("not a read-only database tool") : why);
        if (report_) report_(record);
        return json::Dump(Error(why.empty() ? "That tool isn't available here." : why));
    }

    const auto started = std::chrono::steady_clock::now();
    Value out;
    // Keyed by what was connected to as well as the id, so an edited connection reconnects.
    const std::wstring key = p.id + L"|" + p.Describe();
    auto& conn = open_[key];
    if (!conn) {
        // Windows authentication (SQL Server with no user, issue #115) and Oracle's external
        // login (issue #140) have no password to ask for.
        if (p.engine != EngineKind::Sqlite && !p.ExternalSignIn() && p.password.empty() && !p.savePassword) {
            out = Error("This connection asks for its password each time, so an agent can't sign in to it. The user can "
                        "turn on Remember password for it in Harborfell SQL.");
        } else {
            try {
                conn = OpenConnection(p);
            } catch (const std::exception& e) {
                out = Error(std::string("Couldn't connect: ") + e.what());
            }
        }
    }
    if (conn) {
        const ToolOutcome o = RunAssistantTool(*conn, call, access, DialectOf(p.engine));
        out = Value::MakeObject();
        out["text"] = o.content;
        out["error"] = o.error;
        record.summary = o.summary;
        // A failure may be a dead connection (RunAssistantTool turns every database error into
        // text); the next call connects afresh rather than failing the same way.
        if (o.error) open_.erase(key);
    } else {
        open_.erase(key);
        record.summary = out.Get("text").AsString();
    }
    record.ok = !out.Get("error").AsBool();
    record.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (report_) report_(record);
    return json::Dump(out);
}

// --- The helper ------------------------------------------------------------------------------

Value McpPipeBackend::Ask(const Value& request) {
    std::string reply, error;
    if (!McpPipeRequest(pipe_, json::Dump(request), reply, error)) throw std::runtime_error(error);
    try {
        return json::Parse(reply);
    } catch (...) {
        throw std::runtime_error("Harborfell SQL sent an answer that isn't JSON.");
    }
}

std::vector<mcp::Connection> McpPipeBackend::Connections() {
    Value request = Value::MakeObject();
    request["op"] = "connections";
    const Value reply = Ask(request);
    std::vector<mcp::Connection> list;
    for (const Value& c : reply.Get("connections").Items()) {
        mcp::Connection m;
        m.name = c.Get("name").AsString();
        m.engine = c.Get("engine").AsString();
        m.environment = c.Get("environment").AsString();
        m.access = mcp::Cap(static_cast<assistant::Access>(std::clamp<int64_t>(c.Get("access").AsInt(), 0, 3)));
        m.dialect = static_cast<Dialect>(std::clamp<int64_t>(c.Get("dialect").AsInt(), 0, 2));
        list.push_back(std::move(m));
    }
    return list;
}

mcp::Result McpPipeBackend::Call(const mcp::Connection& connection, const assistant::ToolCall& call) {
    Value request = Value::MakeObject();
    request["op"] = "call";
    request["connection"] = connection.name;
    request["tool"] = call.name;
    request["input"] = call.input;
    const Value reply = Ask(request);
    return {reply.Get("text").AsString(), reply.Get("error").AsBool()};
}

int RunMcpHelper() {
    // A GUI exe still inherits the agent's pipes as its standard handles; with none (started
    // from Explorer or a console by hand) there is nobody to talk to.
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) return 2;
    McpPipeBackend backend;
    std::string pending;
    char buffer[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(in, buffer, sizeof buffer, &got, nullptr) || got == 0) break;  // the agent closed stdin: done
        pending.append(buffer, got);
        if (pending.size() > kMaxMessage) return 3;  // no newline in 4 MB: not MCP
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find_first_not_of(" \t") == std::string::npos) continue;
            const std::string reply = mcp::Handle(line, &backend);
            if (!reply.empty() && !WriteAll(out, reply + "\n")) return 0;
        }
    }
    return 0;
}
// --- The assistant's tools for GitHub Copilot (issue #105) ------------------------------------

std::string NewChatToken() {
    std::random_device rd;  // rand_s on Windows: the system's cryptographic generator
    static const char* hex = "0123456789abcdef";
    std::string t;
    for (int i = 0; i < 4; ++i) {  // 4 x 32 bits: 128 bits, 32 hex digits
        const unsigned v = rd();
        for (int k = 0; k < 4; ++k) t += hex[(v >> (k * 8)) & 0xF], t += hex[(v >> (k * 8 + 4)) & 0xF];
    }
    return t;
}

struct ChatToolPipe::State {
    std::mutex m;
    std::condition_variable answered;
    std::deque<Call> waiting;  // arrived, not yet taken by the app
    std::map<uint64_t, std::pair<std::string, bool>> answers;
    uint64_t next = 1;
    bool stop = false;
    std::function<void()> notify;
};

ChatToolPipe::ChatToolPipe(std::function<void()> notify) : state_(std::make_shared<State>()) {
    state_->notify = std::move(notify);
    name_ = L"\\\\.\\pipe\\HarborfellSQL-chat-" + UserSid() + L"-" + Widen(NewChatToken().substr(0, 16));
    auto s = state_;
    const std::wstring name = name_;
    accept_ = std::thread([s, name] {
        const std::wstring sddl = L"D:P(A;;GA;;;" + UserSid() + L")";
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return;
        SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
        bool first = true;
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(s->m);
                if (s->stop) break;
            }
            HANDLE h = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                                        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                        PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, &sa);
            if (h == INVALID_HANDLE_VALUE) {
                if (first) break;  // the name is taken: someone else made it first, so never serve it
                Sleep(200);
                continue;
            }
            first = false;
            const bool connected = ConnectNamedPipe(h, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
            {
                std::lock_guard<std::mutex> lock(s->m);
                if (s->stop) {
                    CloseHandle(h);
                    break;
                }
            }
            if (!connected) {
                CloseHandle(h);
                continue;
            }
            // Each call on its own thread: several chats may wait on the user at once.
            std::thread([s, h] {
                Handle pipe{h};
                ULONG pid = 0;
                std::string request;
                if (!GetNamedPipeClientProcessId(h, &pid) || ProcessSid(pid) != UserSid() || !ReadMessage(h, request)) return;
                Value msg;
                try {
                    msg = json::Parse(request);
                } catch (...) {
                    WriteAll(h, json::Dump(Error("Not a request.")));
                    return;
                }
                Call call;
                call.token = msg.Get("token").AsString();
                call.tool = msg.Get("tool").AsString();
                call.input = msg.Get("input");
                if (!call.input.IsObject()) call.input = Value::MakeObject();
                std::function<void()> notify;
                {
                    std::lock_guard<std::mutex> lock(s->m);
                    if (s->stop) return;
                    call.id = s->next++;
                    s->waiting.push_back(call);
                    notify = s->notify;
                }
                if (notify) notify();
                std::pair<std::string, bool> answer;
                {
                    std::unique_lock<std::mutex> lock(s->m);
                    s->answered.wait(lock, [&] { return s->stop || s->answers.count(call.id); });
                    if (s->stop && !s->answers.count(call.id)) {
                        answer = {"Harborfell SQL is closing.", true};
                    } else {
                        answer = std::move(s->answers[call.id]);
                        s->answers.erase(call.id);
                    }
                }
                Value out = Value::MakeObject();
                out["text"] = answer.first;
                out["error"] = answer.second;
                WriteAll(h, json::Dump(out));
                FlushFileBuffers(h);
            }).detach();
        }
        LocalFree(sd);
    });
}

ChatToolPipe::~ChatToolPipe() {
    {
        std::lock_guard<std::mutex> lock(state_->m);
        state_->stop = true;
        state_->notify = nullptr;
    }
    state_->answered.notify_all();
    // ConnectNamedPipe blocks: a connection of our own wakes it.
    HANDLE h = CreateFileW(name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (accept_.joinable()) accept_.join();
}

void ChatToolPipe::Take(std::vector<Call>& calls) {
    std::lock_guard<std::mutex> lock(state_->m);
    while (!state_->waiting.empty()) {
        calls.push_back(std::move(state_->waiting.front()));
        state_->waiting.pop_front();
    }
}

void ChatToolPipe::Answer(uint64_t id, std::string text, bool error) {
    {
        std::lock_guard<std::mutex> lock(state_->m);
        state_->answers[id] = {std::move(text), error};
    }
    state_->answered.notify_all();
}

namespace {

class ChatPipeBackend : public copilot::ToolBackend {
public:
    ChatPipeBackend(std::wstring pipe, std::string token) : pipe_(std::move(pipe)), token_(std::move(token)) {}
    copilot::ToolResult Call(const std::string& name, const Value& input) override {
        Value request = Value::MakeObject();
        request["token"] = token_;
        request["tool"] = name;
        request["input"] = input;
        std::string reply, error;
        if (!McpPipeRequest(pipe_, json::Dump(request), reply, error))
            return {"Harborfell SQL can't be reached, so the tool didn't run: " + error, true};
        try {
            const Value r = json::Parse(reply);
            return {r.Get("text").AsString(), r.Get("error").AsBool()};
        } catch (...) {
            return {"Harborfell SQL sent an answer that isn't JSON.", true};
        }
    }

private:
    std::wstring pipe_;
    std::string token_;
};

}  // namespace

int RunChatToolsHelper(const std::wstring& pipe) {
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) return 2;
    // Only ever the app's chat pipe for this user: the helper is not a way to write to any pipe.
    if (pipe.rfind(L"\\\\.\\pipe\\HarborfellSQL-chat-" + UserSid() + L"-", 0) != 0) return 4;
    wchar_t token[128];
    const DWORD n = GetEnvironmentVariableW(copilot::kTokenVariable, token, 128);
    if (n == 0 || n >= 128) return 5;
    ChatPipeBackend backend(pipe, Narrow(token));
    std::string pending;
    char buffer[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(in, buffer, sizeof buffer, &got, nullptr) || got == 0) break;
        pending.append(buffer, got);
        if (pending.size() > kMaxMessage) return 3;
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find_first_not_of(" \t") == std::string::npos) continue;
            const std::string reply = copilot::HandleToolMessage(line, backend);
            if (!reply.empty() && !WriteAll(out, reply + "\n")) return 0;
        }
    }
    return 0;
}

}  // namespace sqc