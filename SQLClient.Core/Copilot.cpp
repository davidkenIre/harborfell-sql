#include "Copilot.h"

#include <algorithm>

#include "Text.h"

namespace sqc::copilot {

namespace {

using json::Value;

Value Rpc() {
    Value v = Value::MakeObject();
    v["jsonrpc"] = "2.0";
    return v;
}

Value Request(int id, const char* method, Value params) {
    Value v = Rpc();
    v["id"] = id;
    v["method"] = method;
    v["params"] = std::move(params);
    return v;
}

Value ReplyTo(const Value& id, Value result) {
    Value v = Rpc();
    v["id"] = id;
    v["result"] = std::move(result);
    return v;
}

Value FailureTo(const Value& id, int code, const std::string& message) {
    Value v = Rpc();
    v["id"] = id;
    Value e = Value::MakeObject();
    e["code"] = code;
    e["message"] = message;
    v["error"] = std::move(e);
    return v;
}

Value TextBlock(const std::string& text) {
    Value b = Value::MakeObject();
    b["type"] = "text";
    b["text"] = text;
    return b;
}

// Every tool the assistant has: the two sets that differ (run_statement, or the change-request
// tools of issue #71, never both), merged by name.
std::vector<Value> AllDefinitions() {
    std::vector<Value> out;
    std::set<std::string> seen;
    for (const bool scripts : {false, true}) {
        // Held in a local: a range-for over a temporary's Items() would dangle (C++20 doesn't
        // extend the temporary's life to the loop), which left the list empty in the first test.
        const Value defs = assistant::ToolDefinitions(assistant::Access::Full, true, assistant::Mode::Auto, scripts);
        for (const Value& d : defs.Items())
            if (seen.insert(d.Get("name").AsString()).second) out.push_back(d);
    }
    return out;
}

bool StartsWith(const std::string& s, const std::string& prefix) { return s.compare(0, prefix.size(), prefix) == 0; }

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

Value ChatTools() {
    Value tools = Value::MakeArray();
    for (const Value& d : AllDefinitions()) {
        Value t = Value::MakeObject();
        t["name"] = d.Get("name");
        t["description"] = d.Get("description");
        t["inputSchema"] = d.Get("input_schema");
        tools.Push(std::move(t));
    }
    return tools;
}

std::vector<std::string> ToolNames() {
    std::vector<std::string> names;
    for (const Value& d : AllDefinitions()) names.push_back(d.Get("name").AsString());
    return names;
}

bool Offered(const std::string& name, const assistant::Context& c, std::string& why) {
    if (!c.connected) {
        why = "Not connected to a database, so no tool is available. Answer from general knowledge.";
        return false;
    }
    const Value offered = assistant::ToolDefinitions(c.access, c.git, c.mode, c.scripts);
    for (const Value& d : offered.Items())
        if (d.Get("name").AsString() == name) return true;
    // Why, in the words the system prompt uses, so the model can tell the user.
    const assistant::ToolGroup g = assistant::GroupOf(name);
    if (c.access == assistant::Access::Off)
        why = "The user has switched the assistant off for this connection.";
    else if (g == assistant::ToolGroup::GitRead || g == assistant::ToolGroup::GitWrite)
        why = "This connection's instance has no git folder, so the git tools aren't available.";
    else if (g == assistant::ToolGroup::DatabaseWrite || g == assistant::ToolGroup::ChangeScripts)
        why = c.access != assistant::Access::Full ? "This connection doesn't allow the assistant to change the database."
              : c.mode == assistant::Mode::ReadOnly
                  ? "The chat is in Read only mode, so nothing can be changed. The user can switch modes in the panel."
                  : c.scripts ? "Changes to this connection go through change-request scripts: use write_step and run_step."
                              : "Change-request scripts are only for an Oracle or SQL Server connection with a git folder; "
                                "use run_statement.";
    else if (name == "run_read_only_query")
        why = "This connection lets the assistant read the schema only, not row data.";
    else
        why = "There is no tool called " + name + ".";
    return false;
}

std::vector<std::wstring> Arguments() {
    std::vector<std::wstring> a = {L"--acp", L"--disable-builtin-mcps", L"--no-custom-instructions", L"--no-auto-update",
                                   L"--available-tools"};
    for (const auto& n : ToolNames()) a.push_back(Widen(std::string(kToolServer) + "-" + n));
    return a;
}

std::string Initialize(int id, const std::string& appVersion) {
    Value fs = Value::MakeObject();
    fs["readTextFile"] = false;  // the agent reads no files through the app
    fs["writeTextFile"] = false;
    Value copilot = Value::MakeObject();
    // A person types the questions (help acp: clients that aren't first-party are treated as
    // automation unless they say otherwise).
    copilot["interactive"] = true;
    Value meta = Value::MakeObject();
    meta["github.com/copilot"] = std::move(copilot);
    Value caps = Value::MakeObject();
    caps["fs"] = std::move(fs);
    caps["terminal"] = false;
    caps["_meta"] = std::move(meta);
    Value info = Value::MakeObject();
    info["name"] = "harborfell-sql";
    info["title"] = "Harborfell SQL";
    info["version"] = appVersion;
    Value p = Value::MakeObject();
    p["protocolVersion"] = kProtocolVersion;
    p["clientCapabilities"] = std::move(caps);
    p["clientInfo"] = std::move(info);
    return json::Dump(Request(id, "initialize", std::move(p)));
}

std::string NewSession(int id, const std::wstring& folder, const std::wstring& helper, const std::wstring& pipe,
                       const std::string& token) {
    Value server = Value::MakeObject();
    server["name"] = kToolServer;
    server["command"] = Narrow(helper);
    Value args = Value::MakeArray();
    args.Push("--chat-tools");
    args.Push(Narrow(pipe));
    server["args"] = std::move(args);
    // The token in the environment rather than on the command line, which any process of the
    // user's can read from the process list.
    Value env = Value::MakeArray();
    Value var = Value::MakeObject();
    var["name"] = Narrow(kTokenVariable);
    var["value"] = token;
    env.Push(std::move(var));
    server["env"] = std::move(env);
    Value servers = Value::MakeArray();
    servers.Push(std::move(server));
    Value p = Value::MakeObject();
    p["cwd"] = Narrow(folder);
    p["mcpServers"] = std::move(servers);
    return json::Dump(Request(id, "session/new", std::move(p)));
}

std::string Prompt(int id, const std::string& session, const std::string& text) {
    Value prompt = Value::MakeArray();
    prompt.Push(TextBlock(text));
    Value p = Value::MakeObject();
    p["sessionId"] = session;
    p["prompt"] = std::move(prompt);
    return json::Dump(Request(id, "session/prompt", std::move(p)));
}

std::string Cancel(const std::string& session) {
    Value v = Rpc();
    v["method"] = "session/cancel";
    Value p = Value::MakeObject();
    p["sessionId"] = session;
    v["params"] = std::move(p);
    return json::Dump(v);
}

std::string PermissionReply(const Value& id, const std::string& optionId) {
    Value outcome = Value::MakeObject();
    if (optionId.empty()) {
        outcome["outcome"] = "cancelled";
    } else {
        outcome["outcome"] = "selected";
        outcome["optionId"] = optionId;
    }
    Value r = Value::MakeObject();
    r["outcome"] = std::move(outcome);
    return json::Dump(ReplyTo(id, std::move(r)));
}

std::string ErrorReply(const Value& id, int code, const std::string& message) { return json::Dump(FailureTo(id, code, message)); }

Incoming Parse(const std::string& line) {
    Incoming in;
    Value msg;
    try {
        msg = json::Parse(line);
    } catch (...) {
        return in;
    }
    if (!msg.IsObject()) return in;
    const Value* id = msg.Find("id");
    in.method = msg.Get("method").AsString();
    const Value& params = msg.Get("params");
    in.session = params.Get("sessionId").AsString();
    if (in.method.empty()) {
        if (!id) return in;
        in.kind = Incoming::Kind::Response;
        in.id = *id;
        in.result = msg.Get("result");
        in.error = msg.Get("error");
        return in;
    }
    if (id) in.id = *id;
    if (in.method == "session/update") {
        in.kind = Incoming::Kind::Update;
        const Value& u = params.Get("update");
        in.update = u.Get("sessionUpdate").AsString();
        const Value& content = u.Get("content");
        if (content.Get("type").AsString() == "text") in.text = content.Get("text").AsString();
        in.toolCallId = u.Get("toolCallId").AsString();
        in.title = u.Get("title").AsString();
        in.status = u.Get("status").AsString();
        return in;
    }
    if (in.method == "session/request_permission" && id) {
        in.kind = Incoming::Kind::Permission;
        const Value& call = params.Get("toolCall");
        in.toolCallId = call.Get("toolCallId").AsString();
        in.title = call.Get("title").AsString();
        in.options = params.Get("options");
        return in;
    }
    in.kind = id ? Incoming::Kind::Request : Incoming::Kind::Notification;
    return in;
}

bool IsOurToolCall(const Incoming& u) {
    const std::string prefix = std::string(kToolServer) + "-";
    if (!StartsWith(u.title, prefix)) return false;
    const std::string name = u.title.substr(prefix.size());
    const auto names = ToolNames();
    return std::find(names.begin(), names.end(), name) != names.end();
}

std::string PermissionOption(const Incoming& r, const std::set<std::string>& ours) {
    // The request's title is the bare tool name ("list_objects"), so the call's own tool_call
    // update, which carries the server's prefix, is what says whose it is. Both must agree:
    // one of our calls, for one of our tool names.
    const auto names = ToolNames();
    const std::string prefix = std::string(kToolServer) + "-";
    const std::string bare = StartsWith(r.title, prefix) ? r.title.substr(prefix.size()) : r.title;
    const bool allow = ours.count(r.toolCallId) && std::find(names.begin(), names.end(), bare) != names.end();
    std::string fallback;
    for (const Value& o : r.options.Items()) {
        const std::string kind = o.Get("kind").AsString();
        if (allow && kind == "allow_once") return o.Get("optionId").AsString();
        if (!allow && kind == "reject_once") return o.Get("optionId").AsString();
        if (!allow && fallback.empty() && StartsWith(kind, "reject")) fallback = o.Get("optionId").AsString();
    }
    return fallback;  // never "allow always": each call is the app's to decide, every time
}

std::wstring DescribeError(const Value& error, bool& signIn) {
    const std::string message = error.Get("message").AsString();
    const std::string data = error.Get("data").IsString() ? error.Get("data").AsString() : json::Dump(error.Get("data"));
    const std::string all = Lower(message + " " + data);
    signIn = all.find("auth") != std::string::npos || all.find("sign in") != std::string::npos ||
             all.find("login") != std::string::npos || all.find("log in") != std::string::npos;
    if (signIn)
        return L"GitHub Copilot isn't signed in. Sign in with your GitHub account (Settings \u2192 Assistant), then ask again.";
    if (all.find("subscription") != std::string::npos || all.find("not enabled") != std::string::npos ||
        all.find("entitle") != std::string::npos)
        return L"This GitHub account can't use Copilot: " + Widen(message) +
               L" Check its Copilot plan at github.com/settings/copilot.";
    if (all.find("rate limit") != std::string::npos || all.find("quota") != std::string::npos)
        return L"Copilot's limit for this account is reached: " + Widen(message);
    return L"Copilot answered with an error: " + Widen(message.empty() ? std::string("no message") : message);
}

std::string PromptText(const std::string& context, const std::string& lastContext, const std::string& question) {
    if (context == lastContext) return question;
    return "<harborfell-sql-context>\n" + context +
           "\n</harborfell-sql-context>\n(The app sends this context when it changes; it replaces any earlier one. It is "
           "not from the user.)\n\n" +
           question;
}

std::string HandleToolMessage(const std::string& line, ToolBackend& backend) {
    Value msg;
    try {
        msg = json::Parse(line);
    } catch (...) {
        return json::Dump(FailureTo(Value(), -32700, "Parse error"));
    }
    if (!msg.IsObject()) return json::Dump(FailureTo(Value(), -32600, "Invalid request"));
    const Value* idp = msg.Find("id");
    if (!idp) return {};
    const Value id = *idp;
    const std::string method = msg.Get("method").AsString();
    if (method == "initialize") {
        Value r = Value::MakeObject();
        const std::string asked = msg.Get("params").Get("protocolVersion").AsString();
        r["protocolVersion"] = asked == "2025-06-18" || asked == "2025-03-26" || asked == "2024-11-05" ? asked : "2025-06-18";
        Value caps = Value::MakeObject();
        caps["tools"] = Value::MakeObject();
        r["capabilities"] = std::move(caps);
        Value info = Value::MakeObject();
        info["name"] = kToolServer;
        info["title"] = "Harborfell SQL";
        info["version"] = "1";
        r["serverInfo"] = std::move(info);
        return json::Dump(ReplyTo(id, std::move(r)));
    }
    if (method == "ping") return json::Dump(ReplyTo(id, Value::MakeObject()));
    if (method == "tools/list") {
        Value r = Value::MakeObject();
        r["tools"] = ChatTools();
        return json::Dump(ReplyTo(id, std::move(r)));
    }
    if (method != "tools/call") return json::Dump(FailureTo(id, -32601, "Method not found: " + method));
    const Value& params = msg.Get("params");
    Value input = params.Get("arguments");
    if (!input.IsObject()) input = Value::MakeObject();
    const ToolResult t = backend.Call(params.Get("name").AsString(), input);
    Value content = Value::MakeArray();
    content.Push(TextBlock(t.text));
    Value r = Value::MakeObject();
    r["content"] = std::move(content);
    r["isError"] = t.error;
    return json::Dump(ReplyTo(id, std::move(r)));
}

}  // namespace sqc::copilot
