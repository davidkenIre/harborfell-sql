#pragma once

// House standard hand-rolled log: %ProgramData%\SQLClient\Logs\sqlclient-yyyyMMdd.log,
// one file per day, pruned at 30 days, and never throws - logging must not be the thing that
// takes the app down. No logging framework in a desktop app.

#include <string>

namespace FileLog {

void Write(const wchar_t* format, ...) noexcept;  // printf-style, %s takes const wchar_t*
std::wstring Directory();
void PruneOldFiles() noexcept;

}  // namespace FileLog
