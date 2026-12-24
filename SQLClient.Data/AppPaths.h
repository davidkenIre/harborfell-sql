#pragma once

// Where the app keeps what it keeps, in one place (issue #131).
//
// HARBORFELL_SQL_PROFILE=<name> in the environment runs the app against a separate set of
// settings: HKCU\Software\HarborfellSQL-<name>, %LOCALAPPDATA%\HarborfellSQL-<name> and
// %ProgramData%\HarborfellSQL-<name>. Without it, or with a name that is not letters, digits
// and dashes, everything is where it always was.
//
// Why: the website's screenshots need a copy showing only demo connections, taken while the
// everyday copy runs. Swapping the everyday registry key and tabs folder from under a running
// copy would lose whatever it saved in the meantime. Screen tests had been backing up and
// restoring that key around every run; a profile makes that unnecessary.
//
// Read once, at first use: a profile cannot change while the app runs.

#include <string>

namespace sqc {

// "" or "-<name>".
const std::wstring& ProfileSuffix();
// Software\HarborfellSQL[-name], under HKEY_CURRENT_USER.
std::wstring SettingsKey();
// %LOCALAPPDATA%\HarborfellSQL[-name], created if missing; empty if there is no such folder.
std::wstring LocalDataFolder();
// %ProgramData%\HarborfellSQL[-name], not created (the log makes it when it first writes).
std::wstring SharedDataFolder();
// The profile's name for a caption, or empty for the everyday settings.
std::wstring ProfileName();
// A name as HARBORFELL_SQL_PROFILE accepts it: 1 to 32 letters, digits and dashes.
bool ValidProfileName(const std::wstring& name);

}  // namespace sqc
