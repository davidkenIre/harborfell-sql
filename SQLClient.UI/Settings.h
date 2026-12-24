#pragma once

// Per-user preferences in HKCU\Software\HarborfellSQL - the same key the installer's
// Start Menu shortcut component writes under, so one key holds everything this app owns.
// Saved connections live under its Connections subkey (ProfileStore, in SQLClient.Data). The app
// reads nothing from HKLM.

#include <windows.h>

#include <cstdint>
#include <string>

#include <vector>

#include "Code.h"
#include "TerminalProfiles.h"

enum class ThemeChoice { System = 0, Light = 1, Dark = 2 };

struct Settings {
    ThemeChoice theme = ThemeChoice::System;
    bool navExpanded = true;
    bool navMonitorOpen = true;   // the left menu's Monitor group shows its pages (issue #48)
    // The Connections page's tab: Connections or Instances (issue #75). Instances when nothing is
    // stored, as asked for: a first run has no connections to pick, and starts from the server.
    bool connectionsTabInstances = true;
    int monitorRefreshSeconds = 0; // the Monitor pages' auto-refresh; 0 = off (issue #48)
    bool monitorHideOwn = false;   // the Monitor pages leave out this app's own sessions (issue #56)
    int terminalScrollback = 10000;  // lines of history each terminal keeps (issue #39)
    int updateLevel = 0;  // which updates are offered: update::OfferLevel's number (issue #132)

    // Toad's defaults, deliberately: autocommit off, so a mistaken UPDATE can be rolled back,
    // and a fetch limit, so SELECT * on a big table does not pull it all into memory.
    bool autocommit = false;
    int fetchLimit = 1000;
    bool stopOnError = true;
    bool completeAsYouType = true;  // the completion list opens by itself after "." and two letters (issue #84)
    bool scriptTextOutput = true;  // Run script (F5) of several statements shows text, not grids (issue #104)
    bool serverOutput = true;  // Oracle's DBMS_OUTPUT after each statement, in Messages (issue #86)
    // The SQL formatter (issue #88), sqc::FormatOptions: case 0 upper, 1 lower, 2 as written.
    int formatKeywords = 0, formatIdentifiers = 2, formatIndent = 4;
    bool formatCommaFirst = false, formatBreakAndOr = true;
    bool confirmProduction = true;  // ask before a modifying statement on a Production connection

    float editorSplit = 0.45f;  // editor's share of the editor + results height
    bool treeVisible = true;
    bool connectionsExpanded = true;  // the open-connections panel: a list, or a strip of buttons
    float connectionsWidth = 220;  // the panels left of the editor, sized by dragging their right edge
    float treeWidth = 248;
    std::wstring lastProfile;   // connection id to offer first
    // The last sqlcmd server that reached sqlcmd's prompt, "user@server" or "server" (issue #109).
    std::wstring sqlcmdServer;
    // The last host typed for the SSH terminal, [user@]host[:port] (issue #113).
    std::wstring sshTerminalHost;
    std::wstring breakpoints;   // the debugger's, sqc::debug::SaveBreakpoints form (issue #50)
    std::wstring callValues;    // the Execute dialog's last values, sqc::call::SaveValues form (issue #51)
    std::wstring watches;       // the debugger's watch expressions, one a line (issue #52)

    // The Claude assistant (issues #13, #15). The API key is not here: it is DPAPI-encrypted
    // by ClaudeClient (SQLClient.Data), next to these values in the same key.
    // The dock on the right of the SQL editor (issue #27): the assistant and source control
    // share it as tabs, with one width and one shown/hidden state.
    // Debug is the debugger's panel, there only while a run is showing (issue #52). It is never
    // saved: while it shows, the dock is saved as it was before the run (beforeDebug*), so a
    // save mid-run - a watch added - does not leave the next start on the wrong tab.
    enum class DockTab { Assistant = 0, SourceControl = 1, Debug = 2 };
    DockTab beforeDebugTab = DockTab::Assistant;
    bool beforeDebugVisible = true;
    bool dockVisible = true;
    DockTab dockTab = DockTab::Assistant;
    float assistantWidth = 380;  // the dock's width; the name predates source control joining it
    int assistantModel = 0;   // assistant::ModelId index: 0 Opus 5.5, 1 Sonnet 5.5
    int assistantEffort = 1;  // assistant::EffortId index: low, medium, high
    // Git changes Claude asks for (issue #64): 0 asks every time; 1 commits, creates and switches
    // branches without asking but asks before push and pull; 2 never asks. Production always asks.
    int assistantGitApproval = 0;
    bool assistantNoticeShown = false;
    // Issue #105: 0 Claude (an API key), 1 GitHub Copilot (the user's own Copilot CLI). One at a
    // time, never both. Copilot's first-use notice is its own: what leaves the machine differs.
    int assistantProvider = 0;
    bool copilotNoticeShown = false;
    // Tokens used this calendar month (the API's usage figures), so Settings can say what the
    // assistant is costing. Month is yyyymm; a new month starts the counts again.
    int usageMonth = 0;
    uint64_t usageInput = 0, usageOutput = 0;
    void AddUsage(uint64_t input, uint64_t output);

    // Database code in git (issue #17): the file extensions each kind of object may have, per
    // engine, as the user typed them ("trg, sql"). Empty = the engine's defaults.
    // By EngineKind: MySQL, SQLite, Oracle, SQL Server (issue #114 added the fourth).
    static constexpr int kCodeEngines = 4;
    std::wstring codeExtensions[kCodeEngines][sqc::code::kKindCount];
    sqc::code::Extensions Extensions(sqc::EngineKind engine) const;

    // Terminal profiles the user added (issue #37), beside the built-in ones. Kept in a subkey,
    // TerminalProfiles\1, \2..., and saved on their own: Settings edits them a keystroke at a time.
    std::vector<sqc::term::Profile> terminalProfiles;
    void SaveTerminalProfiles() const;

    bool hasPlacement = false;
    RECT normalRect{};
    bool maximized = false;

    void Load();
    void Save() const;
};
