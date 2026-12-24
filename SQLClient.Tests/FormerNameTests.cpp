// Issue #136: the one-time move from Ironbark SQL's settings and folders to Harborfell SQL's, run
// against scratch registry keys and a temporary folder - never the real ones, which hold the
// developer's own settings. The same cases as the first rename's tests (issue #60), plus a
// second folder (the logs) and the real paths' shape.

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "../SQLClient.UI/FormerName.h"
#include "AppPaths.h"
#include "TestFramework.h"

namespace {

std::wstring ReadValue(const std::wstring& key, const wchar_t* name) {
    wchar_t buffer[256] = {};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS) return L"<none>";
    return buffer;
}

void WriteValue(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(),
                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

bool KeyExists(const std::wstring& path) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

}  // namespace

TEST(FormerNamePathsAreTheOldAndNewNames) {
    const FormerNamePaths p = RealFormerNamePaths();
    CHECK(p.oldKey == L"Software\\IronbarkSQL" + sqc::ProfileSuffix());
    CHECK(p.newKey == sqc::SettingsKey());
    CHECK_EQ(p.folders.size(), 2u);  // local data, then the logs
    for (const auto& f : p.folders) {
        CHECK(f.from.find(L"\\IronbarkSQL") != std::wstring::npos);
        CHECK(f.to.find(L"\\HarborfellSQL") != std::wstring::npos);
    }
}

TEST(FormerNameMovesSettingsAndDataOnce) {
    const DWORD one = 1;
    namespace fs = std::filesystem;
    const std::wstring root = L"Software\\HarborfellSQL-Tests\\" + std::to_wstring(GetCurrentProcessId()) + L"-rename";
    const fs::path dir = fs::temp_directory_path() / (L"HarborfellSQL-Tests-" + std::to_wstring(GetCurrentProcessId()));
    FormerNamePaths p;
    p.oldKey = root + L"\\Old";
    p.newKey = root + L"\\New";
    const std::wstring oldData = (dir / L"OldData").wstring(), newData = (dir / L"NewData").wstring();
    const std::wstring oldLogs = (dir / L"OldLogs").wstring(), newLogs = (dir / L"NewLogs").wstring();
    p.folders = {{oldData, newData}, {oldLogs, newLogs}};

    // What 1.1 left: settings, a saved connection, tabs and a log on disk. And what the new
    // installer wrote before the app first ran.
    WriteValue(p.oldKey, L"Theme", L"dark");
    WriteValue(p.oldKey + L"\\Connections\\abc", L"Name", L"ACME@dbserver");
    WriteValue(p.newKey, L"InstallFolder", L"C:\\new");
    fs::create_directories(fs::path(oldData) / L"Tabs");
    std::ofstream(fs::path(oldData) / L"Tabs" / L"tab.sql") << "select 1";
    fs::create_directories(oldLogs);
    std::ofstream(fs::path(oldLogs) / L"ironbarksql-20261224.log") << "log";

    const auto log = MoveFromFormerName(p);
    CHECK_EQ(log.size(), 3u);  // settings, data, logs
    CHECK(ReadValue(p.newKey, L"Theme") == L"dark");
    CHECK(ReadValue(p.newKey + L"\\Connections\\abc", L"Name") == L"ACME@dbserver");
    CHECK(ReadValue(p.newKey, L"InstallFolder") == L"C:\\new");  // the installer's value survives the merge
    CHECK(!KeyExists(p.oldKey));
    CHECK(fs::exists(fs::path(newData) / L"Tabs" / L"tab.sql"));
    CHECK(fs::exists(fs::path(newLogs) / L"ironbarksql-20261224.log"));
    CHECK(!fs::exists(oldData));
    CHECK(!fs::exists(oldLogs));

    // Once moved, a second start does nothing.
    CHECK(MoveFromFormerName(p).empty());

    // A first attempt that could not move the folder (the old version still running) left
    // things behind, and the new app has since made the new folder itself. The retry moves
    // what is missing, into subfolders too, and never overwrites what the new folder has.
    fs::create_directories(fs::path(oldData) / L"Tabs");
    std::ofstream(fs::path(oldData) / L"Tabs" / L"old.sql") << "select 2";
    std::ofstream(fs::path(oldData) / L"Tabs" / L"tab.sql") << "stale";
    std::ofstream(fs::path(oldData) / L"history.db") << "db";
    CHECK_EQ(MoveFromFormerName(p).size(), 1u);
    CHECK(fs::exists(fs::path(newData) / L"Tabs" / L"old.sql"));
    CHECK(fs::exists(fs::path(newData) / L"history.db"));
    std::string kept;
    std::getline(std::ifstream(fs::path(newData) / L"Tabs" / L"tab.sql"), kept);
    CHECK(kept == "select 1");
    CHECK(fs::exists(fs::path(oldData) / L"Tabs" / L"tab.sql"));  // the clash stays where it was
    CHECK(!fs::exists(fs::path(oldData) / L"history.db"));

    // After an unfinished move (the mark set), the old files win clashes, a replaced SQLite file
    // does not keep the replaced one's journal, and the mark is cleared once nothing is left.
    RegSetKeyValueW(HKEY_CURRENT_USER, p.newKey.c_str(), L"FormerNameMovePending", REG_DWORD, &one, sizeof(one));
    std::ofstream(fs::path(oldData) / L"history.db") << "old";
    std::ofstream(fs::path(newData) / L"history.db-wal") << "new journal";
    CHECK_EQ(MoveFromFormerName(p).size(), 1u);
    std::string tab;
    std::getline(std::ifstream(fs::path(newData) / L"Tabs" / L"tab.sql"), tab);
    CHECK(tab == "stale");
    std::string db;
    std::getline(std::ifstream(fs::path(newData) / L"history.db"), db);
    CHECK(db == "old");
    CHECK(!fs::exists(fs::path(newData) / L"history.db-wal"));
    CHECK(!fs::exists(oldData));
    DWORD mark = 7, size = sizeof(mark);
    CHECK(RegGetValueW(HKEY_CURRENT_USER, p.newKey.c_str(), L"FormerNameMovePending", RRF_RT_REG_DWORD, nullptr, &mark, &size) != ERROR_SUCCESS);

    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, root.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\HarborfellSQL-Tests");
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}
