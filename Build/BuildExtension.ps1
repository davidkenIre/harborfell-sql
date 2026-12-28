<#
.SYNOPSIS
    Builds, tests and packages the VS Code extension (issue #142).

.DESCRIPTION
    Builds SQLClient.Server (release), copies it into SQLClient.VSCode\bin, builds the
    extension, runs the server's tests and the extension's, and writes
    out\harborfell-sql-win32-x64-<version>.vsix. Nothing is published: `vsce publish` is a
    separate, deliberate step (see the README).

    A build folder of its own (out\vscode-release), so it neither disturbs a release build of
    the app nor is wiped by one. version.json is left alone: the extension has its own version,
    in SQLClient.VSCode\package.json.

.PARAMETER SkipVsCodeTest
    Leave out the test that opens a VS Code window for a few seconds.

.EXAMPLE
    .\Build\BuildExtension.ps1
#>
[CmdletBinding()]
param([switch]$SkipVsCodeTest)

$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
Push-Location $repo
$savedServer = $env:HARBORFELL_SERVER
try {
    . "$PSScriptRoot\VsEnvironment.ps1"
    cmake --preset release -B out\vscode-release -DSQC_SKIP_VERSION_BUMP=ON
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }
    cmake --build out\vscode-release --target SQLClient.Server SQLClient.Tests
    if ($LASTEXITCODE -ne 0) { throw "Build failed." }
    # Only the names with Server in them: the whole suite is Build.ps1's.
    & out\vscode-release\SQLClient.Tests\SQLClient.Tests.exe Server
    if ($LASTEXITCODE -ne 0) { throw "Server tests failed." }

    $server = "out\vscode-release\SQLClient.Server\SQLClient.Server.exe"
    # The package is public for good, as the installer is (issue #102).
    & "$PSScriptRoot\Test-PublicBinary.ps1" -Path $server

    $extension = Join-Path $repo "SQLClient.VSCode"
    New-Item -ItemType Directory -Force "$extension\bin" | Out-Null
    Copy-Item $server "$extension\bin\" -Force
    # One copy of each in git, at the root; the package needs them beside package.json.
    Copy-Item LICENSE.txt, THIRD-PARTY-NOTICES.txt $extension -Force

    Set-Location $extension
    npm ci --no-fund --no-audit
    if ($LASTEXITCODE -ne 0) { throw "npm ci failed." }
    # What tsc no longer produces must not linger and be packaged.
    if (Test-Path dist) { Remove-Item dist -Recurse -Force }
    $env:HARBORFELL_SERVER = "$extension\bin\SQLClient.Server.exe"
    npm test
    if ($LASTEXITCODE -ne 0) { throw "Extension tests failed." }
    if (-not $SkipVsCodeTest) {
        npm run test:vscode
        if ($LASTEXITCODE -ne 0) { throw "The test in VS Code failed." }
    }

    $version = (Get-Content -Raw package.json | ConvertFrom-Json).version
    $vsix = Join-Path $repo "out\harborfell-sql-win32-x64-$version.vsix"
    # --no-dependencies: there are none at run time, only build tools.
    npx vsce package --target win32-x64 --no-dependencies --out $vsix
    if ($LASTEXITCODE -ne 0) { throw "Packaging failed." }
    Write-Host "Packaged $vsix"
} finally {
    $env:HARBORFELL_SERVER = $savedServer
    Pop-Location
}
