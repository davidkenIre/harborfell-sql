#pragma once

// The update check: reading the release manifest BuildAndPackage.ps1 writes next to the
// archived installers, and deciding whether it names a newer version than the one running.
//
// Ported from a proven C# update checker rather than re-derived, so latest.json is read the
// way the release script writes it. Pure parsing and comparison - no file IO, no Win32 -
// so the tests drive it with literal manifests; the UI does the reading (SelfUpdate.cpp).

#include <optional>
#include <string>
#include <string_view>

namespace sqc::update {

// Where the update check looks (issue #102): the website, whose build writes latest.json for its
// newest release. It used to be the release share on the build network - a path every public
// copy carried, and one no copy outside that network could reach. A constant, as in Accounts:
// the address is fixed by convention, not something that varies per machine. A folder holding
// a latest.json can still be named instead, for testing (SQC_UPDATE_ROOT, SelfUpdate.cpp).
inline constexpr wchar_t kUpdateSite[] = L"https://harborfell.com/";

// latest.json: {"Version":"1.0.1","File":"files/1.0.1/HarborfellSQL-1.0.1.msi","Sha256":"..."}.
// File is relative to where latest.json was found (the site, or the folder), forward slashes.
struct Manifest {
    std::wstring version;
    std::wstring file;
    std::wstring sha256;  // lower-case hex; empty when the manifest carries none
};

// nullopt for anything that cannot be trusted to name a version: not JSON (a manifest caught
// mid-write by a concurrent release), not an object, or no Version.
std::optional<Manifest> ParseManifest(std::string_view utf8);

// Major.Minor.Build compared field by field, so 0.2.0 is newer than 0.1.99 (a string
// comparison gets that backwards). A trailing fourth field - FileVersion's ".0" - is allowed.
// False when either side does not parse: an unreadable version is never "an update".
bool IsNewer(std::wstring_view candidate, std::wstring_view installed);

// Which updates to be told about (issue #132), by the part of the version that went up. Saved
// as its number, so the order is fixed.
enum class OfferLevel {
    EveryBuild = 0,     // any newer version: 1.1.1 to 1.1.2 (the default, as before)
    MinorAndMajor = 1,  // Major or Minor went up: 1.1.x to 1.2.0
    MajorOnly = 2,      // Major went up: 1.x to 2.0
    Never = 3,          // nothing; the app does not even look (SelfUpdate.cpp)
};

// Whether candidate is an update worth offering at level. A build held back this way is still
// offered once a later one passes: with MinorAndMajor, 1.1.3 sees nothing in 1.1.5, but is
// offered 1.2.0 when it is out, since that is what the manifest names then.
bool ShouldOffer(std::wstring_view candidate, std::wstring_view installed, OfferLevel level);

// The manifest's File joined onto the archive root as a backslash-only path. Splitting on '/'
// first, as Accounts learned: gluing "0.1.3/x.msi" on with one backslash gives a mixed path.
std::wstring InstallerPath(std::wstring_view root, std::wstring_view file);

// The manifest's File as a URL on site (which ends in '/'). Empty when File could lead anywhere
// but a file under site - absolute, a scheme or host of its own, "..", a backslash, a query -
// so a tampered or mistaken manifest can't send the download to another server.
std::wstring InstallerUrl(std::wstring_view site, std::wstring_view file);

}  // namespace sqc::update
