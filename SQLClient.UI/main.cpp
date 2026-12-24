#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdlib>
#include <exception>

#include "App.h"
#include "AppVersion.h"
#include "FileLog.h"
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
        LocalFree(argv);
        if (helper) return sqc::RunMcpHelper();
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;

    FileLog::PruneOldFiles();
    FileLog::Write(L"Ironbark SQL %s starting", AppVersion());

    int code = 0;
    {
        App app;
        code = app.Run(instance, show);
    }
    FileLog::Write(L"Ironbark SQL exiting (%d)", code);
    CoUninitialize();
    return code;
}
