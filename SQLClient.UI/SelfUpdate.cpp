// The update check at startup, and installing the update when the user says yes (issue #18).
//
// Ported from a proven C# self-updater, not re-derived. That code took several real rounds of bugs to get
// right, and each one shaped a step here:
//
//  - The installer is copied to local disk before msiexec runs (Accounts #45). Drive letters
//    belong to a logon session, and an elevated msiexec runs under a separate token with no
//    mappings, so handing it "S:\..." fails with 1619 on every machine that reaches the archive
//    through a mapped drive - while this app, unelevated, sees S: perfectly well. Since issue
//    #31 msiexec isn't elevated (the package is per user), but the copy stays: it is still what
//    the checksum is checked against.
//  - Copying locally is what makes the manifest's SHA-256 worth checking: a copy that does not
//    match (a release still being written) is deleted and never handed to an installer.
//  - The relaunch is a separate PowerShell watcher started *before* waiting on msiexec, because
//    Windows Installer's Restart Manager (and Package.wxs's util:CloseApplication) may close
//    this process mid-install. The watcher waits for the installed exe to report the new
//    FileVersion - the only unambiguous "the swap finished" signal - before starting it.
//
// The check itself runs on a thread of its own: the network may be slow or absent, and an
// unreachable site is routine, so it is logged and otherwise silent.
//
// Since issue #102 the manifest and installer come from the website over HTTPS (they were on a
// file share only the build network could reach). The manifest's SHA-256 is then required, not
// optional: it is what ties the downloaded file to the release, and TLS alone says nothing about
// what the server was given.

#include <fstream>
#include <thread>

#include "App.h"  // first: bcrypt.h and shellapi.h need windows.h ahead of them

#include <bcrypt.h>
#include <knownfolders.h>
#include <msi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include "AppVersion.h"
#include "FileLog.h"
#include "Update.h"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "msi.lib")  // finding the old per-machine install (issue #31)
#pragma comment(lib, "winhttp.lib")

namespace update = sqc::update;

namespace {

// A folder holding a latest.json to use instead of the website, when SQC_UPDATE_ROOT names one;
// empty otherwise. It exists so the prompt and the staging checks can be exercised against a
// hand-made manifest without publishing a fake release where every installed copy would see it.
// An environment variable, not a setting, so no folder is ever written into the app (#102).
std::wstring UpdateFolderOverride() {
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"SQC_UPDATE_ROOT", buffer, MAX_PATH);
    return n > 0 && n < MAX_PATH ? std::wstring(buffer, n) : std::wstring();
}

std::wstring LastErrorText(DWORD error);  // below

// GET url over HTTPS, handing the body to sink in pieces (sink returns false to stop). False,
// with the reason, on anything but a complete 200. Only https: a redirect to http is refused
// (WinHTTP's default policy), and the proxy is the system's, as a browser's would be.
bool HttpsGet(const std::wstring& url, const std::function<bool(const char*, DWORD)>& sink, std::wstring& error) {
    wchar_t host[256] = {}, path[2048] = {};
    URL_COMPONENTS uc{sizeof(uc)};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = ARRAYSIZE(path);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        error = L"not an https address: " + url;
        return false;
    }
    bool ok = false;
    HINTERNET session = WinHttpOpen(L"HarborfellSQL-Update", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connect = nullptr, request = nullptr;
    if (session) {
        WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
        connect = WinHttpConnect(session, host, uc.nPort, 0);
    }
    if (connect)
        request = WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     WINHTTP_FLAG_SECURE);
    // no-cache: a proxy or CloudFront edge holding an old latest.json would hide a release.
    if (request && WinHttpSendRequest(request, L"Cache-Control: no-cache\r\n", static_cast<DWORD>(-1L),
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) {
            error = L"the site answered " + std::to_wstring(status) + L" for " + url;
        } else {
            std::vector<char> buffer(64 * 1024);
            ok = true;
            for (;;) {
                DWORD read = 0;
                if (!WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) {
                    error = L"the download was cut off: " + LastErrorText(GetLastError());
                    ok = false;
                    break;
                }
                if (read == 0) break;
                if (!sink(buffer.data(), read)) {
                    ok = false;
                    break;
                }
            }
        }
    } else {
        error = L"couldn't reach " + std::wstring(host) + L": " + LastErrorText(GetLastError());
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}

