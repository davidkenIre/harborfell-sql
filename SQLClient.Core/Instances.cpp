#include "Instances.h"

#include <cwctype>

namespace sqc {

namespace {

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::wstring Trim(const std::wstring& s) {
    const size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return {};
    return s.substr(a, s.find_last_not_of(L" \t\r\n") - a + 1);
}

std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

}  // namespace

std::wstring InstanceKey(EngineKind engine, const std::wstring& host, int port, const std::wstring& service,
                         const std::wstring& file) {
    std::wstring key = std::to_wstring(static_cast<int>(engine)) + L"|";
    if (engine == EngineKind::Sqlite) return key + Lower(Trim(file));
    const std::wstring h = Lower(Trim(host));
    key += h + L"|";
    if (!h.empty()) key += std::to_wstring(port);  // a TNS alias has no host, so no port
    if (engine == EngineKind::Oracle) key += L"|" + Lower(Trim(service));
    return key;
}

std::wstring InstanceKey(const InstanceProfile& i) { return InstanceKey(i.engine, i.host, i.port, i.service, i.file); }

std::wstring InstanceKey(const ConnectionProfile& c) { return InstanceKey(c.engine, c.host, c.port, c.service, c.file); }

std::wstring DefaultInstanceName(const InstanceProfile& i) {
    if (i.engine == EngineKind::Sqlite) return FileName(Trim(i.file)) + L" | SQLite";
    const std::wstring engine = EngineName(i.engine);
    std::wstring host = Trim(i.host);
    if (host.empty()) return Trim(i.service) + L" | " + engine;  // an Oracle TNS alias or descriptor
    // "dbserver.example.com" is "dbserver"; an address stays whole, and a SQL Server named instance
    // (host\SQLEXPRESS) keeps its instance part.
    const size_t backslash = host.find(L'\\');
    std::wstring server = host.substr(0, backslash), rest = backslash == std::wstring::npos ? L"" : host.substr(backslash);
    const bool address = server.find_first_not_of(L"0123456789.") == std::wstring::npos || server.find(L':') != std::wstring::npos;
    if (!address) server = server.substr(0, server.find(L'.'));
    std::wstring name = server + rest + L" | " + engine + L" | " + std::to_wstring(i.port);
    if (i.engine == EngineKind::Oracle && !Trim(i.service).empty()) name += L" | " + Trim(i.service);
    return name;
}

// What DefaultInstanceName made before issue #116, to know a name nobody typed.
static std::wstring OldDefaultInstanceName(const InstanceProfile& i) {
    if (i.engine == EngineKind::Sqlite) return FileName(i.file);
    if (i.engine == EngineKind::Oracle && !Trim(i.service).empty()) return Trim(i.service);
    std::wstring name = Trim(i.host);
    if (!name.empty() && i.port != DefaultPort(i.engine)) name += L":" + std::to_wstring(i.port);
    return name;
}

std::vector<size_t> RenameOldDefaultInstanceNames(std::vector<InstanceProfile>& instances) {
    std::vector<size_t> renamed;
    for (size_t n = 0; n < instances.size(); ++n) {
        InstanceProfile& i = instances[n];
        if (Trim(i.name) != OldDefaultInstanceName(i)) continue;
        const std::wstring name = UniqueInstanceName(DefaultInstanceName(i), instances, i.id);
        if (name == i.name) continue;
        i.name = name;
        renamed.push_back(n);
    }
    return renamed;
}

bool InstanceNameTaken(const std::wstring& name, const std::vector<InstanceProfile>& instances, const std::wstring& selfId) {
    const std::wstring wanted = Lower(Trim(name));
    for (const auto& other : instances)
        if (other.id != selfId && Lower(Trim(other.name)) == wanted) return true;
    return false;
}

std::wstring UniqueInstanceName(const std::wstring& name, const std::vector<InstanceProfile>& instances,
                                const std::wstring& selfId) {
    std::wstring candidate = Trim(name);
    for (int n = 2; InstanceNameTaken(candidate, instances, selfId); ++n) candidate = Trim(name) + L" (" + std::to_wstring(n) + L")";
    return candidate;
}

InstanceProfile InstanceFromConnection(const ConnectionProfile& c) {
    InstanceProfile i;
    i.engine = c.engine;
    // Only what the engine uses: a connection switched between engines in the old dialog
    // can still hold another engine's leftovers (a MySQL profile with an Oracle service).
    const bool sqlite = c.engine == EngineKind::Sqlite;
    i.host = sqlite ? std::wstring() : Trim(c.host);
    i.port = sqlite ? DefaultPort(EngineKind::MySql) : c.port;
    i.service = c.engine == EngineKind::Oracle ? Trim(c.service) : std::wstring();
    i.file = sqlite ? Trim(c.file) : std::wstring();
    i.gitFolder = c.gitFolder;
    i.name = DefaultInstanceName(i);
    return i;
}

void ApplyInstance(ConnectionProfile& c, const InstanceProfile& i) {
    c.instanceId = i.id;
    c.engine = i.engine;
    c.host = i.host;
    c.port = i.port;
    c.service = i.service;
    c.file = i.file;
    c.gitFolder = i.gitFolder;
    c.ssh = i.ssh;  // issue #94
}

InstanceAssignment AssignInstances(std::vector<ConnectionProfile>& connections, std::vector<InstanceProfile>& instances,
                                   const std::function<std::wstring()>& newId) {
    InstanceAssignment out;
    auto markInstance = [&out](size_t i) {
        for (size_t x : out.changedInstances)
            if (x == i) return;
        out.changedInstances.push_back(i);
    };
    for (size_t c = 0; c < connections.size(); ++c) {
        ConnectionProfile& conn = connections[c];
        bool named = false;
        for (const auto& inst : instances) named = named || (!conn.instanceId.empty() && inst.id == conn.instanceId);
        if (named) continue;

        const std::wstring key = InstanceKey(conn);
        size_t found = instances.size();
        for (size_t i = 0; i < instances.size(); ++i)
            if (InstanceKey(instances[i]) == key) {
                found = i;
                break;
            }
        if (found == instances.size()) {
            InstanceProfile made = InstanceFromConnection(conn);
            made.id = newId();
            made.name = UniqueInstanceName(made.name, instances, made.id);
            instances.push_back(std::move(made));
            markInstance(found);
        } else if (instances[found].gitFolder.empty() && !conn.gitFolder.empty()) {
            instances[found].gitFolder = conn.gitFolder;
            markInstance(found);
        }
        conn.instanceId = instances[found].id;
        out.changedConnections.push_back(c);
    }
    return out;
}

}  // namespace sqc
