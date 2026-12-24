#include "TerminalSession.h"

#include <algorithm>
#include <thread>
#include <vector>

#include "FileLog.h"

namespace {

// ConPTY is looked up at run time rather than linked: its declarations in the SDK are behind
// NTDDI_VERSION >= Windows 10 1809, which this build's _WIN32_WINNT does not imply, and looking
// it up lets an older Windows say "not available" instead of failing to start the app at all.
using CreatePseudoConsoleFn = HRESULT(WINAPI*)(COORD, HANDLE, HANDLE, DWORD, void**);
using ResizePseudoConsoleFn = HRESULT(WINAPI*)(void*, COORD);
using ClosePseudoConsoleFn = void(WINAPI*)(void*);

struct Api {
    CreatePseudoConsoleFn create = nullptr;
    ResizePseudoConsoleFn resize = nullptr;
    ClosePseudoConsoleFn close = nullptr;
};

const Api& ConPty() {
    static const Api api = [] {
        Api a;
        if (HMODULE k = GetModuleHandleW(L"kernel32.dll")) {
            a.create = reinterpret_cast<CreatePseudoConsoleFn>(GetProcAddress(k, "CreatePseudoConsole"));
            a.resize = reinterpret_cast<ResizePseudoConsoleFn>(GetProcAddress(k, "ResizePseudoConsole"));
            a.close = reinterpret_cast<ClosePseudoConsoleFn>(GetProcAddress(k, "ClosePseudoConsole"));
        }
        return a;
    }();
    return api;
}

constexpr DWORD_PTR kAttributePseudoConsole = 0x00020016;  // PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE

COORD Size(int cols, int rows) {
    return {static_cast<SHORT>(std::max(1, std::min(cols, 32767))), static_cast<SHORT>(std::max(1, std::min(rows, 32767)))};
}

}  // namespace

void TerminalSession::Shared::Notify() {
    const HWND hwnd = notify.load();
    if (hwnd && !pending.exchange(true)) PostMessageW(hwnd, WM_APP_TERMINAL, static_cast<WPARAM>(id), 0);
}

std::unique_ptr<TerminalSession> TerminalSession::Start(const std::wstring& commandLine, const std::wstring& folder, int cols,
                                                        int rows, HWND notify, uint64_t id, std::wstring& error) {
    const Api& api = ConPty();
    if (!api.create || !api.resize || !api.close) {
        error = L"The terminal needs the Windows pseudo-console, which came with Windows 10 version 1809.";
        return nullptr;
    }
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
    if (!CreatePipe(&inRead, &inWrite, nullptr, 0) || !CreatePipe(&outRead, &outWrite, nullptr, 0)) {
        error = L"Could not create the terminal's pipes.";
        for (HANDLE h : {inRead, inWrite, outRead, outWrite})
            if (h) CloseHandle(h);
        return nullptr;
    }
    void* pty = nullptr;
    const HRESULT hr = api.create(Size(cols, rows), inRead, outWrite, 0, &pty);
    // The pseudo-console holds its own duplicates of these ends; ours would keep the pipes open
    // after it closes, and the reader would never see the end.
    CloseHandle(inRead);
    CloseHandle(outWrite);
    if (FAILED(hr)) {
        CloseHandle(inWrite);
        CloseHandle(outRead);
        error = L"Could not create the pseudo-console (error " + std::to_wstring(hr) + L").";
        return nullptr;
    }

    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<unsigned char> attrBuffer(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    // Without this the child would inherit the app's (absent) standard handles instead of the
    // pseudo-console's, and some programs then write nowhere.
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = commandLine;  // CreateProcessW may write to it
    const bool ok = InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) &&
                    UpdateProcThreadAttribute(attrs, 0, kAttributePseudoConsole, pty, sizeof(pty), nullptr, nullptr) &&
                    CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                   folder.empty() ? nullptr : folder.c_str(), &si.StartupInfo, &pi);
    const DWORD lastError = GetLastError();
    DeleteProcThreadAttributeList(attrs);
    if (!ok) {
        api.close(pty);
        CloseHandle(inWrite);
        CloseHandle(outRead);
        error = L"Could not start " + commandLine + L" (error " + std::to_wstring(lastError) + L").";
        return nullptr;
    }
    CloseHandle(pi.hThread);

    std::unique_ptr<TerminalSession> s(new TerminalSession());
    s->shared_ = std::make_shared<Shared>();
    s->shared_->notify = notify;
    s->shared_->id = id;
    s->pty_ = pty;
    s->input_ = inWrite;
    s->process_ = pi.hProcess;

    // The reader owns outRead and closes it when the output ends.
    std::thread([shared = s->shared_, outRead] {
        char buffer[16384];
        DWORD n = 0;
        while (ReadFile(outRead, buffer, sizeof(buffer), &n, nullptr) && n > 0) {
            {
                std::lock_guard<std::mutex> g(shared->lock);
                shared->output.append(buffer, n);
            }
            shared->Notify();
        }
        CloseHandle(outRead);
    }).detach();
    // The watcher waits on its own handle to the process, so closing ours never races it.
    HANDLE watch = nullptr;
    DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &watch, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                    FALSE, 0);
    if (watch) {
        std::thread([shared = s->shared_, watch] {
            WaitForSingleObject(watch, INFINITE);
            DWORD code = 0;
            GetExitCodeProcess(watch, &code);
            CloseHandle(watch);
            shared->exitCode = code;
            shared->exited = true;
            shared->Notify();
        }).detach();
    }
    FileLog::Write(L"Terminal %llu started: %s", static_cast<unsigned long long>(id), commandLine.c_str());
    return s;
}

TerminalSession::~TerminalSession() {
    if (shared_) shared_->notify = nullptr;  // nothing more to tell a window about a closed tab
    const bool running = !Exited();
    ClosePseudoConsole();
    if (process_) {
        // Closing the console ends a shell; a program that ignores it is ended here, rather than
        // left running unseen with no console.
        if (running && WaitForSingleObject(process_, 1000) == WAIT_TIMEOUT) TerminateProcess(process_, 1);
        CloseHandle(process_);
    }
    if (input_) CloseHandle(input_);
}

void TerminalSession::ClosePseudoConsole() {
    if (pty_) {
        ConPty().close(pty_);
        pty_ = nullptr;
    }
}

std::string TerminalSession::TakeOutput() {
    shared_->pending = false;  // before taking, so output arriving now posts again
    std::lock_guard<std::mutex> g(shared_->lock);
    std::string out;
    out.swap(shared_->output);
    return out;
}

void TerminalSession::Write(std::string_view bytes) {
    if (!input_ || bytes.empty() || Exited()) return;
    DWORD written = 0;
    WriteFile(input_, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
}

void TerminalSession::Resize(int cols, int rows) {
    if (pty_) ConPty().resize(pty_, Size(cols, rows));
}

bool TerminalSession::Exited(DWORD* code) const {
    const bool e = shared_->exited;
    if (e && code) *code = shared_->exitCode;
    return e;
}
