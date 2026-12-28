// Offering the VS Code extension (issue #144): reading VS Code's command line, and running a
// .cmd from an awkward folder. A stand-in code.cmd, so no VS Code and no Marketplace.

#include <windows.h>

#include <fstream>

#include "TestFramework.h"
#include "VsCode.h"
#include "VsCodeCli.h"

using namespace sqc::vscode;

TEST(VsCodeInstalledVersionReadsTheList) {
    CHECK(InstalledVersion("ms-python.python@2026.1.0\r\nharborfell.harborfell-sql@0.1.0\r\n") == L"0.1.0");
    CHECK(InstalledVersion("HarborFell.harborfell-sql@1.2.3") == L"1.2.3");  // the publisher's own spelling
    CHECK(InstalledVersion("(node:12) [DEP0169] DeprecationWarning: x\nharborfell.harborfell-sql@0.1.0\n") == L"0.1.0");
    CHECK(InstalledVersion("").empty());
    CHECK(InstalledVersion("harborfell.harborfell-sql-extras@9.9.9\nother.harborfell-sql@1.0.0\n").empty());
    CHECK(InstalledVersion("harborfell.harborfell-sql@\n").empty());
}

TEST(VsCodeInstallErrorIsTheLineThatSaysWhy) {
    // What VS Code printed while the extension was still being verified.
    CHECK(InstallError("Installing extensions...\n"
                       "(node:1) [DEP0169] DeprecationWarning: `url.parse()` has errors that cannot be fixed\n"
                       "(Use `Code --trace-deprecation ...` to show where the warning was created)\n"
                       "Extension 'harborfell.harborfell-sql' not found.\n"
                       "Make sure you use the full extension ID, including the publisher, e.g.: ms-dotnettools.csharp\n"
                       "Failed Installing Extensions: harborfell.harborfell-sql\n") ==
          L"Extension 'harborfell.harborfell-sql' not found.");
    CHECK(InstallError("something else\r\n") == L"something else");
    CHECK(InstallError("").empty());
}

namespace {

// A folder with a space and an &, which cmd.exe acts on when a path isn't quoted.
struct FakeCli {
    std::wstring folder, path;
    explicit FakeCli(const std::string& script) {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        folder = std::wstring(temp) + L"sqc vscode & test " + std::to_wstring(GetCurrentProcessId());
        CreateDirectoryW(folder.c_str(), nullptr);
        path = folder + L"\\code.cmd";
        std::ofstream(path.c_str(), std::ios::binary) << script;
    }
    ~FakeCli() {
        DeleteFileW(path.c_str());
        RemoveDirectoryW(folder.c_str());
    }
};

}  // namespace

TEST(VsCodeCliRunsFromAnAwkwardFolder) {
    const FakeCli cli("@echo off\r\necho args=%*\r\necho problem 1>&2\r\nexit /b 3\r\n");
    const CliResult r = RunCli(cli.path, {L"--install-extension", kExtensionId}, 20000);
    CHECK(r.started && !r.timedOut);
    CHECK_EQ(r.exitCode, 3);
    CHECK(!r.Ok());
    CHECK(r.output.find("args=--install-extension harborfell.harborfell-sql") != std::string::npos);
    CHECK(r.output.find("problem") != std::string::npos);  // stderr too
}

TEST(VsCodeCliTimeoutEndsWhatItStarted) {
    // ping is a child of cmd.exe holding the output pipe: were it left running, reading would
    // wait for its 20 seconds.
    const FakeCli cli("@echo off\r\n%SystemRoot%\\System32\\ping.exe -n 20 127.0.0.1\r\n");
    const ULONGLONG start = GetTickCount64();
    const CliResult r = RunCli(cli.path, {}, 1000);
    CHECK(r.started && r.timedOut && !r.Ok());
    CHECK(GetTickCount64() - start < 10000);
}
