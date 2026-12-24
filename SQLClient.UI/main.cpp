#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdlib>
#include <exception>
#include <string>
#include <vector>

#include "App.h"
#include "AppVersion.h"
#include "FileLog.h"
#include "FormerName.h"
#include "McpHost.h"
#include "SshTunnel.h"

namespace {

// House crash handling, translated as in DiskSpaceMap: wired first thing, logs before
// anything else can fail. Unlike WPF's DispatcherUnhandledException there is no safe way to
// carry on after a native crash, so this logs and then lets Windows Error Reporting take over
// as normal. (C++ exceptions thrown from a message handler are caught and logged in
// App::WindowProc without ending the process - that is the "Handled = true" half.)
LONG WINAPI OnCrash(EXCEPTION_POINTERS* info) {
    FileLog::Write(L"Crash: exception 0x%08X at %p", info->ExceptionRecord->ExceptionCode,
                   info->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
}

void OnTerminate() {
    FileLog::Write(L"std::terminate called (an exception escaped a thread)");
    std::abort();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetUnhandledExceptionFilter(OnCrash);
    std::set_terminate(OnTerminate);

    // Issue #94: ssh.exe runs this exe as its SSH_ASKPASS for a tunnel's password.
    if (int code = 0; sqc::RunSshAskpassIfAsked(code)) return code;

    // Issue #98: "SQLClient.UI.exe --mcp" is the MCP helper an AI agent starts, not the app: no
    // window, no single-instance check, no log of its own (the app logs every call it answers).
    // It talks MCP on the agent's pipes and passes each call to the running app.
    {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        const bool helper = argv && argc >= 2 && _wcsicmp(argv[1], L"--mcp") == 0;
        // Issue #105: the same kind of relay for GitHub Copilot, which starts it with the
        // chat-tools pipe's name; the chat's token comes in its environment.
        const std::wstring chatPipe = argv && argc >= 3 && _wcsicmp(argv[1], L"--chat-tools") == 0 ? argv[2] : L"";
        LocalFree(argv);
        if (helper) return sqc::RunMcpHelper();
        if (!chatPipe.empty()) return sqc::RunChatToolsHelper(chatPipe);
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;

    // Issue #136: before anything reads settings or data, and before the log first writes, so
    // the old log folder can still move in one piece. Its report is logged just below.
    const FormerNamePaths former = RealFormerNamePaths();
    int stillRunning = 0;
    // 10 s: a 1.1 copy that has just updated itself closes within a second or two of msiexec
    // finishing; longer would only delay the window for someone who left the old app open.
    if (FormerNameHasData(former)) stillRunning = WaitForFormerCopies(10000);
    const std::vector<std::wstring> moved = MoveFromFormerName(former);

    FileLog::PruneOldFiles();
    FileLog::Write(L"Harborfell SQL %s starting", AppVersion());
    if (stillRunning) FileLog::Write(L"%d copy(ies) of the old version still running; what they hold moves next start", stillRunning);
    for (const std::wstring& line : moved) FileLog::Write(L"%s", line.c_str());

    int code = 0;
    {
        App app;
        code = app.Run(instance, show);
    }
    FileLog::Write(L"Harborfell SQL exiting (%d)", code);
    CoUninitialize();
    return code;
}