void PostToUi(HWND hwnd, std::function<void()> then) {
    auto* posted = new std::function<void()>(std::move(then));
    if (!PostMessageW(hwnd, WM_APP_CALLBACK, 0, reinterpret_cast<LPARAM>(posted))) delete posted;
}

// latest.json is a couple of hundred bytes; anything far bigger is not the manifest.
std::optional<std::string> ReadManifestFile(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return std::nullopt;
    std::string text(64 * 1024, '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(f, text.data(), static_cast<DWORD>(text.size()), &read, nullptr);
    CloseHandle(f);
    if (!ok) return std::nullopt;
    text.resize(read);
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);  // PowerShell's BOM
    return text;
}

std::wstring Sha256Hex(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::wstring hex;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0))) {
        std::vector<unsigned char> buffer(1 << 20);
        DWORD read = 0;
        bool ok = true;
        while (ok && ReadFile(f, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) && read > 0)
            ok = BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), read, 0));
        unsigned char digest[32];
        if (ok && BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0))) {
            static const wchar_t* digits = L"0123456789abcdef";
            for (unsigned char b : digest) {
                hex += digits[b >> 4];
                hex += digits[b & 15];
            }
        }
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return hex;
}

std::wstring TempPath() {
    wchar_t buffer[MAX_PATH + 1];
    const DWORD n = GetTempPathW(MAX_PATH + 1, buffer);
    return std::wstring(buffer, n);  // ends in a backslash
}

std::wstring ExePath() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}

std::wstring LastErrorText(DWORD error) {
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   error, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring s = text ? text : L"error " + std::to_wstring(error);
    if (text) LocalFree(text);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    return s;
}

// latest.json from the override folder if one is set, else from the website. where says which,
// for the log. latest.json is a couple of hundred bytes; anything far bigger is not the manifest.
std::optional<std::string> FetchManifest(std::wstring& where, std::wstring& error) {
    const std::wstring folder = UpdateFolderOverride();
    if (!folder.empty()) {
        where = folder + L"\\latest.json";
        auto text = ReadManifestFile(where);
        if (!text) error = LastErrorText(GetLastError());
        return text;
    }
    where = std::wstring(update::kUpdateSite) + L"latest.json";
    std::string text;
    const bool ok = HttpsGet(where, [&](const char* data, DWORD n) {
        text.append(data, n);
        return text.size() <= 64 * 1024;
    }, error);
    if (!ok) {
        if (error.empty()) error = L"latest.json is far too big to be the manifest";
        return std::nullopt;
    }
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    return text;
}

