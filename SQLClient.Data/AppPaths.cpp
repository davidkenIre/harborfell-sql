#include "AppPaths.h"

#include <windows.h>
#include <shlobj.h>

namespace sqc {

namespace {

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) out = path;
    CoTaskMemFree(path);
    return out;
}

}  // namespace

bool ValidProfileName(const std::wstring& name) {
    if (name.empty() || name.size() > 32) return false;
    for (wchar_t c : name)
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-')) return false;
    return true;
}

std::wstring ProfileName() {
    const std::wstring& s = ProfileSuffix();
    return s.empty() ? std::wstring() : s.substr(1);
}

const std::wstring& ProfileSuffix() {
    static const std::wstring suffix = [] {
        wchar_t buf[64];
        const DWORD n = GetEnvironmentVariableW(L"HARBORFELL_SQL_PROFILE", buf, 64);
        if (n == 0 || n >= 64) return std::wstring();
        const std::wstring name(buf, n);
        return ValidProfileName(name) ? L"-" + name : std::wstring();
    }();
    return suffix;
}

std::wstring SettingsKey() { return L"Software\\HarborfellSQL" + ProfileSuffix(); }

std::wstring LocalDataFolder() {
    std::wstring dir = KnownFolder(FOLDERID_LocalAppData);
    if (dir.empty()) return {};
    dir += L"\\HarborfellSQL" + ProfileSuffix();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

std::wstring SharedDataFolder() {
    std::wstring dir = KnownFolder(FOLDERID_ProgramData);
    if (dir.empty()) return {};
    return dir + L"\\HarborfellSQL" + ProfileSuffix();
}

}  // namespace sqc
