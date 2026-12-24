<#
.SYNOPSIS
    Builds, tests, and publishes a versioned Harborfell SQL installer.

.DESCRIPTION
    The usual release order: pin Major/Minor, clean, build and test (a failing test stops the
    run before anything is packaged), capture the version, build the MSI, re-pin
    version.json, archive the MSI to <ArchiveRoot>\<version>\ and write latest.json
    beside it.

    What differs is only what C++ forces:

    - "clean" is deleting out\release, and "test" is configure + build + ctest on the
      release preset (Build\Build.ps1 does those; it imports the MSVC environment).
    - The build-number bump runs BEFORE the UI compiles, not after (cmake\Version.cmake
      explains why), so the number the build step leaves in version.json is the number
      the exe was stamped with. It is still captured after the test step, as in the .NET
      repos, which is the point of the ordering: one bumping build per run, and every
      build after the capture is -NoBump.
    - There is no harvest, so no pre-publish to dodge WIX0094 (see the wixproj).

.PARAMETER VersionMajor
    Major version to pin in version.json. Changing it resets Build to 0: a new major
    line starts its build count over. The bumping build below then makes the first
    release of a new line x.y.1, as in the other repos.

.PARAMETER VersionMinor
    Minor version to pin in version.json. Changing it resets Build to 0, as above.

.PARAMETER VersionBuild
    Optional: the exact Build number this release ships as. Without it, a new line starts at
    x.y.1 (above). With it, version.json is set one below so the run's single bump lands on
    it - added for 1.0.0, a first major release that should not be 1.0.1.

.PARAMETER ReleaseTitle
    The heading of a new Major.Minor version on the website's downloads page, e.g. "Code
    completion". Needed only for the first build of a new Major or Minor; ignored otherwise.

.PARAMETER ReleaseHighlights
    What this build adds that users would notice, one sentence each. They join the features
    listed under its Major.Minor version on the downloads page. Leave out for a build of fixes.

.PARAMETER WebsiteRepo
    The website repo's local clone. Default: harborfell.com beside this repo.

.PARAMETER ArchiveRoot
    Where each release's MSI is kept, one folder per version, with latest.json beside them.
    Default: the folder named in %APPDATA%\HarborfellSQL-Release\archive-root.txt, the same
    private folder as the release guard's deny list (issue #134: the source is public, and
    the owner's share path is not written into it); without that file, out\archive.

.PARAMETER SkipArchive
    Build and test, but skip the MSI and the archive copy and manifest. Useful with no
    archive folder reachable or no WiX restored.

.EXAMPLE
    .\Build\BuildAndPackage.ps1 -VersionMajor 0 -VersionMinor 1

.EXAMPLE
    # Local verification only - no installer, no archive copy.
    .\Build\BuildAndPackage.ps1 -VersionMajor 0 -VersionMinor 1 -SkipArchive
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [int]$VersionMajor,

    [Parameter(Mandatory = $true)]
    [int]$VersionMinor,

    [int]$VersionBuild = -1,

    [string]$ArchiveRoot = "",

    [switch]$SkipArchive,

    # Issue #100: the website, which lists one row per Major.Minor (harborfell.com issue #1).
    # Every build is published; a title is needed only to start a new Major.Minor.
    [string]$ReleaseTitle,
    [string[]]$ReleaseHighlights = @(),
    [string]$WebsiteRepo = (Join-Path (Split-Path $PSScriptRoot -Parent) "..\harborfell.com"),

    # Issue #60: further update roots that get the same installer and latest.json - e.g. the
    # update share used before the rename, so copies still reading it find this release.
    # Given on the command line, not written here, so no old name lives in the source.
    [string[]]$AlsoPublishTo = @()
)

$ErrorActionPreference = "Stop"

# Always run from the repo root (this script lives in Build\).
Set-Location (Split-Path $PSScriptRoot -Parent)

$versionPath = "version.json"
$version = Get-Content $versionPath | ConvertFrom-Json

if ($VersionMajor -ne $version.Major -or $VersionMinor -ne $version.Minor) {
    Write-Host "Major/Minor changing to $VersionMajor.$VersionMinor - resetting Build to 0."
    $version.Build = 0
}

if ($VersionBuild -ge 0) {
    Write-Host "Pinning this release's Build to $VersionBuild."
    $version.Build = $VersionBuild - 1   # the bumping build below adds the one
}

$version.Major = $VersionMajor
$version.Minor = $VersionMinor
# Compact and in Major/Minor/Build order, the same shape cmake\Version.cmake writes,
# so a release does not show up as a whitespace-only diff of version.json.
$version | ConvertTo-Json -Compress | Set-Content $versionPath

# Clean: a release is always a from-scratch build, so a stale object file or a cached
# CMake option can never end up in a shipped exe.
if (Test-Path "out\release") { Remove-Item "out\release" -Recurse -Force }

# The one bumping build of the run, plus the tests. Build.ps1 throws on a failing test,
# which stops this script ($ErrorActionPreference) before anything is packaged.
& "$PSScriptRoot\Build.ps1" -Release

$releaseVersion = Get-Content $versionPath | ConvertFrom-Json
$versionString = "$($releaseVersion.Major).$($releaseVersion.Minor).$($releaseVersion.Build)"
Write-Host "Building release $versionString"