// Copies the installer (override folder) or downloads it (website) to
// %TEMP%\HarborfellSQLUpdates and checks its hash. Returns the local path, or an empty path and
// the reason. Earlier versions' copies are swept first (the folder is ours alone); a stale copy
// of this version is overwritten, never reused, since a failed earlier attempt may have left it
// truncated.
std::wstring StageInstaller(const update::Manifest& m, std::wstring& error) {
    const std::wstring folder = TempPath() + L"HarborfellSQLUpdates";
    CreateDirectoryW(folder.c_str(), nullptr);
    const std::wstring staged = folder + L"\\HarborfellSQL-" + m.version + L".msi";
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((folder + L"\\*.msi").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring leftover = folder + L"\\" + fd.cFileName;
            if (_wcsicmp(leftover.c_str(), staged.c_str()) != 0) DeleteFileW(leftover.c_str());  // best effort
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    const std::wstring folderOverride = UpdateFolderOverride();
    if (!folderOverride.empty()) {
        const std::wstring source = update::InstallerPath(folderOverride, m.file);
        if (!CopyFileW(source.c_str(), staged.c_str(), FALSE)) {
            error = L"Couldn't copy the installer from " + source + L": " + LastErrorText(GetLastError());
            return {};
        }
    } else {
        // From the internet the checksum is the only thing tying the file to the release, so a
        // manifest without one is not acted on (see the top of this file).
        const std::wstring url = update::InstallerUrl(update::kUpdateSite, m.file);
        if (url.empty() || m.sha256.size() != 64) {
            FileLog::Write(L"Update: refusing manifest for %s (file '%s', sha256 '%s')", m.version.c_str(),
                           m.file.c_str(), m.sha256.c_str());
            error = L"The update's details on the website look wrong, so it wasn't downloaded. Try again later.";
            return {};
        }
        HANDLE out = CreateFileW(staged.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE) {
            error = L"Couldn't save the installer to " + staged + L": " + LastErrorText(GetLastError());
            return {};
        }
        std::wstring why;
        bool written = true;
        const bool got = HttpsGet(url, [&](const char* data, DWORD n) {
            DWORD done = 0;
            written = WriteFile(out, data, n, &done, nullptr) && done == n;
            return written;
        }, why);
        CloseHandle(out);
        if (!got || !written) {
            DeleteFileW(staged.c_str());
            error = L"Couldn't download the installer: " +
                    (written ? why : L"writing " + staged + L" failed: " + LastErrorText(GetLastError()));
            return {};
        }
    }
    if (!m.sha256.empty()) {
        const std::wstring actual = Sha256Hex(staged);
        if (actual != m.sha256) {
            FileLog::Write(L"Update: checksum mismatch, expected %s, got %s", m.sha256.c_str(), actual.c_str());
            DeleteFileW(staged.c_str());
            error = L"The installer doesn't match the checksum in latest.json, so it was deleted and not run. The "
                    L"release may still have been being published - try again in a few minutes.";
            return {};
        }
    }
    return staged;
}

// 3010 and 1641 are successes that want a reboot for something else Windows Installer touched;
// the files are already swapped.
bool MsiSucceeded(DWORD code) { return code == 0 || code == 3010 || code == 1641; }

std::wstring DescribeMsiExit(DWORD code) {
    switch (code) {
        case 1602: return L"installation cancelled";
        case 1603: return L"a fatal error occurred during installation";
        case 1618: return L"another installation is already in progress";
        case 1619: return L"the installer package could not be opened";
        case 1638: return L"another version of this product is already installed";
        default: return L"exit code " + std::to_wstring(code);
    }
}

// Copied verbatim from the C# self-updater it was ported from. Every identifier is a
// parameter. Why each check exists:
// a stable directory is not proof the swap finished, an unlocked file is not proof either (a
// stale exe is perfectly unlocked), and the exe's FileVersion is the one unambiguous signal.
// ASCII only: Windows PowerShell reads a BOM-less script in the ANSI code page.
constexpr char kRelaunchWatcherScript[] = R"PS(param(
    [int]$InstallerId,
    [string]$ExePath,
    [string]$LogPath,
    [string]$TargetVersion
)

function Write-Log($message) {
    try {
        Add-Content -Path $LogPath -Value "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff')  $message"
    } catch {
        # Best-effort - a log write failing must never stop the relaunch.
    }
}

Write-Log "Watcher started. InstallerId=$InstallerId ExePath=$ExePath"

if (Get-Process -Id $InstallerId -ErrorAction SilentlyContinue) {
    Write-Log "Waiting for installer process $InstallerId to exit..."
} else {
    Write-Log "Installer process $InstallerId had already exited before the watcher checked."
}
Wait-Process -Id $InstallerId -ErrorAction SilentlyContinue
Write-Log "Installer process is no longer running."

$directory = Split-Path -Path $ExePath -Parent

function Get-InstallSnapshot {
    $files = Get-ChildItem -Path $directory -Recurse -File -ErrorAction SilentlyContinue
    $totalSize = ($files | Measure-Object -Property Length -Sum).Sum
    [PSCustomObject]@{ Count = $files.Count; TotalSize = $totalSize; Files = $files }
}

# Read, not ReadWrite - this unelevated watcher only ever has Read access under Program Files.
function Test-AllUnlocked($files) {
    foreach ($file in $files) {
        try {
            $stream = [System.IO.File]::Open($file.FullName, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::None)
            $stream.Close()
        } catch {
            Write-Log "Still locked/inaccessible: $($file.FullName) - $($_.Exception.GetType().Name): $($_.Exception.Message)"
            return $false
        }
    }
    return $true
}

