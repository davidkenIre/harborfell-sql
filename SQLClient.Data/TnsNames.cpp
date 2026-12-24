#include "TnsNames.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <set>

#include "Text.h"

namespace sqc {

namespace fs = std::filesystem;

namespace {

std::wstring Env(const wchar_t* name) {
    wchar_t buf[4096];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return n > 0 && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
}

std::wstring RegString(HKEY key, const wchar_t* value) {
    wchar_t buf[2048];
    DWORD size = sizeof buf, type = 0;
    if (RegQueryValueExW(key, value, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) != ERROR_SUCCESS) return {};
    if (type != REG_SZ && type != REG_EXPAND_SZ) return {};
    std::wstring s(buf, size / sizeof(wchar_t));
    while (!s.empty() && s.back() == 0) s.pop_back();
    if (type == REG_EXPAND_SZ) {
        wchar_t out[2048];
        const DWORD n = ExpandEnvironmentStringsW(s.c_str(), out, static_cast<DWORD>(std::size(out)));
        if (n > 0 && n <= std::size(out)) s.assign(out, n - 1);
    }
    return s;
}

// Each Oracle home's TNS_ADMIN and ORACLE_HOME, from HKLM\SOFTWARE\ORACLE\KEY_*, in the order
// the registry lists them.
void RegistryHomes(std::vector<std::wstring>& tnsAdmin, std::vector<std::wstring>& homes) {
    HKEY oracle = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ORACLE", 0, KEY_READ | KEY_WOW64_64KEY, &oracle) != ERROR_SUCCESS) return;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256];
        DWORD len = static_cast<DWORD>(std::size(name));
        if (RegEnumKeyExW(oracle, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        if (_wcsnicmp(name, L"KEY_", 4) != 0) continue;
        HKEY home = nullptr;
        if (RegOpenKeyExW(oracle, name, 0, KEY_READ | KEY_WOW64_64KEY, &home) != ERROR_SUCCESS) continue;
        if (auto v = RegString(home, L"TNS_ADMIN"); !v.empty()) tnsAdmin.push_back(v);
        if (auto v = RegString(home, L"ORACLE_HOME"); !v.empty()) homes.push_back(v);
        RegCloseKey(home);
    }
    RegCloseKey(oracle);
}

// The folder of the oci.dll the app would load: the first on the DLL search path.
std::wstring OciFolder() {
    wchar_t path[MAX_PATH];
    if (!SearchPathW(nullptr, L"oci.dll", nullptr, MAX_PATH, path, nullptr)) return {};
    return fs::path(path).parent_path().wstring();
}

bool ReadText(const fs::path& path, std::wstring& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.rfind("\xEF\xBB\xBF", 0) == 0) bytes.erase(0, 3);
    // Usually ASCII. UTF-8 when it isn't valid ANSI text is the better guess on a modern
    // machine; MultiByteToWideChar with MB_ERR_INVALID_CHARS says which it is.
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    const UINT cp = n > 0 || bytes.empty() ? CP_UTF8 : CP_ACP;
    const int m = MultiByteToWideChar(cp, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    out.assign(static_cast<size_t>(std::max(m, 0)), L'\0');
    if (m > 0) MultiByteToWideChar(cp, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), m);
    return true;
}

void ReadFile(const fs::path& path, TnsNames& out, std::set<std::wstring>& seen, int depth) {
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(path, ec);
    std::wstring key = (ec ? path : canonical).wstring();
    for (auto& c : key) c = static_cast<wchar_t>(towlower(c));
    if (!seen.insert(key).second) return;  // an IFILE loop, or the same file twice
    std::wstring text;
    if (!ReadText(path, text)) {
        out.problems.push_back(path.wstring() + L": couldn't be read");
        return;
    }
    const tns::File f = tns::Parse(text);
    for (const auto& p : f.problems) out.problems.push_back(path.wstring() + L" " + p);
    out.entries.insert(out.entries.end(), f.entries.begin(), f.entries.end());
    for (const auto& inc : f.includes) {
        if (depth >= 8) {
            out.problems.push_back(path.wstring() + L": IFILE nested too deep, " + inc + L" not read");
            continue;
        }
        fs::path p(inc);
        if (p.is_relative()) p = path.parent_path() / p;
        ReadFile(p, out, seen, depth + 1);
    }
}

}  // namespace

TnsNames LoadTnsNames() {
    TnsNames out;
    std::vector<std::wstring> folders;
    if (auto v = Env(L"TNS_ADMIN"); !v.empty()) folders.push_back(v);
    std::vector<std::wstring> regTnsAdmin, regHomes;
    RegistryHomes(regTnsAdmin, regHomes);
    folders.insert(folders.end(), regTnsAdmin.begin(), regTnsAdmin.end());
    if (auto v = Env(L"ORACLE_HOME"); !v.empty()) folders.push_back((fs::path(v) / L"network" / L"admin").wstring());
    for (const auto& h : regHomes) folders.push_back((fs::path(h) / L"network" / L"admin").wstring());
    if (auto v = OciFolder(); !v.empty()) folders.push_back((fs::path(v) / L"network" / L"admin").wstring());
    std::set<std::wstring> tried;
    for (const auto& folder : folders) {
        std::wstring key = folder;
        for (auto& c : key) c = static_cast<wchar_t>(towlower(c));
        if (!tried.insert(key).second) continue;
        out.looked.push_back(folder);
        const fs::path file = fs::path(folder) / L"tnsnames.ora";
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) continue;
        out.file = file.wstring();
        std::set<std::wstring> seen;
        ReadFile(file, out, seen, 0);
        break;
    }
    return out;
}

}  // namespace sqc
