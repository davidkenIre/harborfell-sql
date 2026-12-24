# Build and package

`Build\BuildAndPackage.ps1` produces a versioned release of Harborfell SQL.
It follows a release process proven on other desktop apps: test first, package only on success.

```powershell
.\Build\BuildAndPackage.ps1 -VersionMajor 0 -VersionMinor 1
.\Build\BuildAndPackage.ps1 -VersionMajor 0 -VersionMinor 1 -SkipArchive   # no MSI, no S: copy
```

## What it does, in order

1. **Pin Major/Minor** in `version.json`. If either one changes, `Build` resets
   to 0.
2. **Clean** by deleting `out\release`.
3. **Build and test** through `Build\Build.ps1 -Release`:
   - CMake configure, build and ctest on the `release` preset;
   - this is the run's one build that bumps the version, so `Build` goes up by
     one;
   - a failing test stops the script here, before anything is packaged.
4. **Capture the version** from `version.json`.
5. **Verify the exe**: `out\release\SQLClient.UI\SQLClient.UI.exe` must
   report that version (MediaManager issue #45).
6. **Build the MSI**: `dotnet build Installers\SQLClient.UI.Installer -c Release`,
   passing `-p:Version=<captured>` and `-p:SkipAppBuild=true`.
7. **Re-pin `version.json`.** This should be a no-op, and is kept as a tripwire.
8. **Archive**:
   - copy the MSI to
     `<ArchiveRoot>\<version>\Harborfell SQL.Installer.msi`;
   - write `<ArchiveRoot>\latest.json`, which holds
     `{"Version","File","Sha256"}`.

The first release of a new Major/Minor line is `x.y.1`, not `x.y.0`. Step 1
resets `Build` to 0 and step 3 then bumps it, the same as in the other repos.

## Differences from the .NET repos

- **The bump happens before the compile.** In the .NET repos the bump is an
  `AfterTargets="Build"` step. Here, `cmake\Version.cmake` bumps the number and
  then stamps `Version.h` from it. The exe and `version.json` therefore agree
  the moment a build finishes, and there is no N/N+1 window.
- **There is no harvest, and so no WIX0094.** The exe is self-contained because
  the CRT is linked statically. `Package.wxs` names that one file directly, so
  the first build on a clean clone works without the pre-publish dodge.
- **Building the installer on its own** (`dotnet build Installers\SQLClient.UI.Installer -c Release`)
  first runs `Build\Build.ps1 -Release -NoBump -SkipTests`. That builds the exe
  if needed, without moving the version.

## Installing

`msiexec /i "Harborfell SQL.Installer.msi" /quiet` does the following, with
no UAC prompt:

- installs per user to `%LOCALAPPDATA%\Programs\Harborfell SQL\` (issue
  #31: an exception to the house standard's Program Files, explained in
  `Package.wxs`);
- adds a shortcut to the user's own Start Menu;
- closes a running copy first (`util:CloseApplication`, five seconds' grace);
- upgrades any earlier version in place (`MajorUpgrade`).

Uninstall from Settings → Apps. Uninstalling leaves the user's settings in
`HKCU\Software\HarborfellSQL`, so a reinstall picks them up again.
