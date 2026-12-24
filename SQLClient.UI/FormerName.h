#pragma once

// The one-time move of a user's settings and data from where versions before 1.2 kept them,
// under the name Ironbark SQL, to Harborfell SQL's own (issue #136). Run first thing at
// startup, before anything reads settings, connections, tabs, history or the log folder. Does
// nothing once moved, or on a machine that never had the old name. Never throws; a failure
// leaves the old copy where it was, so the next start tries again.
//
// The same move as the rename from the app's first name (issue #60), whose code this is, with
// two changes: it also moves the log folder, and it follows the profile suffix (AppPaths.h), so
// a profile's settings move with the everyday ones.

#include <string>
#include <vector>

struct FormerNamePaths {
    std::wstring oldKey, newKey;  // under HKEY_CURRENT_USER
    struct Folder { std::wstring from, to; };
    std::vector<Folder> folders;  // absolute; each moved if it exists
};

// Where the app kept things before and keeps them now, for this run's profile.
FormerNamePaths RealFormerNamePaths();

// Moves what exists. Returns what it did or why it could not, for the log.
std::vector<std::wstring> MoveFromFormerName(const FormerNamePaths& paths);

// Whether anything is still under the old name, so the move has work to do.
bool FormerNameHasData(const FormerNamePaths& paths);

// Waits, up to timeoutMs in all, for copies of the old version - an exe under a folder named
// "Ironbark SQL" - to exit. Returns how many were still running at the end. Needed because a
// 1.1 copy that updates itself closes only after the installer finishes, and saves its tabs and
// settings under the old name as it closes; moving them before then would leave that last save
// behind. Not part of MoveFromFormerName, so the tests (on a machine where an old copy may be
// running) never wait.
int WaitForFormerCopies(unsigned timeoutMs);
