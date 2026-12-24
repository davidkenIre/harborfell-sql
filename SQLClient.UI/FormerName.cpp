// Issue #136: the app was renamed from Ironbark SQL to Harborfell SQL, because "Ironbark" is an
// established software name (an ERP vendor among others). This file must name the old registry
// key and folders to find them. It can be deleted, with its call in main.cpp, once no copy
// older than 1.2 is left installed - as its predecessor for the first rename (issue #60) was.

#include "FormerName.h"

#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>

#include "AppPaths.h"

namespace {

bool KeyExists(const std::wstring& path) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

void MoveSettings(const FormerNamePaths& p, std::vector<std::wstring>& log) {
    // The old key is deleted once copied, so its presence alone means "not moved yet". The
    // new key may already exist: the installer writes its own values there before the app
    // first starts. The copy merges into it; the installer's values have other names.
    if (!KeyExists(p.oldKey)) return;
    HKEY from = nullptr, to = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, p.oldKey.c_str(), 0, KEY_READ, &from) != ERROR_SUCCESS) return;
    LSTATUS s = RegCreateKeyExW(HKEY_CURRENT_USER, p.newKey.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &to, nullptr);
    if (s == ERROR_SUCCESS) s = RegCopyTreeW(from, nullptr, to);
    if (to) RegCloseKey(to);
    RegCloseKey(from);
    if (s != ERROR_SUCCESS) {
        // The old key stays, so the next start copies again over whatever half arrived.
        log.push_back(L"Moving settings from the former name failed (" + std::to_wstring(s) + L"); will retry next start");
        return;
    }
    // Saved passwords, SSH secrets and the assistant key are DPAPI blobs bound to the Windows
    // user, not to the key they sit under, so they read back unchanged from the new place.
    RegDeleteTreeW(HKEY_CURRENT_USER, p.oldKey.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, p.oldKey.c_str());
    log.push_back(L"Moved settings and connections from the former name");
}

// Moves everything under from that to lacks, recursing into folders both have; what to
// already has is kept. Removes each folder of from that ends up empty.
void MergeFolder(const std::wstring& from, const std::wstring& to, bool oldWins, int& moved, int& left) {
    CreateDirectoryW(to.c_str(), nullptr);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((from + L"\\*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring source = from + L"\\" + name, target = to + L"\\" + name;
            const DWORD there = GetFileAttributesW(target.c_str());
            const bool dirs = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && there != INVALID_FILE_ATTRIBUTES &&
                              (there & FILE_ATTRIBUTE_DIRECTORY);
            if (dirs) {
                MergeFolder(source, target, oldWins, moved, left);
            } else if (there == INVALID_FILE_ATTRIBUTES || (oldWins && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))) {
                const bool replacing = there != INVALID_FILE_ATTRIBUTES;
                if (MoveFileExW(source.c_str(), target.c_str(), replacing ? MOVEFILE_REPLACE_EXISTING : 0)) {
                    ++moved;
                    // A SQLite file replaced must not inherit the replaced one's journal: a -wal
                    // left beside the old history.db would be replayed into it and corrupt it.
                    if (replacing)
                        for (const wchar_t* suffix : {L"-wal", L"-shm", L"-journal"})
                            if (GetFileAttributesW((source + suffix).c_str()) == INVALID_FILE_ATTRIBUTES)
                                DeleteFileW((target + suffix).c_str());
                } else {
                    ++left;
                }
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    RemoveDirectoryW(from.c_str());  // only if now empty
}

// Reads (set = false) or writes the mark that a folder move was left unfinished, a value in the
// new settings key.
bool PendingMark(const FormerNamePaths& p, bool set, bool on) {
    constexpr wchar_t kName[] = L"FormerNameMovePending";
    if (set) {
        if (on) {
            const DWORD one = 1;
            RegSetKeyValueW(HKEY_CURRENT_USER, p.newKey.c_str(), kName, REG_DWORD, &one, sizeof(one));
        } else {
            RegDeleteKeyValueW(HKEY_CURRENT_USER, p.newKey.c_str(), kName);
        }
        return on;
    }
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, p.newKey.c_str(), kName, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS && value;
}

// Returns how many entries were left behind (in use).
int MoveFolder(const FormerNamePaths::Folder& f, bool oldWins, std::vector<std::wstring>& log) {
    if (f.from.empty() || GetFileAttributesW(f.from.c_str()) == INVALID_FILE_ATTRIBUTES) return 0;
    // Usually one rename of the whole folder (same volume): all or nothing.
    if (GetFileAttributesW(f.to.c_str()) == INVALID_FILE_ATTRIBUTES && MoveFileExW(f.from.c_str(), f.to.c_str(), 0)) {
        log.push_back(L"Moved " + f.from + L" from the former name");
        return 0;
    }
    // Otherwise entry by entry. The new folder may exist because an earlier attempt failed (a
    // copy of the old version still running holds history.db open) and the app then made it
    // for itself. Without this, what was left behind would never move. What the new folder
    // already has is kept - except after a move left unfinished (the pending mark): then the
    // new folder's clashing files exist only because the move failed, a session's worth at
    // most, and the old ones (the user's whole history) win. Anything still locked stays for
    // the next start.
    int moved = 0, left = 0;
    MergeFolder(f.from, f.to, oldWins, moved, left);
    if (moved || left)
        log.push_back(L"Moved " + std::to_wstring(moved) + L" item(s) of " + f.from + L" from the former name" +
                      (left ? L"; " + std::to_wstring(left) + L" in use, will retry next start" : std::wstring()));
    return left;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) out = path;
    CoTaskMemFree(path);
    return out;
}

}  // namespace

