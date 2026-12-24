<#
.SYNOPSIS
    Fails if a file about to be published carries internal details: the build machine's profile
    path, a network share, a private IP address, a key, or a name from the deny list.

.DESCRIPTION
    Issue #102. Every installer on harborfell.com is public for good, and until 1.0.1 every one
    carried the build machine's profile path (from a __FILE__ in MariaDB Connector/C), the
    former product name, the release share's path and the private repo's URL. Nothing checked.
    BuildAndPackage.ps1 runs this on the exe before it is packaged, so a hit stops the release
    before anything is archived or uploaded.

    It reads the file's strings the way `strings` does - runs of 5+ printable characters, as
    ASCII and as UTF-16LE (the app's own text is wide) - and matches each against:
      - the generic patterns below, safe to keep in a repo that may one day be public;
      - each line of -DenyListFile, regular expressions for names that must not be written into
        the source at all (internal hosts and domains, the former name, account names). The file
        lives outside the repo. Without it only the generic patterns run, with a warning.

    An exception is a string the app must contain; add it to $allowed with the reason.

    Issue #134: it also checks the source before it goes to the public repository
    (Build\Publish-Source.ps1), given every file at once. A text file's strings are its lines.

.EXAMPLE
    .\Build\Test-PublicBinary.ps1 -Path out\release\SQLClient.UI\SQLClient.UI.exe
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string[]]$Path,
    [string]$DenyListFile = (Join-Path $env:APPDATA "HarborfellSQL-Release\public-denylist.txt")
)

$ErrorActionPreference = "Stop"

$generic = [ordered]@{
    'a Windows profile path'  = '[A-Za-z]:\\Users\\'
    # Not any other drive letter: third-party code carries its own build servers' paths (WiX's
    # custom actions: D:\a\wix\...), which say nothing about this build. The release share is
    # matched by the deny list instead.
    # Not after a letter or digit: in source, an escaped backslash inside a word ("package\\spec",
    # "a\\b") looks like one (issue #134). A real share starts the text or follows a space or quote.
    'a network share'         = '(?<![A-Za-z0-9])\\\\[A-Za-z][A-Za-z0-9-]*(\.[A-Za-z0-9-]+)*\\[A-Za-z0-9$]'
    'a private IP address'    = '(?<![\d.])(10\.\d{1,3}|192\.168|172\.(1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}(?![\d.])'
    'an Anthropic API key'    = 'sk-ant-[A-Za-z0-9_-]{16,}'
    'an AWS access key id'    = '\bAKIA[0-9A-Z]{16}\b'
    # A key's base64 body (DER starts 0x30 0x82: MII...), not the PEM header, which MariaDB's
    # TLS code carries as a constant to recognise key files.
    'key or certificate data' = 'MII[A-Za-z0-9+/]{60,}'
    'a private GitHub repo'   = 'github\.com/[A-Za-z0-9-]+/SQLClient\b'
}
# Strings the app has to contain that a pattern above would catch, each with its reason.
$allowed = @()

$deny = [ordered]@{}
foreach ($k in $generic.Keys) { $deny[$k] = $generic[$k] }
if (Test-Path -LiteralPath $DenyListFile) {
    foreach ($line in Get-Content -LiteralPath $DenyListFile) {
        $line = $line.Trim()
        if ($line -and -not $line.StartsWith('#')) { $deny["deny list entry $($deny.Count - $generic.Count + 1)"] = $line }
    }
} else {
    Write-Warning "No deny list at ${DenyListFile}: checking generic patterns only."
}

if (-not ('PublicBinaryStrings' -as [type])) {
    Add-Type -TypeDefinition @'
using System.Collections.Generic;
using System.Text;
public static class PublicBinaryStrings {
    static bool Printable(int c) { return c >= 0x20 && c < 0x7f; }
    public static List<string> Read(byte[] b) {
        var found = new HashSet<string>();
        var s = new StringBuilder();
        foreach (byte x in b) {
            if (Printable(x)) s.Append((char)x);
            else { if (s.Length >= 5) found.Add(s.ToString()); s.Clear(); }
        }
        for (int start = 0; start < 2; start++) {
            s.Clear();
            for (int i = start; i + 1 < b.Length; i += 2) {
                int c = b[i] | (b[i + 1] << 8);
                if (Printable(c)) s.Append((char)c);
                else { if (s.Length >= 5) found.Add(s.ToString()); s.Clear(); }
            }
        }
        return new List<string>(found);
    }
}
'@
}

$total = 0
$hits = foreach ($file in $Path) {
    $strings = [PublicBinaryStrings]::Read([System.IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $file)))
    $total += $strings.Count
    foreach ($s in $strings) {
        if ($allowed -contains $s.Trim()) { continue }
        foreach ($k in $deny.Keys) {
            if ($s -match $deny[$k]) { [pscustomobject]@{ File = $file; What = $k; Text = $s.Trim() } }
        }
    }
}
$what = if ($Path.Count -eq 1) { $Path[0] } else { "$($Path.Count) files" }
if ($hits) {
    # The deny list's own entries are not echoed by name: the console may end up in a CI log.
    $report = ($hits | ForEach-Object { "  $(Split-Path $_.File -Leaf): $($_.What): $($_.Text.Substring(0, [Math]::Min(120, $_.Text.Length)))" }) -join "`n"
    throw "$what carry internal details and must not be published:`n$report"
}
Write-Host "Public check: $what clean ($total strings, $($deny.Count) patterns)."
