#include "Settings.h"

#include "AppPaths.h"

#include <algorithm>

namespace {

const std::wstring& Key() { static const std::wstring k = sqc::SettingsKey(); return k; }  // issue #131

DWORD ReadDword(HKEY key, const wchar_t* name, DWORD fallback) {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value : fallback;
}

void WriteDword(HKEY key, const wchar_t* name, DWORD value) {
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

uint64_t ReadQword(HKEY key, const wchar_t* name) {
    uint64_t value = 0;
    DWORD size = sizeof(value);
    return RegGetValueW(key, nullptr, name, RRF_RT_REG_QWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value : 0;
}

void WriteQword(HKEY key, const wchar_t* name, uint64_t value) {
    RegSetValueExW(key, name, 0, REG_QWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

int ThisMonth() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return st.wYear * 100 + st.wMonth;
}

std::wstring ReadString(HKEY key, const wchar_t* name) {
    wchar_t buffer[256]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS) return {};
    return buffer;
}

// "CodeExt.Oracle.PackageBody": by name, so the values survive enums growing.
std::wstring CodeExtensionValue(int engine, int kind) {
    return std::wstring(L"CodeExt.") + sqc::EngineName(static_cast<sqc::EngineKind>(engine)) + L"." +
           sqc::code::KindKey(static_cast<sqc::code::Kind>(kind));
}

}  // namespace

namespace {

// A string of any length (ReadString's buffer is for short values; a profile's arguments may not be).
std::wstring ReadLongString(HKEY key, const wchar_t* name) {
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size < sizeof(wchar_t)) return {};
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, s.data(), &size) != ERROR_SUCCESS) return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

void WriteString(HKEY key, const wchar_t* name, const std::wstring& value) {
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

const std::wstring& ProfilesKey() { static const std::wstring k = sqc::SettingsKey() + L"\\TerminalProfiles"; return k; }

std::vector<sqc::term::Profile> LoadProfiles() {
    std::vector<sqc::term::Profile> out;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, ProfilesKey().c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return out;
    // Numbered 1, 2, 3...: the order they were added, which is the menu's order.
    for (int i = 1; i < 1000; ++i) {
        HKEY sub = nullptr;
        if (RegOpenKeyExW(key, std::to_wstring(i).c_str(), 0, KEY_READ, &sub) != ERROR_SUCCESS) break;
        sqc::term::Profile p;
        p.name = ReadLongString(sub, L"Name");
        p.program = ReadLongString(sub, L"Program");
        p.arguments = ReadLongString(sub, L"Arguments");
        p.folder = ReadLongString(sub, L"Folder");
        RegCloseKey(sub);
        out.push_back(std::move(p));
    }
    RegCloseKey(key);
    return out;
}

}  // namespace

void Settings::SaveTerminalProfiles() const {
    // Rewritten whole: removing the second of three leaves no gap in the numbering.
    RegDeleteTreeW(HKEY_CURRENT_USER, ProfilesKey().c_str());
    if (terminalProfiles.empty()) return;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, ProfilesKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    for (size_t i = 0; i < terminalProfiles.size(); ++i) {
        HKEY sub = nullptr;
        if (RegCreateKeyExW(key, std::to_wstring(i + 1).c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &sub, nullptr) != ERROR_SUCCESS) continue;
        const auto& p = terminalProfiles[i];
        WriteString(sub, L"Name", p.name);
        WriteString(sub, L"Program", p.program);
        WriteString(sub, L"Arguments", p.arguments);
        WriteString(sub, L"Folder", p.folder);
        RegCloseKey(sub);
    }
    RegCloseKey(key);
}

void Settings::Load() {
    terminalProfiles = LoadProfiles();
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, Key().c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return;
    theme = static_cast<ThemeChoice>(std::min<DWORD>(2, ReadDword(key, L"Theme", 0)));
    navExpanded = ReadDword(key, L"NavExpanded", 1) != 0;
    navMonitorOpen = ReadDword(key, L"NavMonitorOpen", 1) != 0;
    connectionsTabInstances = ReadDword(key, L"ConnectionsTab", 1) != 0;
    monitorRefreshSeconds = static_cast<int>(std::min<DWORD>(3600, ReadDword(key, L"MonitorRefreshSeconds", 0)));
    monitorHideOwn = ReadDword(key, L"MonitorHideOwn", 0) != 0;
    terminalScrollback = static_cast<int>(std::clamp<DWORD>(ReadDword(key, L"TerminalScrollback", 10000), 1000, 100000));
    updateLevel = static_cast<int>(std::min<DWORD>(3, ReadDword(key, L"UpdateLevel", 0)));
    autocommit = ReadDword(key, L"Autocommit", 0) != 0;
    fetchLimit = static_cast<int>(std::clamp<DWORD>(ReadDword(key, L"FetchLimit", 1000), 100, 1000000));
    stopOnError = ReadDword(key, L"StopOnError", 1) != 0;
    serverOutput = ReadDword(key, L"ServerOutput", 1) != 0;
    scriptTextOutput = ReadDword(key, L"ScriptTextOutput", 1) != 0;
    completeAsYouType = ReadDword(key, L"CompleteAsYouType", 1) != 0;
    formatKeywords = static_cast<int>(std::min<DWORD>(2, ReadDword(key, L"FormatKeywords", 0)));
    formatIdentifiers = static_cast<int>(std::min<DWORD>(2, ReadDword(key, L"FormatIdentifiers", 2)));
    formatIndent = ReadDword(key, L"FormatIndent", 4) == 2 ? 2 : 4;
    formatCommaFirst = ReadDword(key, L"FormatCommaFirst", 0) != 0;
    formatBreakAndOr = ReadDword(key, L"FormatBreakAndOr", 1) != 0;
    confirmProduction = ReadDword(key, L"ConfirmProduction", 1) != 0;
    editorSplit = std::clamp(static_cast<float>(ReadDword(key, L"EditorSplit", 45)) / 100.0f, 0.15f, 0.85f);
    treeVisible = ReadDword(key, L"TreeVisible", 1) != 0;
    connectionsExpanded = ReadDword(key, L"ConnectionsExpanded", 1) != 0;
    connectionsWidth = static_cast<float>(std::clamp<DWORD>(ReadDword(key, L"ConnectionsWidth", 220), 160, 480));
    treeWidth = static_cast<float>(std::clamp<DWORD>(ReadDword(key, L"TreeWidth", 248), 180, 640));
    lastProfile = ReadString(key, L"LastConnection");
    sqlcmdServer = ReadString(key, L"SqlcmdServer");
    sshTerminalHost = ReadString(key, L"SshTerminalHost");
    breakpoints = ReadLongString(key, L"Breakpoints");  // grows past ReadString's 256 characters
    callValues = ReadLongString(key, L"CallValues");
    watches = ReadLongString(key, L"Watches");
    // DockVisible replaced AssistantVisible (issue #27); an older install's choice carries over.
    dockVisible = ReadDword(key, L"DockVisible", ReadDword(key, L"AssistantVisible", 1)) != 0;
    dockTab = ReadDword(key, L"DockTab", 0) == 1 ? DockTab::SourceControl : DockTab::Assistant;
    assistantWidth = static_cast<float>(std::clamp<DWORD>(ReadDword(key, L"AssistantWidth", 380), 280, 1200));
    assistantModel = static_cast<int>(std::min<DWORD>(1, ReadDword(key, L"AssistantModel", 0)));
    assistantEffort = static_cast<int>(std::min<DWORD>(2, ReadDword(key, L"AssistantEffort", 1)));
    assistantGitApproval = static_cast<int>(std::min<DWORD>(2, ReadDword(key, L"AssistantGitApproval", 0)));
    assistantNoticeShown = ReadDword(key, L"AssistantNoticeShown", 0) != 0;
    assistantProvider = ReadDword(key, L"AssistantProvider", 0) == 1 ? 1 : 0;
    copilotNoticeShown = ReadDword(key, L"CopilotNoticeShown", 0) != 0;
    usageMonth = static_cast<int>(ReadDword(key, L"AssistantUsageMonth", 0));
    usageInput = ReadQword(key, L"AssistantTokensIn");
    usageOutput = ReadQword(key, L"AssistantTokensOut");
    if (usageMonth != ThisMonth()) {
        usageMonth = ThisMonth();
        usageInput = usageOutput = 0;
    }

    for (int e = 0; e < kCodeEngines; ++e)
        for (int k = 0; k < sqc::code::kKindCount; ++k)
            codeExtensions[e][k] = ReadString(key, CodeExtensionValue(e, k).c_str());

    RECT r{};
    DWORD size = sizeof(r);
    if (RegGetValueW(key, nullptr, L"WindowRect", RRF_RT_REG_BINARY, nullptr, &r, &size) == ERROR_SUCCESS &&
        size == sizeof(r) && r.right - r.left >= 400 && r.bottom - r.top >= 300) {
        normalRect = r;
        hasPlacement = true;
    }
    maximized = ReadDword(key, L"WindowMaximized", 0) != 0;
    RegCloseKey(key);
}

void Settings::AddUsage(uint64_t input, uint64_t output) {
    if (usageMonth != ThisMonth()) {
        usageMonth = ThisMonth();
        usageInput = usageOutput = 0;
    }
    usageInput += input;
    usageOutput += output;
}

void Settings::Save() const {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, Key().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    WriteDword(key, L"Theme", static_cast<DWORD>(theme));
    WriteDword(key, L"NavExpanded", navExpanded);
    WriteDword(key, L"NavMonitorOpen", navMonitorOpen);
    WriteDword(key, L"ConnectionsTab", connectionsTabInstances);
    WriteDword(key, L"MonitorRefreshSeconds", static_cast<DWORD>(monitorRefreshSeconds));
    WriteDword(key, L"MonitorHideOwn", monitorHideOwn ? 1 : 0);
    WriteDword(key, L"TerminalScrollback", static_cast<DWORD>(terminalScrollback));
    WriteDword(key, L"UpdateLevel", static_cast<DWORD>(updateLevel));
    WriteDword(key, L"Autocommit", autocommit);
    WriteDword(key, L"FetchLimit", static_cast<DWORD>(fetchLimit));
    WriteDword(key, L"StopOnError", stopOnError);
    WriteDword(key, L"ServerOutput", serverOutput);
    WriteDword(key, L"ScriptTextOutput", scriptTextOutput);
    WriteDword(key, L"CompleteAsYouType", completeAsYouType);
    WriteDword(key, L"FormatKeywords", static_cast<DWORD>(formatKeywords));
    WriteDword(key, L"FormatIdentifiers", static_cast<DWORD>(formatIdentifiers));
    WriteDword(key, L"FormatIndent", static_cast<DWORD>(formatIndent));
    WriteDword(key, L"FormatCommaFirst", formatCommaFirst);
    WriteDword(key, L"FormatBreakAndOr", formatBreakAndOr);
    WriteDword(key, L"ConfirmProduction", confirmProduction);
    WriteDword(key, L"EditorSplit", static_cast<DWORD>(editorSplit * 100 + 0.5f));
    WriteDword(key, L"TreeVisible", treeVisible);
    WriteDword(key, L"ConnectionsExpanded", connectionsExpanded);
    WriteDword(key, L"ConnectionsWidth", static_cast<DWORD>(connectionsWidth + 0.5f));
    WriteDword(key, L"TreeWidth", static_cast<DWORD>(treeWidth + 0.5f));
    WriteDword(key, L"DockVisible", dockTab == DockTab::Debug ? beforeDebugVisible : dockVisible);
    WriteDword(key, L"DockTab", static_cast<DWORD>(dockTab == DockTab::Debug ? beforeDebugTab : dockTab));
    WriteDword(key, L"AssistantWidth", static_cast<DWORD>(assistantWidth + 0.5f));
    WriteDword(key, L"AssistantModel", static_cast<DWORD>(assistantModel));
    WriteDword(key, L"AssistantEffort", static_cast<DWORD>(assistantEffort));
    WriteDword(key, L"AssistantGitApproval", static_cast<DWORD>(assistantGitApproval));
    WriteDword(key, L"AssistantNoticeShown", assistantNoticeShown);
    WriteDword(key, L"AssistantProvider", static_cast<DWORD>(assistantProvider));
    WriteDword(key, L"CopilotNoticeShown", copilotNoticeShown);
    WriteDword(key, L"AssistantUsageMonth", static_cast<DWORD>(usageMonth));
    WriteQword(key, L"AssistantTokensIn", usageInput);
    WriteQword(key, L"AssistantTokensOut", usageOutput);
    WriteString(key, L"SqlcmdServer", sqlcmdServer);
    WriteString(key, L"SshTerminalHost", sshTerminalHost);
    RegSetValueExW(key, L"LastConnection", 0, REG_SZ, reinterpret_cast<const BYTE*>(lastProfile.c_str()),
                   static_cast<DWORD>((lastProfile.size() + 1) * sizeof(wchar_t)));
    // The debugger's lists: no empty value left behind.
    for (const auto& [name, value] : {std::pair<const wchar_t*, const std::wstring*>{L"Breakpoints", &breakpoints},
                                      {L"CallValues", &callValues}, {L"Watches", &watches}}) {
        if (value->empty())
            RegDeleteValueW(key, name);
        else
            RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value->c_str()),
                           static_cast<DWORD>((value->size() + 1) * sizeof(wchar_t)));
    }
    if (hasPlacement)
        RegSetValueExW(key, L"WindowRect", 0, REG_BINARY, reinterpret_cast<const BYTE*>(&normalRect), sizeof(normalRect));
    WriteDword(key, L"WindowMaximized", maximized);
    for (int e = 0; e < kCodeEngines; ++e)
        for (int k = 0; k < sqc::code::kKindCount; ++k) {
            const std::wstring name = CodeExtensionValue(e, k);
            if (codeExtensions[e][k].empty())
                RegDeleteValueW(key, name.c_str());  // the default, which may improve in a later version
            else
                RegSetValueExW(key, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(codeExtensions[e][k].c_str()),
                               static_cast<DWORD>((codeExtensions[e][k].size() + 1) * sizeof(wchar_t)));
        }
    RegCloseKey(key);
}

sqc::code::Extensions Settings::Extensions(sqc::EngineKind engine) const {
    sqc::code::Extensions out = sqc::code::DefaultExtensions(engine);
    const int e = static_cast<int>(engine);
    for (int k = 0; k < sqc::code::kKindCount; ++k)
        if (e >= 0 && e < kCodeEngines && !codeExtensions[e][k].empty()) out.lists[k] = sqc::code::ParseExtensions(codeExtensions[e][k]);
    return out;
}
