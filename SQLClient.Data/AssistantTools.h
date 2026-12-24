#pragma once

// The assistant's tools (issue #14), run by the app on the session's metadata connection and
// returned to Claude as text. Claude never gets a connection, a credential or a way to write:
// it asks, this code decides what reaches the server.
//
// Two layers keep it read-only. The Core guard (assistant::CheckReadOnlyQuery) lets through
// only a single statement the lexer classifies as a query, so nothing else is ever sent. Then
// the engine's own read-only mode wraps the statement: START TRANSACTION READ ONLY on MySQL,
// SET TRANSACTION READ ONLY on Oracle, PRAGMA query_only on SQLite - so even a query that
// calls a function with side effects cannot write.

#include <string>

#include "Assistant.h"
#include "Engine.h"

namespace sqc {

struct ToolOutcome {
    std::string content;  // what goes back to Claude as the tool_result
    std::string summary;  // the one line the chat panel shows, e.g. "Looked at `misc.items` (12 columns)"
    bool error = false;
};

// Never throws for a database error - Claude gets the message and can correct itself; the
// caller handles a dead connection.
ToolOutcome RunAssistantTool(Connection& c, const assistant::ToolCall& call, assistant::Access access, Dialect dialect);

// Caps, also quoted in the tool descriptions and the engineering notes.
constexpr int kToolMaxRows = 50;
constexpr size_t kToolMaxChars = 16000;

}  // namespace sqc
