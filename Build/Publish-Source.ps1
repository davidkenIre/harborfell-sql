<#
.SYNOPSIS
    Publishes a snapshot of this repository's HEAD to the public source repository.

.DESCRIPTION
    Issue #134. The source is public at github.com/davidkenIre/harborfell-sql, but not this
    repository's history: its commits carry the house servers' names, the former product
    name and the owner's details, which the current tree no longer does. So the public repo
    gets snapshots, one commit per release, and this repository stays where the work, the
    issues and the history are.

    In order:
      1. refuse unless this working tree is clean (the snapshot is HEAD, and should be what
         was tested);
      2. export HEAD with `git archive` into a temporary folder, so only tracked files go;
      3. run Test-PublicBinary.ps1 over every file in it, with the deny list. A hit stops here;
      4. fetch the public repository, and stop if it has commits since the last snapshot that
         this script did not make (issue #135): a pull request merged on GitHub, say. The
         snapshot replaces the whole tree, so publishing over such a commit would undo it.
         Bring the change into this repository first, then run again with -Force;
      5. make the public clone's tree match it exactly (files removed here go there too);
      6. commit as the GitHub noreply address set in that clone, and push.

    The public clone must exist and have user.name and user.email set (the noreply address).
    Use -NoPush to look at the commit first.

.PARAMETER PublicRepo
    The local clone of the public repository. Default: harborfell-sql beside this repo.

.PARAMETER Force
    Publish even though the public repository has commits that are not snapshots. Use it once
    those changes are in this repository, so the snapshot keeps them.

.PARAMETER NoPush
    Commit in the public clone, but do not push.

.EXAMPLE
    .\Build\Publish-Source.ps1
#>
[CmdletBinding()]
param(
    [string]$PublicRepo = (Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) "harborfell-sql"),
    [switch]$Force,
    [switch]$NoPush
)

$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
Set-Location $repo

if (git status --porcelain) { throw "The working tree has uncommitted changes: commit them first, so the snapshot is what was tested." }
if (-not (Test-Path -LiteralPath (Join-Path $PublicRepo ".git"))) { throw "No clone of the public repository at $PublicRepo." }
$email = git -C $PublicRepo config user.email
if ($email -notmatch '@users\.noreply\.github\.com$') { throw "Set user.email in $PublicRepo to the GitHub noreply address first (it is $email)." }

# 4. Anything on the public main that is not a snapshot. Snapshots are this script's commits:
# the noreply author and an "Harborfell SQL x.y.z" subject. Newest first, back to the last one.
git -C $PublicRepo fetch -q origin
if ($LASTEXITCODE -ne 0) { throw "Could not fetch the public repository." }
$remote = git -C $PublicRepo rev-parse -q --verify origin/main 2>$null
if ($remote) {
    $foreign = @()
    foreach ($line in git -C $PublicRepo log --format="%h%x09%ae%x09%an%x09%s" origin/main) {
        $hash, $author, $name, $subject = $line -split "`t", 4
        # Snapshots up to 1.1 are titled with the product's former name (issue #136).
        if ($author -eq $email -and $subject -match '^(Harborfell|Ironbark) SQL \d+\.\d+\.\d+$') { break }
        $foreign += "  $hash  $name  $subject"
    }
    if ($foreign -and -not $Force) {
        throw ("The public repository has commits that are not snapshots:`n" + ($foreign -join "`n") +
               "`nPublishing would replace their changes. Bring them into this repository first (each pull request " +
               "on a branch, keeping its author), then run again with -Force.")
    }
    if ($foreign) { Write-Warning "Publishing over $($foreign.Count) commit(s) that are not snapshots (-Force):`n$($foreign -join "`n")" }
    # Up to date with origin, so the push is a fast-forward over them.
    git -C $PublicRepo merge -q --ff-only origin/main
    if ($LASTEXITCODE -ne 0) { throw "The public clone has local commits that are not on GitHub: push or remove them first." }
}

$version = (Get-Content -Raw version.json | ConvertFrom-Json)
$versionString = "$($version.Major).$($version.Minor).$($version.Build)"

# 2. Only what git tracks: no build output, no local settings.
$stage = Join-Path ([IO.Path]::GetTempPath()) ("harborfell-source-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    $zip = "$stage.zip"
    git archive --format=zip -o $zip HEAD
    if ($LASTEXITCODE -ne 0) { throw "git archive failed." }
    Expand-Archive -LiteralPath $zip -DestinationPath $stage
    Remove-Item -LiteralPath $zip

    # 3. The public check over every file. Images have no text worth scanning.
    $files = Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object { $_.Extension -notin '.png', '.ico', '.bmp', '.jpg' }
    & "$PSScriptRoot\Test-PublicBinary.ps1" -Path $files.FullName

    # 5. The public tree becomes the snapshot: everything but .git replaced.
    Get-ChildItem -LiteralPath $PublicRepo -Force | Where-Object { $_.Name -ne ".git" } | Remove-Item -Recurse -Force
    Copy-Item -Path (Join-Path $stage "*") -Destination $PublicRepo -Recurse -Force
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
}

# 6. One commit per release.
git -C $PublicRepo add -A
if (-not (git -C $PublicRepo status --porcelain)) { Write-Host "The public repository already has this source."; return }
git -C $PublicRepo commit -q -m "Harborfell SQL $versionString"
if ($LASTEXITCODE -ne 0) { throw "Commit in $PublicRepo failed." }
if ($NoPush) { Write-Host "Committed Harborfell SQL $versionString in $PublicRepo (not pushed)."; return }
git -C $PublicRepo push -q origin HEAD
if ($LASTEXITCODE -ne 0) { throw "Push from $PublicRepo failed." }
Write-Host "Published the source of $versionString to the public repository."
