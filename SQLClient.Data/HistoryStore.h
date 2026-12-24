#pragma once

// Query history (issue #10): every statement run, kept in a small SQLite database at
// %LOCALAPPDATA%\HarborfellSQL\history.db - per Windows user, because it can contain
// literal values from your data. SQLite because the app already links it, and a search over
// tens of thousands of statements is one indexed query rather than a file scan.

#include <cstdint>
#include <string>
#include <vector>

struct sqlite3;

namespace sqc {

struct HistoryEntry {
    int64_t id = 0;
    int64_t when = 0;        // Unix seconds, UTC
    std::wstring connection; // the profile's name
    std::wstring sql;
    double seconds = 0;
    int64_t rows = -1;       // rows fetched or affected; -1 if neither
    bool ok = true;
    std::wstring message;
};

class HistoryStore {
public:
    // An empty path means the default location. Never throws: if the file cannot be opened
    // the store simply records nothing (history must not be the reason a query fails).
    explicit HistoryStore(const std::wstring& path = {});
    ~HistoryStore();
    HistoryStore(const HistoryStore&) = delete;
    HistoryStore& operator=(const HistoryStore&) = delete;

    bool IsOpen() const { return db_ != nullptr; }
    void Add(const HistoryEntry& entry);
    // Newest first; filter matches the statement or the connection name, case-insensitively.
    std::vector<HistoryEntry> Find(const std::wstring& filter, int limit) const;
    void Clear();

    static std::wstring DefaultPath();

private:
    sqlite3* db_ = nullptr;
};

}  // namespace sqc
