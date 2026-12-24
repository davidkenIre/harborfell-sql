#include "Engines.h"
#include "SshTunnel.h"

#include <chrono>

#include <windows.h>

#include "MySqlConnection.h"
#include "OracleConnection.h"
#include "SqliteConnection.h"
#include "SqlServerConnection.h"
#include "Text.h"
#include "TnsNames.h"

namespace sqc {

std::string ThisAppTag() {
    static const std::string tag = [] {
        wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
        if (!GetComputerNameW(name, &size)) name[0] = 0;
        return std::string(kAppModule) + " " + std::to_string(GetCurrentProcessId()) + "@" + Narrow(name);
    }();
    return tag;
}

std::string ThisAppTagLiteral() {
    std::string out = "'";
    for (char c : ThisAppTag()) out += c == '\'' ? std::string("''") : std::string(1, c);
    return out + "'";
}

std::unique_ptr<Connection> OpenConnection(const ConnectionProfile& profile) {
    // Issue #94: through SSH, the engine connects to the tunnel's local end instead, and the
    // connection keeps the tunnel open for as long as it lives. Every engine connection the
    // app makes comes through here, so none can go round it.
    if (profile.ssh.On() && profile.engine != EngineKind::Sqlite) {
        ConnectionProfile via = profile;
        // Issue #140: an Oracle alias goes through the tunnel as the host, port and service its
        // tnsnames.ora entry names (the first address; failover can't follow a single forward).
        if (via.host.empty() && via.engine == EngineKind::Oracle && !via.service.empty()) {
            const TnsNames tns = LoadTnsNames();
            if (const tns::Entry* e = tns::Find(tns.entries, via.service); e && !e->host.empty() && !e->service.empty()) {
                via.host = e->host;
                via.port = e->port;
                via.service = e->service;
            } else if (via.service.find(L'(') == std::wstring::npos) {
                throw SshError("An SSH tunnel needs the database's host and port. The TNS alias " + Narrow(via.service) +
                               (tns.file.empty() ? " can't be looked up: no tnsnames.ora was found."
                                : e ? " names no host and service in " + Narrow(tns.file) + "."
                                    : " isn't in " + Narrow(tns.file) + "."));
            }
        }
        if (via.host.empty())
            throw SshError("An SSH tunnel needs the database's host and port, as the SSH server sees them. A full connect "
                           "descriptor can't go through one: enter the host, port and service instead.");
        int local = 0;
        auto tunnel = OpenSshTunnel(profile.ssh, via.host, via.port, local);
        via.host = L"127.0.0.1";
        via.port = local;
        via.ssh = {};
        auto c = OpenConnection(via);
        c->keepAlive = std::move(tunnel);
        return c;
    }
    if (profile.engine == EngineKind::Sqlite) return std::make_unique<SqliteConnection>(profile);
    if (profile.engine == EngineKind::Oracle) return std::make_unique<OracleConnection>(profile);
    if (profile.engine == EngineKind::SqlServer) return std::make_unique<SqlServerConnection>(profile);  // issue #115
    return std::make_unique<MySqlConnection>(profile);
}

TestResult TestConnection(const ConnectionProfile& profile) {
    TestResult r;
    const auto start = std::chrono::steady_clock::now();
    try {
        auto c = OpenConnection(profile);
        const std::string version = c->ServerVersion();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        r.ok = true;
        r.message = L"Connected \u00B7 " + Widen(version) + L" \u00B7 " + std::to_wstring(ms.count()) + L" ms";
    } catch (const SshError& e) {
        r.message = Widen(e.what());  // the SSH leg: says so itself
    } catch (const std::exception& e) {
        // Issue #94: through a tunnel, say the SSH leg worked, so it is clear which one didn't.
        r.message = (profile.ssh.On() && profile.engine != EngineKind::Sqlite ? L"SSH tunnel open; the database said: " : L"") +
                    Widen(e.what());
    }
    return r;
}

}  // namespace sqc
