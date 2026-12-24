#include "Mcp.h"

#include <algorithm>

namespace sqc::mcp {

namespace {

using json::Value;

Value Reply(const Value& id, Value result) {
    Value r = Value::MakeObject();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["result"] = std::move(result);
    return r;
}

Value Failure(const Value& id, int code, const std::string& message) {
    Value r = Value::MakeObject();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    Value e = Value::MakeObject();
    e["code"] = static_cast<double>(code);
    e["message"] = message;
    r["error"] = std::move(e);
    return r;
}

// A tools/call result: the text as one content block. A tool's own failure is a result with
// isError, not a JSON-RPC error, so the agent sees why and can try again.
Value ToolText(const std::string& text, bool error) {
    Value block = Value::MakeObject();
    block["type"] = "text";
    block["text"] = text;
    Value content = Value::MakeArray();
    content.Push(std::move(block));
    Value r = Value::MakeObject();
    r["content"] = std::move(content);
    r["isError"] = error;
    return r;
}

const char* AccessWords(assistant::Access a) {
    switch (a) {
        case assistant::Access::SchemaOnly: return "schema only (no table data)";
        case assistant::Access::SchemaAndData: return "schema and data, read only";
        default: return "off";
    }
}

std::string ListConnections(const std::vector<Connection>& list) {
    if (list.empty())
        return "No connection is switched on for AI agents. In Harborfell SQL, open Connections, pick a connection and turn on "
               "\"Other AI agents (MCP)\".";
    std::string s = "Connections switched on for AI agents (pass the name as \"connection\"):\n";
    for (const auto& c : list) {
        s += "- " + c.name + ": " + c.engine;
        if (!c.environment.empty()) s += ", " + c.environment;
        s += "; " + std::string(AccessWords(c.access)) + "\n";
    }
    s += "Every tool here only reads. Nothing can change a database through this server.";
    return s;
}

}  // namespace

assistant::Access Cap(assistant::Access a) { return std::min(a, assistant::Access::SchemaAndData); }

Value Tools() {
    Value out = Value::MakeArray();
    {
        Value schema = Value::MakeObject();
        schema["type"] = "object";
        schema["properties"] = Value::MakeObject();
        schema["additionalProperties"] = false;
        Value tool = Value::MakeObject();
        tool["name"] = "list_connections";
        tool["description"] =
            "The Harborfell SQL connections the user has switched on for AI agents: name, engine, environment and what may be "
            "read. Call this first: every other tool takes one of these names as \"connection\".";
        tool["inputSchema"] = std::move(schema);
        out.Push(std::move(tool));
    }
    // The assistant's own read-only tool set at the most an agent can have.
    const Value defs = assistant::ToolDefinitions(assistant::Access::SchemaAndData);
    for (const Value& d : defs.Items()) {
        Value schema = d.Get("input_schema");
        Value conn = Value::MakeObject();
        conn["type"] = "string";
        conn["description"] = "The connection's name, from list_connections.";
        Value props = Value::MakeObject();
        props["connection"] = std::move(conn);
        const Value& old = schema.Get("properties");
        for (size_t i = 0; i < old.Size(); ++i) props[old.Keys()[i]] = old.ValueAt(i);
        schema["properties"] = std::move(props);
        Value required = Value::MakeArray();
        required.Push("connection");
        for (const Value& r : schema.Get("required").Items()) required.Push(r);
        schema["required"] = std::move(required);
        Value tool = Value::MakeObject();
        tool["name"] = d.Get("name");
        tool["description"] = d.Get("description");
        tool["inputSchema"] = std::move(schema);
        Value hints = Value::MakeObject();  // MCP tool annotations: it changes nothing
        hints["readOnlyHint"] = true;
        hints["openWorldHint"] = false;
        tool["annotations"] = std::move(hints);
        out.Push(std::move(tool));
    }
    return out;
}

std::string Handle(const std::string& line, Backend* backend) {
    Value msg;
    try {
        msg = json::Parse(line);
    } catch (...) {
        return json::Dump(Failure(Value(), -32700, "Parse error"));
    }
    if (!msg.IsObject()) return json::Dump(Failure(Value(), -32600, "Invalid request"));
    const Value* idp = msg.Find("id");
    const std::string method = msg.Get("method").AsString();
    if (!idp) return {};  // a notification (notifications/initialized, cancelled...): nothing to say
    const Value id = *idp;
    if (method == "initialize") {
        Value result = Value::MakeObject();
        // The client's version when it is one we speak; ours otherwise (the client decides).
        const std::string asked = msg.Get("params").Get("protocolVersion").AsString();
        result["protocolVersion"] = asked == "2025-06-18" || asked == "2025-03-26" || asked == "2024-11-05" ? asked : kProtocolVersion;
        Value caps = Value::MakeObject();
        caps["tools"] = Value::MakeObject();
        result["capabilities"] = std::move(caps);
        Value info = Value::MakeObject();
        info["name"] = kServerName;
        info["title"] = "Harborfell SQL";
        info["version"] = "1";
        result["serverInfo"] = std::move(info);
        result["instructions"] =
            "Reads the databases the user has switched on for AI agents in Harborfell SQL. Start with list_connections. All "
            "tools are read only; at most 50 rows come back from a query.";
        return json::Dump(Reply(id, std::move(result)));
    }
    if (method == "ping") return json::Dump(Reply(id, Value::MakeObject()));
    if (method == "tools/list") {
        Value result = Value::MakeObject();
        result["tools"] = Tools();
        return json::Dump(Reply(id, std::move(result)));
    }
    if (method != "tools/call") return json::Dump(Failure(id, -32601, "Method not found: " + method));

    const Value& params = msg.Get("params");
    assistant::ToolCall call;
    call.id = "mcp";
    call.name = params.Get("name").AsString();
    call.input = params.Get("arguments");
    if (!call.input.IsObject()) call.input = Value::MakeObject();
    if (!backend)
        return json::Dump(Reply(id, ToolText("Harborfell SQL isn't running. Ask the user to start it (the connections and their "
                                             "settings are there), then try again.",
                                             true)));
    // The backend throws, with words for the agent, when the app can't be reached.
    std::vector<Connection> list;
    try {
        list = backend->Connections();
    } catch (const std::exception& e) {
        return json::Dump(Reply(id, ToolText(e.what(), true)));
    }
    if (call.name == "list_connections") return json::Dump(Reply(id, ToolText(ListConnections(list), false)));
    const std::string name = call.input.Get("connection").AsString();
    const Connection* target = nullptr;
    for (const auto& c : list)
        if (c.name == name) target = &c;
    if (!target)
        return json::Dump(Reply(id, ToolText(name.empty() ? "Say which connection: pass \"connection\", a name from list_connections."
                                                         : "No connection named \"" + name +
                                                               "\" is switched on for AI agents. list_connections names the ones that are.",
                                             true)));
    call.input.Erase("connection");
    // The assistant's own check, at this connection's capped access: an unknown tool, a tool
    // this access does not allow, a missing or extra argument - refused before the app runs it.
    std::string why;
    if (call.name == "list_connections" ||
        !assistant::ValidateToolInput(call, target->access, why) ||
        assistant::GroupOf(call.name) != assistant::ToolGroup::Database)
        return json::Dump(Reply(id, ToolText(why.empty() ? "That tool isn't available here." : why, true)));
    try {
        const Result r = backend->Call(*target, call);
        return json::Dump(Reply(id, ToolText(r.text, r.error)));
    } catch (const std::exception& e) {
        return json::Dump(Reply(id, ToolText(e.what(), true)));
    }
}

}  // namespace sqc::mcp