FormerNamePaths RealFormerNamePaths() {
    // The profile suffix carries over: a profile run as IRONBARK_SQL_PROFILE=x is now
    // HARBORFELL_SQL_PROFILE=x, and its settings move with the same suffix.
    const std::wstring& suffix = sqc::ProfileSuffix();
    FormerNamePaths p;
    p.oldKey = L"Software\\IronbarkSQL" + suffix;
    p.newKey = sqc::SettingsKey();
    // Tabs, history, terminal profiles' files and known_hosts; then the logs. The log folder is
    // shared by the machine's users, and whoever starts the new version first moves it.
    for (REFKNOWNFOLDERID id : {FOLDERID_LocalAppData, FOLDERID_ProgramData}) {
        const std::wstring root = KnownFolder(id);
        if (!root.empty()) p.folders.push_back({root + L"\\IronbarkSQL" + suffix, root + L"\\HarborfellSQL" + suffix});
    }
    return p;
}

bool FormerNameHasData(const FormerNamePaths& paths) {
    if (KeyExists(paths.oldKey)) return true;
    for (const FormerNamePaths::Folder& f : paths.folders)
        if (!f.from.empty() && GetFileAttributesW(f.from.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    return false;
}

int WaitForFormerCopies(unsigned timeoutMs) {
    // The exe kept its name through the rename; only the folder changed, from the old installer's
    // %LOCALAPPDATA%\Programs\Ironbark SQL (or a Program Files copy from before issue #31).
    std::vector<HANDLE> running;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            if (pe.th32ProcessID == GetCurrentProcessId() || _wcsicmp(pe.szExeFile, L"SQLClient.UI.exe") != 0) continue;
            const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (!h) continue;
            wchar_t image[MAX_PATH * 2];
            DWORD size = static_cast<DWORD>(std::size(image));
            std::wstring path = QueryFullProcessImageNameW(h, 0, image, &size) ? std::wstring(image, size) : std::wstring();
            std::transform(path.begin(), path.end(), path.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            if (path.find(L"\\ironbark sql\\") != std::wstring::npos) running.push_back(h);
            else CloseHandle(h);
        }
        CloseHandle(snap);
    }
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    int left = 0;
    for (const HANDLE h : running) {
        const ULONGLONG now = GetTickCount64();
        if (WaitForSingleObject(h, now < deadline ? static_cast<DWORD>(deadline - now) : 0) != WAIT_OBJECT_0) ++left;
        CloseHandle(h);
    }
    return left;
}

std::vector<std::wstring> MoveFromFormerName(const FormerNamePaths& paths) {
    std::vector<std::wstring> log;
    MoveSettings(paths, log);
    const bool oldWins = PendingMark(paths, false, false);
    int left = 0;
    for (const FormerNamePaths::Folder& f : paths.folders) left += MoveFolder(f, oldWins, log);
    // Set only while something is left; a start that finds nothing to move clears a stale one.
    if (oldWins || left) PendingMark(paths, true, left > 0);
    return log;
}
