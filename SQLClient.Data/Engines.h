#pragma once

// The one place that knows which Connection class serves which engine.

#include <memory>

#include "Engine.h"

namespace sqc {

// Issue #56: what every connection this process opens is tagged with - "Harborfell SQL
// <pid>@<COMPUTER>" - so the Monitor pages can tell this app's sessions from everyone else's.
// MySQL gets it as a connection attribute (performance_schema.session_connect_attrs), Oracle
// as CLIENT_INFO (V$SESSION.CLIENT_INFO), with MODULE "Harborfell SQL" for any DBA tool to see.
std::string ThisAppTag();
// The tag as a SQL string literal, quotes doubled (a computer name has none, but it costs nothing).
std::string ThisAppTagLiteral();
constexpr const char* kAppModule = "Harborfell SQL";

// Opens a connection; throws DbError with the engine's message if it cannot.
std::unique_ptr<Connection> OpenConnection(const ConnectionProfile& profile);

struct TestResult {
    bool ok = false;
    std::wstring message;  // the error, or "Connected · MySQL 8.4.3 · 38 ms"
};
// Connects, asks the server's version, disconnects. Blocks: call it off the UI thread.
TestResult TestConnection(const ConnectionProfile& profile);

}  // namespace sqc
