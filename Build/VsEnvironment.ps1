<#
.SYNOPSIS
    Imports the Visual Studio x64 C++ build environment (cl, rc, link, cmake, ninja) into
    the current PowerShell session. Dot-source it: . .\Build\VsEnvironment.ps1

.DESCRIPTION
    The CMake presets use the Ninja generator, which - unlike the Visual Studio generator -
    expects the compiler environment to already be set up, the way a "Developer PowerShell"
    window has it. This finds the newest Visual Studio with the C++ x64 tools through
    vswhere, runs its vcvars64.bat, and copies the resulting environment into this session.
    A no-op if cl.exe is already on the PATH.
#>
if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return }

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found - install Visual Studio with the 'Desktop development with C++' workload." }

$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw "No Visual Studio installation with the C++ x64 build tools was found." }

$vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
# vcvars itself calls vswhere by bare name, which is not on the PATH by default; put the
# installer folder there first or it prints a harmless but alarming "not recognized" line.
$env:PATH = "$(Split-Path $vswhere -Parent);$env:PATH"
$lines = cmd /c "`"$vcvars`" >nul 2>&1 && set"
if ($LASTEXITCODE -ne 0) { throw "vcvars64.bat failed ($vcvars)." }
foreach ($line in $lines) {
    $i = $line.IndexOf("=")
    if ($i -gt 0) { Set-Item -Path "env:$($line.Substring(0, $i))" -Value $line.Substring($i + 1) }
}
Write-Host "Using Visual Studio at $vsPath"
