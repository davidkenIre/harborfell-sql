#include "FileLog.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

#include "AppPaths.h"

namespace FileLog {

namespace {
std::mutex g_lock;
}

std::wstring Directory() {
    std::wstring dir = sqc::SharedDataFolder();  // issue #131: the profile's folder
    if (dir.empty()) dir = L"C:\\ProgramData\\HarborfellSQL" + sqc::ProfileSuffix();
    return dir + L"\\Logs";
}

void Write(const wchar_t* format, ...) noexcept {
    try {
        wchar_t message[2048];
        va_list args;
        va_start(args, format);
        _vsnwprintf_s(message, _TRUNCATE, format, args);
        va_end(args);

        SYSTEMTIME now;
        GetLocalTime(&now);
        wchar_t line[2300];
        _snwprintf_s(line, _TRUNCATE, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%5lu] %s\r\n", now.wYear, now.wMonth,
                     now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentThreadId(), message);

        const int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
        if (bytes <= 1) return;
        std::string utf8(static_cast<size_t>(bytes - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8.data(), bytes, nullptr, nullptr);

        std::lock_guard lock(g_lock);
        const std::wstring dir = Directory();
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        wchar_t name[64];
        swprintf_s(name, L"\\harborfellsql-%04u%02u%02u.log", now.wYear, now.wMonth, now.wDay);
        HANDLE file = CreateFileW((dir + name).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        CloseHandle(file);
    } catch (...) {
    }
}

void PruneOldFiles() noexcept {
    try {
        const std::wstring dir = Directory();
        WIN32_FIND_DATAW fd;
        HANDLE find = FindFirstFileW((dir + L"\\harborfellsql-*.log").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) return;
        FILETIME nowFt;
        GetSystemTimeAsFileTime(&nowFt);
        const ULONGLONG now = (static_cast<ULONGLONG>(nowFt.dwHighDateTime) << 32) | nowFt.dwLowDateTime;
        const ULONGLONG thirtyDays = 30ULL * 24 * 60 * 60 * 10'000'000;
        do {
            const ULONGLONG written = (static_cast<ULONGLONG>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                      fd.ftLastWriteTime.dwLowDateTime;
            if (now > written && now - written > thirtyDays) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    } catch (...) {
    }
}

}  // namespace FileLog
