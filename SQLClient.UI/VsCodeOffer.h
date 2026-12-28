#pragma once

#include <string>

// What Settings > About knows about VS Code and the extension (issue #144). Read and written on
// the UI thread only.
struct VsCodeOffer {
    enum class Busy { No, Checking, Installing };
    Busy busy = Busy::No;
    bool checked = false;        // false until the first answer
    bool justInstalled = false;  // by the button, in this run of the app
    std::wstring cli;            // code.cmd; empty: VS Code not found
    std::wstring version;        // the extension's; empty: not installed
    std::wstring error;          // why the last install failed
};
