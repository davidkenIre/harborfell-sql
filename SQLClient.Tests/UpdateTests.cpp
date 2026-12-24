// The startup update check: reading latest.json and deciding whether it names a newer
// version. No share, no installer - literal manifests, as Accounts' UpdateCheckerTests do.

#include "TestFramework.h"
#include "Update.h"

using namespace sqc::update;

TEST(UpdateManifestReadsWhatTheReleaseScriptWrites) {
    const auto m = ParseManifest(
        R"({"Version":"0.1.3","File":"0.1.3/Harborfell SQL.Installer.msi","Sha256":"01ABB768"})");
    CHECK(m && m->version == L"0.1.3" && m->file == L"0.1.3/Harborfell SQL.Installer.msi");
    CHECK(m && m->sha256 == L"01abb768");  // compared against a lower-case hash of the copy
    // A manifest caught mid-write, or one without a usable version, names nothing.
    CHECK(!ParseManifest(R"({"Version":"0.1.3","File":"0.1)"));
    CHECK(!ParseManifest(R"({"File":"x.msi"})"));
    CHECK(!ParseManifest(R"({"Version":"latest"})"));
    CHECK(!ParseManifest(R"(["0.1.3"])"));
    CHECK(!ParseManifest(""));
}

TEST(UpdateVersionsCompareFieldByField) {
    CHECK(IsNewer(L"0.1.4", L"0.1.3"));
    CHECK(IsNewer(L"0.2.0", L"0.1.99"));   // a string comparison gets this one backwards
    CHECK(IsNewer(L"0.1.10", L"0.1.9"));
    CHECK(IsNewer(L"1.0.0", L"0.9.9"));
    CHECK(!IsNewer(L"0.1.3", L"0.1.3"));
    CHECK(!IsNewer(L"0.1.2", L"0.1.3"));   // never offer a downgrade
    CHECK(!IsNewer(L"0.1.3.0", L"0.1.3"));  // FileVersion's trailing .0 is the same version
    CHECK(!IsNewer(L"0.1", L"0.0.1"));      // version.json always has three fields
    CHECK(!IsNewer(L"0.1.x", L"0.1.3"));
    CHECK(!IsNewer(L"0.1.4", L""));
}

TEST(UpdateInstallerPathIsBackslashOnly) {
    CHECK(InstallerPath(L"D:\\Releases\\HarborfellSQL", L"0.1.3/Harborfell SQL.Installer.msi") ==
          L"D:\\Releases\\HarborfellSQL\\0.1.3\\Harborfell SQL.Installer.msi");
    CHECK(InstallerPath(L"D:\\root\\", L"/a//b.msi") == L"D:\\root\\a\\b.msi");
}

// Issue #102: the manifest comes over the internet now, so its File must not be able to point
// the download anywhere but a file on the site.
TEST(UpdateInstallerUrlStaysOnTheSite) {
    const wchar_t* site = L"https://harborfell.com/";
    CHECK(InstallerUrl(site, L"files/1.0.1/HarborfellSQL-1.0.1.msi") ==
          L"https://harborfell.com/files/1.0.1/HarborfellSQL-1.0.1.msi");
    CHECK(InstallerUrl(site, L"https://elsewhere.example/x.msi").empty());
    CHECK(InstallerUrl(site, L"//elsewhere.example/x.msi").empty());
    CHECK(InstallerUrl(site, L"/files/x.msi").empty());
    CHECK(InstallerUrl(site, L"files/../../x.msi").empty());
    CHECK(InstallerUrl(site, L"files\\x.msi").empty());
    CHECK(InstallerUrl(site, L"files/x.msi?y=1").empty());
    CHECK(InstallerUrl(site, L"files/x%2e.msi").empty());
    CHECK(InstallerUrl(site, L"files//x.msi").empty());
    CHECK(InstallerUrl(site, L"").empty());
    CHECK(InstallerUrl(L"https://harborfell.com", L"x.msi").empty());  // site must end in '/'
}

// Issue #132: which updates are offered, by the part of the version that went up.
TEST(UpdateOfferLevelsSayWhichUpdatesAreOffered) {
    CHECK(ShouldOffer(L"1.1.4", L"1.1.3", OfferLevel::EveryBuild));
    CHECK(!ShouldOffer(L"1.1.4", L"1.1.3", OfferLevel::MinorAndMajor));  // a build within 1.1
    CHECK(ShouldOffer(L"1.2.0", L"1.1.9", OfferLevel::MinorAndMajor));
    CHECK(ShouldOffer(L"2.0.1", L"1.9.9", OfferLevel::MinorAndMajor));
    CHECK(!ShouldOffer(L"1.2.0", L"1.1.9", OfferLevel::MajorOnly));
    CHECK(ShouldOffer(L"2.0.0", L"1.9.9", OfferLevel::MajorOnly));
    CHECK(!ShouldOffer(L"9.0.0", L"1.0.0", OfferLevel::Never));
    // Never a downgrade, at any level: 2.0.0 to 1.5.0 has a smaller Major but a larger Minor.
    CHECK(!ShouldOffer(L"1.5.0", L"2.0.0", OfferLevel::MinorAndMajor));
    CHECK(!ShouldOffer(L"1.1.3", L"1.1.3", OfferLevel::EveryBuild));
    CHECK(!ShouldOffer(L"x", L"1.1.3", OfferLevel::EveryBuild));
}