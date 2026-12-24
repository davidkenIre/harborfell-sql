#include "ProfileStore.h"

#include <windows.h>
#include <dpapi.h>
#include <objbase.h>

#include <algorithm>

#include "Instances.h"

namespace sqc {

namespace {

std::wstring ReadString(HKEY key, const wchar_t* name) {
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) return {};
    value.resize(wcslen(value.c_str()));
    return value;
}

DWORD ReadDword(HKEY key, const wchar_t* name, DWORD fallback) {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value : fallback;
}

void WriteString(HKEY key, const wchar_t* name, const std::wstring& value) {
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                   static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

void WriteDword(HKEY key, const wchar_t* name, DWORD value) {
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

std::wstring Decrypt(HKEY key, const wchar_t* value = L"Password") {
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, value, RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS || !size)
        return {};
    std::vector<BYTE> blob(size);
    if (RegGetValueW(key, nullptr, value, RRF_RT_REG_BINARY, nullptr, blob.data(), &size) != ERROR_SUCCESS) return {};
    DATA_BLOB in{size, blob.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::wstring password(reinterpret_cast<const wchar_t*>(out.pbData), out.cbData / sizeof(wchar_t));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return password;
}

void Encrypt(HKEY key, const std::wstring& password, const wchar_t* value = L"Password") {
    DATA_BLOB in{static_cast<DWORD>(password.size() * sizeof(wchar_t)),
                 reinterpret_cast<BYTE*>(const_cast<wchar_t*>(password.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"Harborfell SQL connection", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return;
    RegSetValueExW(key, value, 0, REG_BINARY, out.pbData, out.cbData);
    LocalFree(out.pbData);
}

// Issue #94: the instance's SSH tunnel. Values only while it has one, so an instance without
// SSH keeps the key it had before.
void ReadSsh(HKEY key, SshSettings& s) {
    s.host = ReadString(key, L"SshHost");
    if (!s.On()) return;
    s.port = static_cast<int>(ReadDword(key, L"SshPort", 22));
    s.user = ReadString(key, L"SshUser");
    s.auth = static_cast<SshAuth>(std::min<DWORD>(2, ReadDword(key, L"SshAuth", 0)));
    s.keyFile = ReadString(key, L"SshKeyFile");
    s.secret = Decrypt(key, L"SshSecret");
}

void WriteSsh(HKEY key, const SshSettings& s) {
    if (!s.On()) {
        for (const wchar_t* v : {L"SshHost", L"SshPort", L"SshUser", L"SshAuth", L"SshKeyFile", L"SshSecret"}) RegDeleteValueW(key, v);
        return;
    }
    WriteString(key, L"SshHost", s.host);
    WriteDword(key, L"SshPort", static_cast<DWORD>(s.port));
    WriteString(key, L"SshUser", s.user);
    WriteDword(key, L"SshAuth", static_cast<DWORD>(s.auth));
    WriteString(key, L"SshKeyFile", s.keyFile);
    // Only what this way of signing in uses: a password for Password, the key's passphrase
    // for Key, nothing for the agent.
    if (s.auth != SshAuth::Agent && !s.secret.empty())
        Encrypt(key, s.secret, L"SshSecret");
    else
        RegDeleteValueW(key, L"SshSecret");
}

// The assistant access level (issue #15): absent until chosen, so an untouched profile keeps
// following its environment's default.
int ReadAccess(HKEY key) {
    const DWORD v = ReadDword(key, L"Assistant", 0xFFFFFFFF);
    return v <= 3 ? static_cast<int>(v) : -1;  // 3: Full access (issue #69)
}

void WriteAccess(HKEY key, int access) {
    if (access >= 0 && access <= 3)
        WriteDword(key, L"Assistant", static_cast<DWORD>(access));
    else
        RegDeleteValueW(key, L"Assistant");
}

std::wstring NewId() {
    GUID g{};
    CoCreateGuid(&g);
    wchar_t buf[64];
    StringFromGUID2(g, buf, 64);
    return buf;
}

}  // namespace

ProfileStore::ProfileStore(std::wstring rootPath)
    : connectionsPath_(rootPath + L"\\Connections"), instancesPath_(rootPath + L"\\Instances") {}

namespace {

// Where the instance is and its git folder, on a connection's key: the copy a version from
// before instances reads (see the header).
void WriteInstanceCopy(HKEY key, const ConnectionProfile& p) {
    WriteString(key, L"Instance", p.instanceId);
    WriteDword(key, L"Engine", static_cast<DWORD>(p.engine));
    WriteString(key, L"Host", p.host);
    WriteDword(key, L"Port", static_cast<DWORD>(p.port));
    WriteString(key, L"Service", p.service);
    WriteString(key, L"File", p.file);
    WriteString(key, L"GitFolder", p.gitFolder);
}

}  // namespace

std::vector<InstanceProfile> ProfileStore::LoadInstances() const {
    std::vector<InstanceProfile> out;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, instancesPath_.c_str(), 0, KEY_READ, &root) != ERROR_SUCCESS) return out;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        InstanceProfile p;
        p.id = name;
        p.name = ReadString(key, L"Name");
        const DWORD engine = ReadDword(key, L"Engine", 0);
        p.engine = engine <= 3 ? static_cast<EngineKind>(engine) : EngineKind::MySql;  // 3: SQL Server (issue #116 found it read as MySQL)
        p.host = ReadString(key, L"Host");
        p.port = static_cast<int>(ReadDword(key, L"Port", static_cast<DWORD>(DefaultPort(p.engine))));
        p.service = ReadString(key, L"Service");
        p.file = ReadString(key, L"File");
        p.gitFolder = ReadString(key, L"GitFolder");
        ReadSsh(key, p.ssh);
        RegCloseKey(key);
        if (p.name.empty()) p.name = DefaultInstanceName(p);
        out.push_back(std::move(p));
    }
    RegCloseKey(root);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}

void ProfileStore::SaveInstance(InstanceProfile& p) {
    if (p.id.empty()) p.id = NewId();
    // Unnamed: the automatic name, made unique among the others (issue #116).
    if (p.name.empty()) p.name = UniqueInstanceName(DefaultInstanceName(p), LoadInstances(), p.id);
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, (instancesPath_ + L"\\" + p.id).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
        return;
    WriteString(key, L"Name", p.name);
    WriteDword(key, L"Engine", static_cast<DWORD>(p.engine));
    WriteString(key, L"Host", p.host);
    WriteDword(key, L"Port", static_cast<DWORD>(p.port));
    WriteString(key, L"Service", p.service);
    WriteString(key, L"File", p.file);
    WriteString(key, L"GitFolder", p.gitFolder);
    WriteSsh(key, p.ssh);
    RegCloseKey(key);

    // Keep the connections' copies in step (see the header).
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, connectionsPath_.c_str(), 0, KEY_READ, &root) != ERROR_SUCCESS) return;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY ck = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ | KEY_WRITE, &ck) != ERROR_SUCCESS) continue;
        if (ReadString(ck, L"Instance") == p.id) {
            ConnectionProfile c;
            ApplyInstance(c, p);
            WriteInstanceCopy(ck, c);
        }
        RegCloseKey(ck);
    }
    RegCloseKey(root);
}

