#pragma once

// The GitHub Copilot CLI as a child process speaking ACP (issue #105; the protocol is Core's
// Copilot.h). Like ClaudeRequest, it never calls the UI: lines from Copilot are queued and
// notify posts a window message; the UI drains them on its own thread with Take.

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sqc {

// The user's own Copilot CLI, never one bundled with the app: GitHub's terms for
// redistributing it weren't checked, and the user's install is the one they signed in with.
// winget's (and the MSI's) per-user folder first, then copilot.exe on PATH. Empty if neither.
// npm's install is a copilot.cmd wrapper, which isn't used: driving a .cmd means cmd.exe
// parsing the command line, and the tool list on it is long.
std::wstring FindCopilot();

class CopilotProcess {
public:
    // Starts exe with args in folder, hidden, in a job object that ends it (and the MCP helper
    // it starts) when this is destroyed or the app exits. Check Started().
    CopilotProcess(const std::wstring& exe, const std::vector<std::wstring>& args, const std::wstring& folder,
                   std::function<void()> notify);
    ~CopilotProcess();
    CopilotProcess(const CopilotProcess&) = delete;
    CopilotProcess& operator=(const CopilotProcess&) = delete;

    bool Started() const;
    const std::wstring& StartError() const { return startError_; }

    // One message, a newline added. Messages are small, so a write never waits long.
    void Send(const std::string& line);
    // Moves the waiting lines into `lines`. True once Copilot has exited and every line has
    // been taken; then `exit` says how it ended (its exit code and the last of its stderr).
    bool Take(std::vector<std::string>& lines, std::wstring& exit);

private:
    struct State;
    std::shared_ptr<State> state_;
    std::wstring startError_;
};

}  // namespace sqc
