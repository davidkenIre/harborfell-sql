#include "VsCodeCli.h"

#include <windows.h>

#include <thread>

#include "VsCode.h"

namespace sqc::vscode {

namespace {

bool IsFile(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring Environment(const wchar_t* name) {
    std::wstring value(GetEnvironmentVariableW(name, nullptr, 0), L'\0');
    if (value.empty()) return value;
    value.resize(GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size())));
    return value;
}

}  // namespace

std::wstring FindCli() {
    // The known folders before PATH: other editors built on VS Code can put a "code" of their
    // own there, and they install from a different marketplace.
    if (const std::wstring local = Environment(L"LOCALAPPDATA"); !local.empty())
        if (const std::wstring p = local + L"\\Programs\\Microsoft VS Code\\bin\\code.cmd"; IsFile(p)) return p;
    for (const wchar_t* var : {L"ProgramW6432", L"ProgramFiles"})
        if (const std::wstring root = Environment(var); !root.empty())
            if (const std::wstring p = root + L"\\Microsoft VS Code\\bin\\code.cmd"; IsFile(p)) return p;
    // PATH named explicitly: given no path, SearchPathW also looks in the current folder, which
    // may be anyone's.
    const std::wstring path = Environment(L"PATH");
    wchar_t found[MAX_PATH];
    const DWORD n = path.empty() ? 0 : SearchPathW(path.c_str(), L"code.cmd", nullptr, MAX_PATH, found, nullptr);
    return n > 0 && n < MAX_PATH ? std::wstring(found) : std::wstring();
}

CliResult RunCli(const std::wstring& cli, const std::vector<std::wstring>& args, unsigned long timeoutMs) {
    CliResult r;
    wchar_t system[MAX_PATH];
    const UINT n = GetSystemDirectoryW(system, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return r;
    const std::wstring cmdExe = std::wstring(system) + L"\\cmd.exe";

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE outRead = nullptr, outWrite = nullptr;
    if (!CreatePipe(&outRead, &outWrite, &sa, 0)) return r;
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = outWrite;
    si.hStdError = outWrite;
    PROCESS_INFORMATION pi{};
    std::wstring line = CmdCommandLine(cmdExe, cli, args);
    // Suspended until it is in the job: cmd.exe is only the parent of the process doing the
    // work, and ending cmd alone on a timeout would leave that one running. The job does not
    // end with the app - an install under way when the app closes may as well finish.
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    const BOOL created = CreateProcessW(cmdExe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                        nullptr, system, &si, &pi);
    CloseHandle(outWrite);
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (!created) {
        CloseHandle(outRead);
        if (job) CloseHandle(job);
        return r;
    }
    r.started = true;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    // Read while waiting: a full pipe would block the process we are waiting for.
    std::thread reader([&] {
        char buffer[4096];
        DWORD got = 0;
        while (ReadFile(outRead, buffer, sizeof buffer, &got, nullptr) && got > 0) r.output.append(buffer, got);
    });
    if (WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_TIMEOUT) {
        r.timedOut = true;
        if (!job || !TerminateJobObject(job, 1)) TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    } else {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        r.exitCode = static_cast<int>(code);
    }
    reader.join();
    CloseHandle(outRead);
    CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    return r;
}

}  // namespace sqc::vscode