# TargetVersion is three-part (version.json); FileVersion is four-part - compare the prefix.
function Test-ExeVersionMatches {
    try {
        $actual = (Get-Item -Path $ExePath -ErrorAction Stop).VersionInfo.FileVersion
        return $actual -eq $TargetVersion -or $actual.StartsWith("$TargetVersion.")
    } catch {
        Write-Log "Could not read $ExePath's own version: $($_.Exception.Message)"
        return $false
    }
}

function Wait-UntilInstallSettled {
    $deadline = (Get-Date).AddMinutes(2)
    $previous = $null
    while ((Get-Date) -lt $deadline) {
        $snapshot = Get-InstallSnapshot
        $unchanged = $previous -and $snapshot.Count -eq $previous.Count -and $snapshot.TotalSize -eq $previous.TotalSize
        if ($unchanged) {
            if (-not (Test-ExeVersionMatches)) {
                Write-Log "Directory looks stable ($($snapshot.Count) files, $($snapshot.TotalSize) bytes) but $ExePath doesn't report $TargetVersion yet - still waiting."
            } elseif (Test-AllUnlocked $snapshot.Files) {
                Write-Log "Install directory settled: $($snapshot.Count) files, $($snapshot.TotalSize) bytes, all readable, exe reports $TargetVersion."
                return $true
            }
        } else {
            Write-Log "Install directory still changing: $($snapshot.Count) files, $($snapshot.TotalSize) bytes."
        }
        $previous = $snapshot
        Start-Sleep -Milliseconds 500
    }
    Write-Log "Gave up waiting for the install directory to settle after 2 minutes."
    return $false
}

for ($attempt = 1; $attempt -le 3; $attempt++) {
    Write-Log "Launch attempt $attempt of 3."
    if (-not (Wait-UntilInstallSettled)) {
        Write-Log "Not launching - install never settled. Exiting 1."
        exit 1
    }

    $process = Start-Process -FilePath $ExePath -PassThru
    Write-Log "Started $ExePath as PID $($process.Id) - confirming it stays up..."
    Start-Sleep -Seconds 2
    if (-not $process.HasExited) {
        Write-Log "Relaunch confirmed alive (PID $($process.Id)). Exiting 0."
        exit 0
    }
    Write-Log "Relaunched process (PID $($process.Id)) exited again within 2 seconds - retrying."
}

Write-Log "Gave up after 3 launch attempts. Exiting 1."
)PS";

// Starts the watcher; returns its process handle (or null) and the log path it writes to.
HANDLE StartRelaunchWatcher(DWORD installerId, const std::wstring& version, std::wstring& logPath) {
    GUID g{};
    CoCreateGuid(&g);
    wchar_t id[40];
    swprintf_s(id, L"%08lX%04X%04X", g.Data1, g.Data2, g.Data3);
    const std::wstring script = TempPath() + L"SQLClientRelaunch-" + id + L".ps1";
    logPath = TempPath() + L"SQLClientRelaunch-" + id + L".log";
    {
        std::ofstream out(script, std::ios::binary);
        out << kRelaunchWatcherScript;
        if (!out) return nullptr;
    }
    std::wstring cmd = L"powershell.exe -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File \"" + script +
                       L"\" -InstallerId " + std::to_wstring(installerId) + L" -ExePath \"" + ExePath() +
                       L"\" -LogPath \"" + logPath + L"\" -TargetVersion " + version;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

}  // namespace

void App::CheckForUpdate() {
    const HWND hwnd = hwnd_;
    const std::wstring installed = AppVersion();
    // Issue #132: which updates to offer. "Never" does not ask the site at all: no request
    // leaves the machine unless the user's settings call for one, which the code signing
    // policy's privacy statement promises (issues #61, #134).
    const auto level = static_cast<update::OfferLevel>(std::clamp(settings.updateLevel, 0, 3));
    if (level == update::OfferLevel::Never) {
        FileLog::Write(L"Update check: off in Settings");
        return;
    }
    std::thread([hwnd, installed, level] {
        std::wstring path, error;
        const auto text = FetchManifest(path, error);
        if (!text) {
            FileLog::Write(L"Update check: %s not reachable (%s)", path.c_str(), error.c_str());
            return;
        }
        const auto m = update::ParseManifest(*text);
        if (!m) {
            FileLog::Write(L"Update check: %s could not be read as a manifest", path.c_str());
            return;
        }
        if (!update::IsNewer(m->version, installed)) {
            FileLog::Write(L"Update check: %s is current (latest %s)", installed.c_str(), m->version.c_str());
            return;
        }
        if (!update::ShouldOffer(m->version, installed, level)) {
            FileLog::Write(L"Update check: %s available, not offered at this setting (running %s)", m->version.c_str(),
                           installed.c_str());
            return;
        }
        FileLog::Write(L"Update check: %s available (running %s)", m->version.c_str(), installed.c_str());
        PostToUi(hwnd, [hwnd, m = *m] {
            if (auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) app->OfferUpdate(m);
        });
    }).detach();
}

