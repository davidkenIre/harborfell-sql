# Contributing to Harborfell SQL

Thank you for helping. Bug fixes, small improvements and fixes to the documentation are all
welcome.

## How a pull request gets into a release

This repository holds a snapshot of each release, one commit per version. The day-to-day work
happens in a separate working repository, so a pull request is not merged here directly:

1. **Open a pull request** against `main`. The build workflow builds it and runs the tests on
   a GitHub runner, and the result shows on the pull request.
2. **It is reviewed.** Every change from outside the team is reviewed by a maintainer before
   it is taken. You may be asked for changes.
3. **It is taken into the working repository.** Your commits keep you as their author, so
   GitHub still credits you.
4. **It ships in the next release.** That release's snapshot then appears here with your
   change in it, and the pull request is closed with a note saying which version includes it.

So "closed" rather than "merged" on your pull request is expected: check the note for the version.

## Before you start

- For anything larger than a small fix, open a draft pull request early, describing what you
  plan, so we can agree on the approach before you spend much time on it.
- Bug reports and feature requests are [issues](https://github.com/davidkenIre/harborfell-sql/issues/new/choose)
  here, through their forms; questions and loose ideas go in
  [Discussions](https://github.com/davidkenIre/harborfell-sql/discussions). Security problems are
  reported privately: see [SECURITY.md](SECURITY.md).
- Keep a pull request to one change. Small ones are reviewed sooner.

## Building and testing

You need Windows 10 1809 or later, and Visual Studio 2026 with the **Desktop development with
C++** workload. The [README](README.md#prerequisites) lists everything else.

```powershell
.\Build\Build.ps1            # debug build and tests
.\Build\Build.ps1 -Release   # release build and tests
```

The tests need no database server. The MySQL, Oracle, SQL Server and SSH tests skip unless their
environment variables point at a server (see the README). If you change one of those engines,
please say in the pull request which server and version you tested against.

## Style

- Match the code around your change: its naming, layout and comment density.
- Comments explain *why*, including what was tried and did not work. A comment that only
  repeats the code is not needed.
- Keep anything private out of the change: no real host names, user names, passwords,
  connection strings or file paths from your machine, in code, tests or screenshots. A check
  runs over every file before each release and stops the release on a hit.

## Licence

Harborfell SQL is released under the [MIT licence](LICENSE.txt). By opening a pull request, you
agree that your contribution is released under the same licence.
