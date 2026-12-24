#include "CopilotClient.h"

#include <windows.h>

#include <deque>
#include <mutex>
#include <thread>

#include "Text.h"

namespace sqc {

namespace {

// Windows' own rule for one argument (CommandLineToArgvW's): quotes around anything with a
// space, tab or quote, backslashes doubled only before a quote.
std::wstring QuoteArgument(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : a) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') out.append(slashes * 2 + 1, L'\\');
        else out.append(slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

bool IsFile(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

std::wstring FindCopilot() {
    wchar_t local[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        const std::wstring p = std::wstring(local) + L"\\GitHubCopilotCLI\\copilot.exe";
        if (IsFile(p)) return p;
    }
    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, L"copilot.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    return {};
}

struct CopilotProcess::State {
    std::mutex m;
    std::deque<std::string> lines;
    std::string err;  // the last few KB of stderr
    bool outDone = false, errDone = false;
    DWORD exitCode = 0;
    std::function<void()> notify;
    HANDLE process = nullptr, job = nullptr, in = nullptr;
};

CopilotProcess::CopilotProcess(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& folder,
                               std::function<void()> notify)
    : state_(std::make_shared<State>()) {
    state_->notify = std::move(notify);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr, errRead = nullptr, errWrite = nullptr;
    if (!CreatePipe(&inRead, &inWrite, &sa, 0) || !CreatePipe(&outRead, &outWrite, &sa, 0) || !CreatePipe(&errRead, &errWrite, &sa, 0)) {
        startError_ = L"Couldn't create the pipes to talk to Copilot.";
        for (HANDLE h : {inRead, inWrite, outRead, outWrite, errRead, errWrite})
            if (h) CloseHandle(h);
        return;
    }
    // The app's ends stay out of the child.
    SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    // Only the three pipe ends are inherited, not every inheritable handle the app has open.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> attrBuffer(size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
    HANDLE inherit[] = {inRead, outWrite, errWrite};
    const bool listed = InitializeProcThreadAttributeList(attrs, 1, 0, &size) &&
                        UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = inRead;
    si.StartupInfo.hStdOutput = outWrite;
    si.StartupInfo.hStdError = errWrite;
    si.lpAttributeList = listed ? attrs : nullptr;

    std::wstring cmd = QuoteArgument(exe);
    for (const auto& a : args) cmd += L" " + QuoteArgument(a);
    PROCESS_INFORMATION pi{};
    // Suspended until it is in the job, so nothing it starts can escape the job.
    const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT |
                                       (listed ? EXTENDED_STARTUPINFO_PRESENT : 0),
                                   nullptr, folder.empty() ? nullptr : folder.c_str(), &si.StartupInfo, &pi);
    const DWORD createError = GetLastError();
    if (listed) DeleteProcThreadAttributeList(attrs);
    CloseHandle(inRead);
    CloseHandle(outWrite);
    CloseHandle(errWrite);
    if (!ok) {
        startError_ = L"Couldn't start the GitHub Copilot CLI (" + exe + L"): Windows error " + std::to_wstring(createError) + L".";
        CloseHandle(inWrite);
        CloseHandle(outRead);
        CloseHandle(errRead);
        return;
    }
    state_->job = CreateJobObjectW(nullptr, nullptr);
    if (state_->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(state_->job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        AssignProcessToJobObject(state_->job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    state_->process = pi.hProcess;
    state_->in = inWrite;

    auto s = state_;
    std::thread([s, outRead] {
        std::string pending;
        char buffer[65536];
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(outRead, buffer, sizeof buffer, &got, nullptr) || got == 0) break;
            pending.append(buffer, got);
            bool any = false;
            {
                std::lock_guard<std::mutex> lock(s->m);
                size_t nl;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    std::string line = pending.substr(0, nl);
                    pending.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.find_first_not_of(" \t") == std::string::npos) continue;
                    s->lines.push_back(std::move(line));
                    any = true;
                }
            }
            if (any && s->notify) s->notify();
        }
        CloseHandle(outRead);
        WaitForSingleObject(s->process, 5000);
        {
            std::lock_guard<std::mutex> lock(s->m);
            GetExitCodeProcess(s->process, &s->exitCode);
            s->outDone = true;
        }
        if (s->notify) s->notify();
    }).detach();
    std::thread([s, errRead] {
        char buffer[4096];
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(errRead, buffer, sizeof buffer, &got, nullptr) || got == 0) break;
            std::lock_guard<std::mutex> lock(s->m);
            s->err.append(buffer, got);
            if (s->err.size() > 4096) s->err.erase(0, s->err.size() - 4096);
        }
        CloseHandle(errRead);
        std::lock_guard<std::mutex> lock(s->m);
        s->errDone = true;
    }).detach();
}

CopilotProcess::~CopilotProcess() {
    std::lock_guard<std::mutex> lock(state_->m);
    state_->notify = nullptr;  // the window may be gone by the time the readers finish
    if (state_->in) CloseHandle(state_->in);
    state_->in = nullptr;
    // Closing the job ends Copilot and everything it started (the MCP helper); the readers
    // then see their pipes break and finish on their own.
    if (state_->job) CloseHandle(state_->job);
    else if (state_->process) TerminateProcess(state_->process, 1);
    state_->job = nullptr;
}

bool CopilotProcess::Started() const { return state_->process != nullptr; }

void CopilotProcess::Send(const std::string& line) {
    HANDLE in;
    {
        std::lock_guard<std::mutex> lock(state_->m);
        in = state_->in;
    }
    if (!in) return;
    const std::string data = line + "\n";
    DWORD wrote = 0;
    WriteFile(in, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr);
}

bool CopilotProcess::Take(std::vector<std::string>& lines, std::wstring& exit) {
    std::lock_guard<std::mutex> lock(state_->m);
    while (!state_->lines.empty()) {
        lines.push_back(std::move(state_->lines.front()));
        state_->lines.pop_front();
    }
    if (!state_->outDone) return false;
    std::string tail = state_->err;
    while (!tail.empty() && (tail.back() == '\n' || tail.back() == '\r' || tail.back() == ' ')) tail.pop_back();
    const size_t cut = tail.rfind('\n');
    if (cut != std::string::npos) tail = tail.substr(cut + 1);  // its last line says most
    exit = L"exit code " + std::to_wstring(state_->exitCode) + (tail.empty() ? L"" : L": " + Widen(tail));
    return true;
}

}  // namespace sqc