// -------------------------------------------------------------------------------------------
// Moving from the per-machine install (issue #31)
//
// 0.1.11 and earlier installed per machine, in Program Files. The per-user package can't see
// or remove that install (Windows Installer looks for related products only in the package's
// own context), so after the move both are installed, each with a Start Menu entry, and the
// old one keeps opening the old version. This finds it and offers to remove it: one elevated
// msiexec /x, the last UAC prompt the app asks for.

namespace {

// Package.wxs's UpgradeCode: the same for both installs, which is how the old one is found.
constexpr wchar_t kUpgradeCode[] = L"{6BF62BB4-4DA2-49DD-9A1B-221ABFDFD980}";

// The product code and version of a per-machine install, if there is one.
bool FindMachineInstall(std::wstring& productCode, std::wstring& version) {
    wchar_t code[39];
    for (DWORD i = 0; MsiEnumRelatedProductsW(kUpgradeCode, 0, i, code) == ERROR_SUCCESS; ++i) {
        wchar_t v[64];
        DWORD n = 64;
        if (MsiGetProductInfoExW(code, nullptr, MSIINSTALLCONTEXT_MACHINE, INSTALLPROPERTY_VERSIONSTRING, v, &n) == ERROR_SUCCESS) {
            productCode = code;
            version = v;
            return true;
        }
    }
    return false;
}

// This exe is the per-user install: under %LOCALAPPDATA%\Programs. A development build (out\)
// is neither, and never offers to remove anything.
bool RunningPerUserInstall() {
    PWSTR programs = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, 0, nullptr, &programs))) return false;
    std::wstring root = programs;
    CoTaskMemFree(programs);
    if (root.empty() || root.back() != L'\\') root += L'\\';
    const std::wstring exe = ExePath();
    return exe.size() > root.size() && _wcsnicmp(exe.c_str(), root.c_str(), root.size()) == 0;
}

}  // namespace

bool App::OfferRemoveMachineInstall() {
    if (!RunningPerUserInstall()) return false;
    std::wstring code, version;
    if (!FindMachineInstall(code, version)) return false;
    FileLog::Write(L"Found the per-machine install %s (%s)", version.c_str(), code.c_str());
    Confirm(L"Remove the old installation?",
            L"Harborfell SQL " + version + L" is still installed for all users, in Program Files. This copy (" +
                AppVersion() + L") is installed just for you and updates without asking for administrator rights, "
                L"so the old one is no longer needed, and its Start Menu entry opens the old version.\n\n"
                L"Removing it needs administrator rights this one time. Your settings, connections and tabs aren't "
                L"touched.",
            L"Remove", false,
            [this, code] {
                const std::wstring params = L"/x " + code + L" /quiet /norestart";
                SHELLEXECUTEINFOW sei{sizeof(sei)};
                sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
                sei.hwnd = hwnd_;
                sei.lpVerb = L"runas";  // removing a per-machine product: the one elevation left
                sei.lpFile = L"msiexec.exe";
                sei.lpParameters = params.c_str();
                sei.nShow = SW_HIDE;
                if (!ShellExecuteExW(&sei) || !sei.hProcess) {
                    const DWORD e = GetLastError();
                    FileLog::Write(L"Remove old install: msiexec did not start (error %lu)", e);
                    if (e != ERROR_CANCELLED) ShowMessage(L"Old installation not removed", LastErrorText(e));
                    return;
                }
                removingMachineInstall_ = true;
                const HWND hwnd = hwnd_;
                std::thread([hwnd, process = sei.hProcess] {
                    WaitForSingleObject(process, INFINITE);
                    DWORD exit = 1;
                    GetExitCodeProcess(process, &exit);
                    CloseHandle(process);
                    PostToUi(hwnd, [hwnd, exit] {
                        auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                        if (!app) return;
                        app->removingMachineInstall_ = false;
                        FileLog::Write(L"Remove old install: msiexec finished, %s", DescribeMsiExit(exit).c_str());
                        if (MsiSucceeded(exit))
                            app->ShowMessage(L"Old installation removed",
                                             L"Harborfell SQL is now installed just for you. Its Start Menu entry opens this copy.");
                        else
                            app->ShowMessage(L"Old installation not removed", L"msiexec didn't succeed (" + DescribeMsiExit(exit) +
                                                                                   L"). You can remove it from Settings > Apps.");
                    });
                }).detach();
            },
            L"Not now");
    return true;
}