void ProfileStore::RemoveInstance(const std::wstring& id) {
    if (id.empty()) return;
    RegDeleteTreeW(HKEY_CURRENT_USER, (instancesPath_ + L"\\" + id).c_str());
}

std::vector<ConnectionProfile> ProfileStore::Load() {
    std::vector<ConnectionProfile> out;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, connectionsPath_.c_str(), 0, KEY_READ, &root) != ERROR_SUCCESS) return out;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
        ConnectionProfile p;
        p.id = name;
        p.name = ReadString(key, L"Name");
        // An engine value this build does not know (a profile saved by a newer version) reads
        // as MySQL rather than failing the whole list.
        const DWORD engine = ReadDword(key, L"Engine", 0);
        p.engine = engine <= 3 ? static_cast<EngineKind>(engine) : EngineKind::MySql;  // 3: SQL Server (issue #116 found it read as MySQL)
        p.environment = static_cast<Environment>(std::min<DWORD>(3, ReadDword(key, L"Environment", 0)));
        p.host = ReadString(key, L"Host");
        p.port = static_cast<int>(ReadDword(key, L"Port", 3306));
        p.user = ReadString(key, L"User");
        p.schema = ReadString(key, L"Schema");
        p.service = ReadString(key, L"Service");
        p.ssl = static_cast<SslMode>(std::min<DWORD>(2, ReadDword(key, L"Ssl", 1)));
        p.file = ReadString(key, L"File");
        p.createIfMissing = ReadDword(key, L"CreateIfMissing", 0) != 0;
        p.savePassword = ReadDword(key, L"SavePassword", 1) != 0;
        p.assistantAccess = ReadAccess(key);
        {
            const DWORD m = ReadDword(key, L"AssistantMode", 0xFFFFFFFF);
            p.assistantMode = m <= 3 ? static_cast<int>(m) : -1;
        }
        p.mcp = ReadDword(key, L"Mcp", 0) != 0;  // issue #98
        p.gitFolder = ReadString(key, L"GitFolder");
        p.instanceId = ReadString(key, L"Instance");
        if (p.savePassword) p.password = Decrypt(key);
        RegCloseKey(key);
        if (p.name.empty()) p.name = p.Describe();
        out.push_back(std::move(p));
    }
    RegCloseKey(root);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });

    // Every connection gets an instance. The first run after instances arrived groups the
    // existing connections into them, and their git folders move across (AssignInstances).
    std::vector<InstanceProfile> instances = LoadInstances();
    for (size_t i : RenameOldDefaultInstanceNames(instances)) SaveInstance(instances[i]);  // issue #116
    const InstanceAssignment changed = AssignInstances(out, instances, NewId);
    for (size_t i : changed.changedInstances) SaveInstance(instances[i]);
    for (auto& p : out)
        for (const auto& inst : instances)
            if (inst.id == p.instanceId) ApplyInstance(p, inst);
    for (size_t c : changed.changedConnections) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, (connectionsPath_ + L"\\" + out[c].id).c_str(), 0, KEY_WRITE, &key) == ERROR_SUCCESS) {
            WriteInstanceCopy(key, out[c]);
            RegCloseKey(key);
        }
    }
    return out;
}

