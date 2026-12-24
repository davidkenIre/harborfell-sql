#pragma once

// The MCP server (issue #98): other AI agents - Claude Code and the like - reading the
// connections the user has switched on for them, with the in-app assistant's read-only tools
// and under its rules.
//
// How it is put together, and why:
//
//   agent --stdio--> SQLClient.UI.exe --mcp --named pipe--> Harborfell SQL (running) --> database
//
// - stdio, because that is how an agent starts a local MCP server: it runs a command and talks
//   over its stdin and stdout. Nothing listens on a network port, so nothing on the network -
//   or in a browser page - can reach it.
// - A helper, not the app itself: an agent starts its MCP server as a child process, and the
//   app is a window the user already has open. The helper only relays: every decision is made
//   in the app, which holds the connections and the user's settings.
// - A named pipe only the user's own account can open, local clients only (McpHost.h has the
//   details). The app answers only for connections switched on for agents, refusing any other.
// - The helper is the app's own exe started with "--mcp", not a second program: the installer
//   stays one file, and the command an agent is given is the installed exe's path.
//
// The rules are the assistant's (issue #14): the same Core read-only guard and the engine's own
// read-only transaction, at most Schema and data access, never more than the connection's own
// assistant access, and no tool that changes anything - this first version is read-only on
// every connection, Production or not. The tool definitions are ToolDefinitions' own, each
// given a "connection" argument.
//
// This file is the protocol: JSON-RPC 2.0, one message per line, MCP's initialize, tools/list
// and tools/call. It is pure, so the helper (when the app is not running) and the app (when it
// is) answer through the same code, and the tests check it without either.

#include <string>
#include <vector>

#include "Assistant.h"
#include "Json.h"
#include "Sql.h"

namespace sqc::mcp {

constexpr const char* kProtocolVersion = "2025-06-18";
constexpr const char* kServerName = "harborfell-sql";

struct Connection {
    std::string name;
    std::string engine;       // "MySQL", "SQLite", "Oracle"
    std::string environment;  // "", "Development", "Test", "Production"
    assistant::Access access = assistant::Access::SchemaOnly;  // already capped (Cap)
    Dialect dialect = Dialect::MySql;
};

struct Result {
    std::string text;
    bool error = false;
};

// What the protocol needs from the app. Calls arrive one at a time.
class Backend {
public:
    virtual ~Backend() = default;
    virtual std::vector<Connection> Connections() = 0;  // the switched-on ones
    // A tool on one of them; the input already checked against the tool and the access.
    virtual Result Call(const Connection& connection, const assistant::ToolCall& call) = 0;
};

// The access an agent gets: the connection's own assistant access, but never above Schema and
// data - an agent never changes a database through this server.
assistant::Access Cap(assistant::Access access);

// The tools/list result's "tools": list_connections, then the assistant's read-only tools with
// a required "connection" argument.
json::Value Tools();

// One message in; the reply to write back, or "" for a notification (which gets none).
// backend null: the app is not running - the protocol still answers, and every tool call says
// so. A line that is not JSON gets JSON-RPC's parse error.
std::string Handle(const std::string& line, Backend* backend);

}  // namespace sqc::mcp
