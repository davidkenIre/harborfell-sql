#pragma once

// A console program running under the Windows pseudo-console (ConPTY, issue #36): the process,
// the pipes to and from it, and a thread reading its output. The screen it draws is
// sqc::term::Screen's business; this only moves bytes.
//
// Threads: a reader blocks on the output pipe and a watcher on the process. Both post
// WM_APP_TERMINAL to the window with the terminal's id, at most one at a time (a flag, as the
// session's events do), and the UI thread takes what has arrived. They share only a small
// block held by shared_ptr, so a terminal closed while they are still unwinding is safe.

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

constexpr UINT WM_APP_TERMINAL = WM_APP + 6;  // wParam: the terminal's id; output or an exit to take

class TerminalSession {
public:
    // Starts commandLine in folder, in a pseudo-console cols x rows. Null with error set if it
    // could not (no ConPTY before Windows 10 1809, or the program was not found).
    static std::unique_ptr<TerminalSession> Start(const std::wstring& commandLine, const std::wstring& folder, int cols, int rows,
                                                  HWND notify, uint64_t id, std::wstring& error);
    // Ends the program if it is still running: closing the pseudo-console closes its console,
    // which ends what is attached to it, as closing a console window does.
    ~TerminalSession();
    TerminalSession(const TerminalSession&) = delete;
    TerminalSession& operator=(const TerminalSession&) = delete;

    std::string TakeOutput();        // what has arrived since the last call
    void Write(std::string_view bytes);  // keystrokes, as VT input
    void Resize(int cols, int rows);
    bool Exited(DWORD* code = nullptr) const;
    // After the program has exited: closes the pseudo-console, so the reader sees the end of
    // the output (ConPTY keeps the pipe open until then).
    void ClosePseudoConsole();

private:
    struct Shared {
        std::mutex lock;
        std::string output;
        std::atomic<bool> pending{false}, exited{false};
        std::atomic<DWORD> exitCode{0};
        std::atomic<HWND> notify{nullptr};  // cleared when the tab closes
        uint64_t id = 0;
        void Notify();
    };
    TerminalSession() = default;

    std::shared_ptr<Shared> shared_;
    void* pty_ = nullptr;  // HPCON
    HANDLE input_ = nullptr, process_ = nullptr;
};
