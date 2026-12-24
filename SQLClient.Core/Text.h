#pragma once

// String helpers shared by every layer. The UI and the editor work in UTF-16 (Win32 and
// DirectWrite are UTF-16); both database client libraries work in UTF-8. The conversion is
// written out here rather than calling MultiByteToWideChar so Core stays free of <windows.h>
// and the tests run the same code the app does.

#include <cstdint>
#include <string>
#include <string_view>

namespace sqc {

std::wstring Widen(std::string_view utf8);
std::string Narrow(std::wstring_view utf16);

std::wstring_view TrimView(std::wstring_view s);
std::wstring ToUpperAscii(std::wstring_view s);
bool EqualsNoCase(std::wstring_view a, std::wstring_view b);  // ASCII case folding only
bool IsBlank(std::wstring_view s);

// "1,234" style grouping for row counts, and "0.042 s" / "1 min 03 s" for elapsed time.
std::wstring FormatCount(uint64_t n);
std::wstring FormatDuration(double seconds);

}  // namespace sqc