void App::OfferUpdate(const sqc::update::Manifest& m) {
    if (closing_ || updating_) return;
    // Like Accounts' startup prompt: ask, never install unasked. Since issue #31 there is no UAC
    // prompt to back out at, so this is the only chance.
    Confirm(L"Update available",
            L"Harborfell SQL " + m.version + L" is available (you have " + AppVersion() +
                L"). Update now?\n\nHarborfell SQL will close and reopen on the new version once the update finishes. "
                L"Your open tabs are kept.",
            L"Update", false, [this, m] { InstallUpdate(m); }, L"Not now");
}

void App::InstallUpdate(const sqc::update::Manifest& m) {
    if (updating_) return;
    updating_ = true;
    const HWND hwnd = hwnd_;
    FileLog::Write(L"Update: installing %s", m.version.c_str());
    // Download and hash off the UI thread: the network may be slow.
    std::thread([hwnd, m] {
        std::wstring error;
        const std::wstring staged = StageInstaller(m, error);
        PostToUi(hwnd, [hwnd, m, staged, error] {
            auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (!app) return;
            if (staged.empty()) {
                FileLog::Write(L"Update: %s", error.c_str());
                app->updating_ = false;
                app->ShowMessage(L"Update not installed", error);
                return;
            }
            app->RunInstaller(m.version, staged);
        });
    }).detach();
}

void App::RunInstaller(const std::wstring& version, const std::wstring& msi) {
    const std::wstring params = L"/i \"" + msi + L"\" /quiet /norestart";
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.hwnd = hwnd_;
    // Not "runas" since issue #31: the package is per user, so msiexec installs in the user's
    // own context and needs no elevation - no UAC prompt for an update.
    sei.lpVerb = nullptr;
    sei.lpFile = L"msiexec.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        const DWORD e = GetLastError();
        updating_ = false;
        FileLog::Write(L"Update: msiexec did not start (error %lu)", e);
        if (e != ERROR_CANCELLED)  // the UAC prompt was declined: the user already knows
            ShowMessage(L"Update not installed", L"The installer didn't start: " + LastErrorText(e));
        return;
    }
    // Before waiting on msiexec: Restart Manager may close this process mid-install.
    std::wstring logPath;
    const HANDLE watcher = StartRelaunchWatcher(GetProcessId(sei.hProcess), version, logPath);
    FileLog::Write(watcher ? L"Update: relaunch watcher started, log %s" : L"Update: relaunch watcher did not start (%s)",
                   logPath.c_str());
    const HWND hwnd = hwnd_;
    std::thread([hwnd, installer = sei.hProcess, watcher, version] {
        WaitForSingleObject(installer, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(installer, &code);
        CloseHandle(installer);
        const bool ok = MsiSucceeded(code);
        // On failure the watcher would spend two minutes waiting for an install that isn't
        // coming; stand it down. Only here - on success it must outlive this process.
        if (!ok && watcher) TerminateProcess(watcher, 1);
        if (watcher) CloseHandle(watcher);
        PostToUi(hwnd, [hwnd, ok, code, version] {
            auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (!app) return;
            FileLog::Write(L"Update: msiexec finished, %s", DescribeMsiExit(code).c_str());
            if (ok) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);  // saves tabs and settings; the watcher reopens us
                return;
            }
            app->updating_ = false;
            app->ShowMessage(L"Update not installed", L"The installer didn't succeed (" + DescribeMsiExit(code) +
                                                          L"). Harborfell SQL stays on " + AppVersion() + L".");
        });
    }).detach();
}
