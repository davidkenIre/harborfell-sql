<#
.SYNOPSIS
    Day-to-day build: configure, build and test, optionally run the app.

.DESCRIPTION
    The C++ stand-in for `dotnet build` / `dotnet test` in a .NET repo. Builds
    everything (which bumps version.json's Build, exactly as a .NET build of <App>.UI does)
    and runs the tests through ctest. For a release - installer, archive copy, manifest - use
    BuildAndPackage.ps1 instead.

.EXAMPLE
    .\Build\Build.ps1                 # Debug build + tests
    .\Build\Build.ps1 -Release -Run   # Release build + tests, then launch the app
    .\Build\Build.ps1 -NoBump         # build without advancing the build number
#>
[CmdletBinding()]
param(
    [switch]$Release,
    [switch]$Run,
    [switch]$NoBump,
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)
. "$PSScriptRoot\VsEnvironment.ps1"

$preset = if ($Release) { "release" } else { "debug" }
$bump = if ($NoBump) { "ON" } else { "OFF" }

cmake --preset $preset "-DSQC_SKIP_VERSION_BUMP=$bump"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }
cmake --build --preset $preset
if ($LASTEXITCODE -ne 0) { throw "Build failed." }

if (-not $SkipTests) {
    ctest --preset $preset
    if ($LASTEXITCODE -ne 0) { throw "Tests failed." }
}

$exe = "out\$preset\SQLClient.UI\SQLClient.UI.exe"
Write-Host "Built $exe ($((Get-Item $exe).VersionInfo.FileVersion))"
if ($Run) { Start-Process $exe }
