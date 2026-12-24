#include "TestMySqlServer.h"

#include <windows.h>

#include <cstdlib>

#include "Text.h"

namespace sqc {

namespace {

bool ReadString(HKEY key, const wchar_t* name, std::wstring& out) {
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) return false;
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) return false;
    value.resize(wcslen(value.c_str()));
    out = std::move(value);
    return true;
}

}  // namespace

bool ReadTestMySqlProfile(ConnectionProfile& profile, std::wstring& error) {
    char* raw = nullptr;
    size_t length = 0;
    std::wstring path;
    if (_dupenv_s(&raw, &length, kTestMySqlKeyVariable) == 0 && raw) path = Widen(raw);
    free(raw);
    if (path.empty()) {
        error = std::wstring(L"SQC_TEST_MYSQL_KEY is not set (a registry key holding MySQLServer, MySQLUsername, MySQLPassword).");
        return false;
    }
    HKEY root = nullptr;
    std::wstring sub;
    for (const auto& [prefix, hive] : {std::pair{L"HKLM\\", HKEY_LOCAL_MACHINE}, std::pair{L"HKEY_LOCAL_MACHINE\\", HKEY_LOCAL_MACHINE},
                                       std::pair{L"HKCU\\", HKEY_CURRENT_USER}, std::pair{L"HKEY_CURRENT_USER\\", HKEY_CURRENT_USER}})
        if (_wcsnicmp(path.c_str(), prefix, wcslen(prefix)) == 0) {
            root = hive;
            sub = path.substr(wcslen(prefix));
        }
    if (!root || sub.empty()) {
        error = L"SQC_TEST_MYSQL_KEY must start with HKLM\\ or HKCU\\: " + path;
        return false;
    }
    HKEY key = nullptr;
    // KEY_WOW64_64KEY: say so explicitly, so a future 32-bit build would not silently read
    // WOW6432Node and find nothing.
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) {
        error = L"The registry key " + path + L" does not exist.";
        return false;
    }
    std::wstring server, user, password;
    const wchar_t* missing = nullptr;
    if (!ReadString(key, L"MySQLServer", server)) missing = L"MySQLServer";
    else if (!ReadString(key, L"MySQLUsername", user)) missing = L"MySQLUsername";
    else if (!ReadString(key, L"MySQLPassword", password)) missing = L"MySQLPassword";
    RegCloseKey(key);
    if (missing) {
        error = L"The registry value " + path + L"\\" + missing + L" is missing.";
        return false;
    }
    profile.id = L"test-mysql";
    profile.name = L"Test MySQL server";
    profile.engine = EngineKind::MySql;
    profile.host = server;
    profile.port = 3306;
    profile.user = user;
    profile.password = password;
    profile.savePassword = false;
    return true;
}

}  // namespace sqc