# The exe must report the version it ships as - MediaManager issue #45 is what happens
# when nothing checks: an MSI labelled N containing an exe reporting N+1, invisible in
# every way except to code that reads the file version. Checked, not trusted.
$exe = "out\release\SQLClient.UI\SQLClient.UI.exe"
$exeVersion = (Get-Item $exe).VersionInfo.FileVersion
if ($exeVersion -ne $versionString -and -not $exeVersion.StartsWith("$versionString.")) {
    throw "$exe reports $exeVersion but this release is $versionString."
}

# Issue #102: every installer goes on the public website, so nothing internal may be in it.
# Before anything is packaged or archived - a hit stops the release here.
& "$PSScriptRoot\Test-PublicBinary.ps1" -Path $exe

if ($SkipArchive) {
    Write-Host "Built $versionString to $exe (installer and archive skipped)."
    return
}

# SkipAppBuild: the exe was built and checked a moment ago; the wixproj's own build
# step is for when it is built stand-alone. Version is passed rather than re-read so
# the MSI is labelled with exactly the number checked above.
dotnet build Installers\SQLClient.UI.Installer -c Release -p:SkipAppBuild=true -p:Version=$versionString
if ($LASTEXITCODE -ne 0) { throw "SQLClient.UI.Installer build failed." }

# Belt-and-braces: nothing after the capture builds with the bump on, so this should be a
# no-op write. Kept so that a step which starts bumping again shows up here, not as a
# shipped mismatch.
$releaseVersion | ConvertTo-Json -Compress | Set-Content $versionPath

# Found rather than hard-coded: WiX's SDK writes to bin\Release\ or bin\x64\Release\
# depending on whether a Platform ends up set for the build (both were seen on this
# machine from the same wixproj). The newest one is the one just built.
$builtMsi = Get-ChildItem "Installers\SQLClient.UI.Installer\bin" -Recurse -Filter "SQLClient.UI.Installer.msi" |
    Where-Object { $_.FullName -match '\\Release\\' } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $builtMsi) { throw "Expected installer not found under Installers\SQLClient.UI.Installer\bin." }
$builtMsi = $builtMsi.FullName
# The package's own tables and summary (author, properties, paths) are plain text in the MSI;
# the exe inside it is compressed, and was checked above.
& "$PSScriptRoot\Test-PublicBinary.ps1" -Path $builtMsi

if (-not $ArchiveRoot) {
    $configured = Join-Path $env:APPDATA "HarborfellSQL-Release\archive-root.txt"
    $ArchiveRoot = if (Test-Path -LiteralPath $configured) { (Get-Content -LiteralPath $configured -TotalCount 1).Trim() } else { Join-Path (Split-Path $PSScriptRoot -Parent) "out\archive" }
}
# Not $archiveRoot: PowerShell names ignore case, so that is $ArchiveRoot itself, and 1.1.4's
# manifest went into its own version folder instead of beside them.
$versionFolder = Join-Path $ArchiveRoot $versionString
New-Item -ItemType Directory -Force -Path $versionFolder | Out-Null

$archivedFileName = "Harborfell SQL.Installer.msi"
$archivedMsi = Join-Path $versionFolder $archivedFileName
Copy-Item $builtMsi -Destination $archivedMsi -Force

# Single-target manifest (the shape SQLClient.Core\Update.h reads). File is
# relative to the archive root.
$hash = (Get-FileHash $archivedMsi -Algorithm SHA256).Hash.ToLowerInvariant()
$manifest = [ordered]@{
    Version = $versionString
    File    = "$versionString/$archivedFileName"
    Sha256  = $hash
}
$manifestPath = Join-Path $ArchiveRoot "latest.json"
$manifest | ConvertTo-Json -Compress | Set-Content $manifestPath

foreach ($extraRoot in $AlsoPublishTo) {
    New-Item -ItemType Directory -Force -Path (Join-Path $extraRoot $versionString) | Out-Null
    Copy-Item $archivedMsi -Destination (Join-Path (Join-Path $extraRoot $versionString) $archivedFileName) -Force
    $manifest | ConvertTo-Json -Compress | Set-Content (Join-Path $extraRoot "latest.json")
    Write-Host "Also published to $extraRoot"
}

Write-Host "Released $versionString - installer archived under $versionFolder\, manifest updated at $manifestPath"

# The website (issue #100): the installer becomes a release asset of the website repo and the
# build becomes its Major.Minor's download, with any highlights added to that version's features
# (harborfell.com issue #1). Every build goes up, fixes-only ones included, so the site always
# offers the newest. The push there deploys the site. Last, and a warning rather than a failure,
# so the release itself is complete whatever happens here - Publish-Release.ps1 can be re-run by
# hand with the same arguments.
$publisher = Join-Path $WebsiteRepo "scripts\Publish-Release.ps1"
if (-not (Test-Path $publisher)) {
    Write-Warning "Website not updated: no clone of the website repo at $WebsiteRepo."
} else {
    try {
        & $publisher -Version $versionString -Installer $archivedMsi -Title $ReleaseTitle -Highlights $ReleaseHighlights
    } catch {
        Write-Warning "Website not updated: $($_.Exception.Message) Re-run $publisher by hand."
    }
}
