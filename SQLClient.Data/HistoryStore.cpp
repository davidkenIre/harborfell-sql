#include "HistoryStore.h"

#include <windows.h>
#include <shlobj.h>

#include <sqlite3.h>

#include "AppPaths.h"
#include "Text.h"

namespace sqc {

namespace {

// Keep the newest this many; older entries are pruned as new ones arrive.
constexpr int kMaxEntries = 20000;

}  // namespace

std::wstring HistoryStore::DefaultPath() {
    const std::wstring dir = sqc::LocalDataFolder();  // issue #131: the profile's folder
    if (dir.empty()) return {};
    return dir + L"\\history.db";
}

HistoryStore::HistoryStore(const std::wstring& path) {
    const std::wstring file = path.empty() ? DefaultPath() : path;
    if (file.empty()) return;
    if (sqlite3_open_v2(Narrow(file).c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        sqlite3_close(db_);
        db_ = nullptr;
        return;
    }
    sqlite3_busy_timeout(db_, 2000);
    const char* schema =
        "PRAGMA journal_mode = WAL;"
        "CREATE TABLE IF NOT EXISTS history ("
        "  id INTEGER PRIMARY KEY, at INTEGER NOT NULL, connection TEXT NOT NULL, sql TEXT NOT NULL,"
        "  seconds REAL NOT NULL, row_count INTEGER NOT NULL, ok INTEGER NOT NULL, message TEXT NOT NULL);"
        "CREATE INDEX IF NOT EXISTS history_at ON history(at);";
    if (sqlite3_exec(db_, schema, nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

HistoryStore::~HistoryStore() {
    if (db_) sqlite3_close(db_);
}

void HistoryStore::Add(const HistoryEntry& e) {
    if (!db_) return;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
                           "INSERT INTO history (at, connection, sql, seconds, row_count, ok, message) "
                           "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)",
                           -1, &st, nullptr) != SQLITE_OK)
        return;
    const std::string connection = Narrow(e.connection), sql = Narrow(e.sql), message = Narrow(e.message);
    sqlite3_bind_int64(st, 1, e.when);
    sqlite3_bind_text(st, 2, connection.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, sql.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(st, 4, e.seconds);
    sqlite3_bind_int64(st, 5, e.rows);
    sqlite3_bind_int(st, 6, e.ok ? 1 : 0);
    sqlite3_bind_text(st, 7, message.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
    // Pruning on every hundredth insert is plenty; the table never grows far past the cap.
    if (sqlite3_last_insert_rowid(db_) % 100 == 0) {
        const std::string prune = "DELETE FROM history WHERE id <= (SELECT MAX(id) FROM history) - " + std::to_string(kMaxEntries);
        sqlite3_exec(db_, prune.c_str(), nullptr, nullptr, nullptr);
    }
}

std::vector<HistoryEntry> HistoryStore::Find(const std::wstring& filter, int limit) const {
    std::vector<HistoryEntry> out;
    if (!db_) return out;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
                           "SELECT id, at, connection, sql, seconds, row_count, ok, message FROM history "
                           "WHERE ?1 = '' OR instr(lower(sql), lower(?1)) > 0 OR instr(lower(connection), lower(?1)) > 0 "
                           "ORDER BY id DESC LIMIT ?2",
                           -1, &st, nullptr) != SQLITE_OK)
        return out;
    const std::string f = Narrow(filter);
    sqlite3_bind_text(st, 1, f.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 2, limit);
    while (sqlite3_step(st) == SQLITE_ROW) {
        HistoryEntry e;
        e.id = sqlite3_column_int64(st, 0);
        e.when = sqlite3_column_int64(st, 1);
        e.connection = Widen(reinterpret_cast<const char*>(sqlite3_column_text(st, 2)));
        e.sql = Widen(reinterpret_cast<const char*>(sqlite3_column_text(st, 3)));
        e.seconds = sqlite3_column_double(st, 4);
        e.rows = sqlite3_column_int64(st, 5);
        e.ok = sqlite3_column_int(st, 6) != 0;
        e.message = Widen(reinterpret_cast<const char*>(sqlite3_column_text(st, 7)));
        out.push_back(std::move(e));
    }
    sqlite3_finalize(st);
    return out;
}

void HistoryStore::Clear() {
    if (db_) sqlite3_exec(db_, "DELETE FROM history", nullptr, nullptr, nullptr);
}

}  // namespace sqc
