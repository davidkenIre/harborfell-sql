#pragma once

// VS Code's own command line, for offering the extension from Settings (issue #144). The app
// never downloads the extension itself: VS Code fetches it from the Marketplace, checks its
// signature and keeps it up to date.

#include <string>
#include <vector>

namespace sqc::vscode {

// code.cmd: the per-user install, then the one for all users, then PATH. Empty if none.
std::wstring FindCli();

struct CliResult {
    bool started = false;
    bool timedOut = false;
    int exitCode = -1;
    std::string output;  // stdout and stderr together
    bool Ok() const { return started && !timedOut && exitCode == 0; }
};

// Runs code.cmd hidden and waits, so never on the UI thread. Past timeoutMs it is ended, with
// everything it started.
CliResult RunCli(const std::wstring& cli, const std::vector<std::wstring>& args, unsigned long timeoutMs);

}  // namespace sqc::vscode
