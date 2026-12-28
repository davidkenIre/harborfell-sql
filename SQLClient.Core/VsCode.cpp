#include "VsCode.h"

#include "Text.h"

namespace sqc::vscode {

namespace {

std::vector<std::wstring> Lines(std::string_view output) {
    std::vector<std::wstring> lines;
    const std::wstring text = Widen(output);
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        const std::wstring_view line = TrimView(std::wstring_view(text).substr(start, end - start));
        if (!line.empty()) lines.emplace_back(line);
        start = end + 1;
    }
    return lines;
}

// Node's own noise: "(node:1234) [DEP0169] DeprecationWarning: ..." and the "(Use `Code
// --trace-deprecation ...` to show where ...)" that follows it.
bool IsNodeNotice(std::wstring_view line) { return line.starts_with(L"(node:") || line.starts_with(L"(Use `"); }

}  // namespace

std::wstring InstalledVersion(std::string_view listOutput, std::wstring_view id) {
    for (const std::wstring& line : Lines(listOutput)) {
        const size_t at = line.rfind(L'@');
        if (at == std::wstring::npos || at + 1 == line.size()) continue;
        if (EqualsNoCase(std::wstring_view(line).substr(0, at), id)) return line.substr(at + 1);
    }
    return {};
}

std::wstring InstallError(std::string_view output) {
    std::wstring last;
    for (const std::wstring& line : Lines(output)) {
        if (IsNodeNotice(line)) continue;
        const std::wstring upper = ToUpperAscii(line);
        for (const wchar_t* word : {L"ERROR", L"FAILED", L"NOT FOUND", L"UNABLE", L"CANNOT", L"CAN'T", L"NOT COMPATIBLE"})
            if (upper.find(word) != std::wstring::npos) return line;
        last = line;
    }
    return last;
}

std::wstring CmdCommandLine(const std::wstring& cmdExe, const std::wstring& script, const std::vector<std::wstring>& args) {
    std::wstring line = L"\"" + cmdExe + L"\" /d /s /c \"\"" + script + L"\"";  // /d: no AutoRun commands
    for (const std::wstring& a : args) line += L" " + a;
    return line + L"\"";
}

}  // namespace sqc::vscode