void ProfileStore::Save(ConnectionProfile& p) {
    if (p.id.empty()) p.id = NewId();
    // Join the named instance, or the one its host/port/service/file match, or make one.
    {
        std::vector<ConnectionProfile> one{p};
        std::vector<InstanceProfile> instances = LoadInstances();
        const InstanceAssignment changed = AssignInstances(one, instances, NewId);
        for (size_t i : changed.changedInstances) SaveInstance(instances[i]);
        for (const auto& inst : instances)
            if (inst.id == one[0].instanceId) ApplyInstance(p, inst);
    }
    HKEY key = nullptr;
    const std::wstring path = connectionsPath_ + L"\\" + p.id;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    WriteString(key, L"Name", p.name);
    WriteDword(key, L"Environment", static_cast<DWORD>(p.environment));
    WriteString(key, L"User", p.user);
    WriteString(key, L"Schema", p.schema);
    WriteDword(key, L"Ssl", static_cast<DWORD>(p.ssl));
    WriteDword(key, L"CreateIfMissing", p.createIfMissing);
    WriteDword(key, L"SavePassword", p.savePassword);
    WriteAccess(key, p.assistantAccess);
    WriteDword(key, L"Mcp", p.mcp);  // issue #98
    if (p.assistantMode >= 0 && p.assistantMode <= 3)
        WriteDword(key, L"AssistantMode", static_cast<DWORD>(p.assistantMode));
    else
        RegDeleteValueW(key, L"AssistantMode");
    WriteInstanceCopy(key, p);
    if (p.savePassword && !p.password.empty())
        Encrypt(key, p.password);
    else
        RegDeleteValueW(key, L"Password");
    RegCloseKey(key);
}

void ProfileStore::Remove(const std::wstring& id) {
    if (id.empty()) return;
    RegDeleteTreeW(HKEY_CURRENT_USER, (connectionsPath_ + L"\\" + id).c_str());
}

}  // namespace sqc
