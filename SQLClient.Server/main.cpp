// SQLClient.Server.exe: the stdio end of Server.h (issue #142). Started by the VS Code
// extension, one process per window, and ends when the extension closes its stdin - which
// also happens when VS Code is killed, so no server is ever left behind.

#include <windows.h>

#include <algorithm>
#include <memory>
#include <string>

#include "Server.h"
#include "SshTunnel.h"

namespace {

// A tab's whole text comes in one line; this only stops a client that sends no newline at all
// from taking all the memory.
constexpr size_t kMaxMessage = 256u << 20;

bool WriteAll(HANDLE out, const std::string& s) {
    size_t at = 0;
    while (at < s.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(s.size() - at, 1u << 20));
        if (!WriteFile(out, s.data() + at, want, &wrote, nullptr) || wrote == 0) return false;
        at += wrote;
    }
    return true;
}

}  // namespace

int main() {
    // Issue #94: ssh.exe runs this exe as its SSH_ASKPASS for a tunnel's password.
    if (int code = 0; sqc::RunSshAskpassIfAsked(code)) return code;

    // Files of its own (the SSH tunnel's known_hosts), apart from the desktop app's: a settings
    // profile (issue #131). Set here rather than by the extension, so it can't be left out.
    SetEnvironmentVariableW(L"HARBORFELL_SQL_PROFILE", L"vscode");

    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) return 2;

    int code = 0;
    {
        sqc::server::Server server([out](const std::string& line) { WriteAll(out, line + "\n"); });
        std::string pending;
        size_t searched = 0;  // no newline before here: a long line is not searched again per read
        auto buffer = std::make_unique<char[]>(65536);
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(in, buffer.get(), 65536, &got, nullptr) || got == 0) break;
            pending.append(buffer.get(), got);
            size_t start = 0, nl;
            while ((nl = pending.find('\n', std::max(start, searched))) != std::string::npos) {
                std::string line = pending.substr(start, nl - start);
                start = nl + 1;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty()) server.Handle(line);
            }
            pending.erase(0, start);
            searched = pending.size();
            if (pending.size() > kMaxMessage) {
                code = 3;
                break;
            }
        }
    }
    // Not `return`: a session that would not close in time still has threads, and the CRT's
    // teardown under them is how a clean exit turns into a crash report.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    return code;
}
