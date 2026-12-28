#include "VsCodeOffer.h"

#include <thread>

#include "App.h"
#include "FileLog.h"
#include "Text.h"
#include "VsCode.h"
#include "VsCodeCli.h"

// Settings > About > VS Code extension (issue #144). Both calls run VS Code's command line on a
// thread and come back through WM_APP_CALLBACK, as the update check does.

namespace {

void PostToApp(HWND hwnd, std::function<void(App&)> then) {
    auto* posted = new std::function<void()>([hwnd, then = std::move(then)] {
        if (auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) then(*app);
    });
    if (!PostMessageW(hwnd, WM_APP_CALLBACK, 0, reinterpret_cast<LPARAM>(posted))) delete posted;
}

struct Installed {
    bool known = false;  // false: VS Code didn't answer
    std::wstring version;
};

Installed AskInstalled(const std::wstring& cli) {
    const auto r = sqc::vscode::RunCli(cli, {L"--list-extensions", L"--show-versions"}, 30000);
    return {r.Ok(), r.Ok() ? sqc::vscode::InstalledVersion(r.output) : std::wstring()};
}

}  // namespace

void App::CheckVsCode() {
    if (vsCode.busy != VsCodeOffer::Busy::No) return;
    vsCode.cli = sqc::vscode::FindCli();
    vsCode.error.clear();
    if (vsCode.cli.empty()) {
        vsCode.version.clear();
        vsCode.checked = true;
        return;
    }
    vsCode.busy = VsCodeOffer::Busy::Checking;
    std::thread([hwnd = hwnd_, cli = vsCode.cli] {
        const Installed found = AskInstalled(cli);
        PostToApp(hwnd, [found](App& app) {
            app.vsCode.busy = VsCodeOffer::Busy::No;
            app.vsCode.checked = true;
            app.vsCode.version = found.version;
            // Still offered: installing what is already there does no harm.
            if (!found.known) FileLog::Write(L"VS Code: couldn't list its extensions");
            app.Invalidate();
        });
    }).detach();
}

void App::InstallVsCodeExtension() {
    if (vsCode.busy != VsCodeOffer::Busy::No || vsCode.cli.empty()) return;
    vsCode.busy = VsCodeOffer::Busy::Installing;
    vsCode.error.clear();
    FileLog::Write(L"VS Code: installing the extension with %s", vsCode.cli.c_str());
    Invalidate();
    std::thread([hwnd = hwnd_, cli = vsCode.cli] {
        const auto r = sqc::vscode::RunCli(cli, {L"--install-extension", sqc::vscode::kExtensionId}, 180000);
        // Asked again rather than trusting the exit code: the row then names the version that
        // is really there.
        const Installed found = r.Ok() ? AskInstalled(cli) : Installed{};
        std::wstring error;
        if (!r.started) error = L"VS Code's command line didn't start.";
        else if (r.timedOut) error = L"VS Code didn't finish in 3 minutes and was stopped.";
        else if (r.exitCode != 0 || (found.known && found.version.empty())) {
            error = sqc::vscode::InstallError(r.output);
            if (error.empty()) error = L"VS Code gave no reason (exit code " + std::to_wstring(r.exitCode) + L").";
        }
        PostToApp(hwnd, [error, found](App& app) {
            app.vsCode.busy = VsCodeOffer::Busy::No;
            app.vsCode.error = error;
            app.vsCode.version = found.version;
            app.vsCode.justInstalled = error.empty();
            FileLog::Write(error.empty() ? L"VS Code: extension installed %s" : L"VS Code: extension not installed: %s",
                           error.empty() ? found.version.c_str() : error.c_str());
            app.Invalidate();
        });
    }).detach();
}
