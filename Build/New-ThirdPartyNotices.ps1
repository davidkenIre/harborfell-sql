<#
.SYNOPSIS
    Writes THIRD-PARTY-NOTICES.txt from the licence files of the libraries built into the app.

.DESCRIPTION
    Issue #134. The exe statically links three libraries that CMake fetches into
    out\<preset>\_deps (SQLClient.Data\CMakeLists.txt). Their terms ask that their notices go
    with every copy of the binary, so the installer puts this file beside the exe, and the
    repository carries it too. The licence texts are taken from the fetched sources, not
    retyped, so they are exactly what each project ships. Run it again after changing a
    library's version, and commit the result.

    Not listed, because nothing of theirs ships in the app: the Oracle client and Microsoft's
    ODBC driver (installed by the user and loaded at run time), and the Windows SDK.

.EXAMPLE
    .\Build\New-ThirdPartyNotices.ps1
#>
[CmdletBinding()]
param([string]$Deps = (Join-Path (Split-Path $PSScriptRoot -Parent) "out\release\_deps"))

$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
$cmake = Get-Content -Raw (Join-Path $repo "SQLClient.Data\CMakeLists.txt")
function VersionOf([string]$pattern) { if ($cmake -match $pattern) { $Matches[1] } else { throw "No version for $pattern in SQLClient.Data\CMakeLists.txt" } }

$mariadb = VersionOf 'mariadb-connector-c/archive/refs/tags/v([0-9.]+)\.zip'
$odpi = VersionOf 'odpi/archive/refs/tags/v([0-9.]+)\.zip'
$sqliteNum = VersionOf 'sqlite-amalgamation-([0-9]+)\.zip'
$sqlite = '{0}.{1}.{2}' -f [int]$sqliteNum.Substring(0, 1), [int]$sqliteNum.Substring(1, 2), [int]$sqliteNum.Substring(3, 2)

function Licence([string]$relative) {
    $p = Join-Path $Deps $relative
    if (-not (Test-Path -LiteralPath $p)) { throw "$p not found: configure the release preset first (Build\Build.ps1)." }
    (Get-Content -Raw -LiteralPath $p).Replace("`r`n", "`n").TrimEnd()
}
$rule = '=' * 78
$text = @"
Harborfell SQL - third-party notices

Harborfell SQL is released under the MIT licence (LICENSE.txt). It includes the following
libraries, each under its own licence, reproduced below.

  1. MariaDB Connector/C $mariadb - GNU Lesser General Public License 2.1
  2. ODPI-C $odpi - Universal Permissive License 1.0 or Apache License 2.0
  3. SQLite $sqlite - public domain

$rule
1. MariaDB Connector/C $mariadb
   https://github.com/mariadb-corporation/mariadb-connector-c

Harborfell SQL links MariaDB Connector/C statically. Its source is available from the address
above (tag v$mariadb), and Harborfell SQL's own source and build scripts, which let you rebuild
the app against a modified copy of the library, are at https://github.com/davidkenIre/harborfell-sql.
$rule

$(Licence 'mariadbcc-src\COPYING.LIB')

$rule
2. ODPI-C $odpi
   https://github.com/oracle/odpi
$rule

$(Licence 'odpic-src\LICENSE.txt')

$(Licence 'odpic-src\NOTICE.txt')

$rule
3. SQLite $sqlite
   https://www.sqlite.org/copyright.html
$rule

SQLite is in the public domain. The author disclaims copyright to its source code, and offers
this blessing in its place:

    May you do good and not evil.
    May you find forgiveness for yourself and forgive others.
    May you share freely, never taking more than you give.
"@
$out = Join-Path $repo "THIRD-PARTY-NOTICES.txt"
[IO.File]::WriteAllText($out, $text.Replace("`r`n", "`n").Replace("`n", "`r`n") + "`r`n", [Text.UTF8Encoding]::new($false))
Write-Host "Wrote $out (MariaDB Connector/C $mariadb, ODPI-C $odpi, SQLite $sqlite)"
