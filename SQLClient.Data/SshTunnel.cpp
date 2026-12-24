#include "SshTunnel.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincrypt.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "AppPaths.h"
#include "Text.h"

namespace sqc {

struct SshTunnel {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE errRead = nullptr;
    DWORD pid = 0;
    int localPort = 0;
    std::thread reader;
    std::mutex m;
    std::string stderrText;

    bool Alive() const { return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }
    std::string Errors() {
        std::lock_guard lock(m);
        return stderrText;
    }
    ~SshTunnel() {
        if (process) {
            TerminateProcess(process, 0);
            WaitForSingleObject(process, 5000);
        }
        if (job) CloseHandle(job);  // KILL_ON_JOB_CLOSE: and anything ssh started
        if (reader.joinable()) reader.join();  // ends when ssh's end of the pipe closes
        if (errRead) CloseHandle(errRead);
        if (process) CloseHandle(process);
    }
};

namespace {

constexpr const wchar_t* kAskpassFlag = L"HARBORFELL_SSH_ASKPASS";
constexpr const wchar_t* kSecretVar = L"HARBORFELL_SSH_SECRET";

std::string Hex(const BYTE* p, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s;
}

std::vector<BYTE> Unhex(const std::wstring& s) {
    std::vector<BYTE> out;
    auto v = [](wchar_t c) { return c >= L'a' ? c - L'a' + 10 : c >= L'A' ? c - L'A' + 10 : c - L'0'; };
    for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(static_cast<BYTE>(v(s[i]) * 16 + v(s[i + 1])));
    return out;
}

// The secret as ssh's environment carries it: DPAPI for this user, as in the registry.
std::wstring Protect(const std::wstring& secret) {
    DATA_BLOB in{static_cast<DWORD>(secret.size() * sizeof(wchar_t)), reinterpret_cast<BYTE*>(const_cast<wchar_t*>(secret.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"Harborfell SQL SSH", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::wstring hex = Widen(Hex(out.pbData, out.cbData));
    LocalFree(out.pbData);
    return hex;
}

// A free port on 127.0.0.1, by asking for any. ssh binds it a moment later; if something takes
// it first, ExitOnForwardFailure makes ssh say so rather than run without the forward.
int FreePort() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int port = 0;
    if (s != INVALID_SOCKET) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int len = sizeof a;
        if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
            port = ntohs(a.sin_port);
        closesocket(s);
    }
    WSACleanup();
    return port;
}

// Whether ssh (that pid) is listening on the port: the forward is open, so ssh has signed in.
bool Listening(DWORD pid, int port) {
    ULONG size = 0;
    GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    std::vector<BYTE> buffer(size + 1024);
    size = static_cast<ULONG>(buffer.size());
    if (GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) return false;
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i)
        if (table->table[i].dwOwningPid == pid && ntohs(static_cast<u_short>(table->table[i].dwLocalPort)) == port) return true;
    return false;
}

std::wstring Quote(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring q = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        q.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        q += c;
    }
    q.append(slashes * 2, L'\\');
    return q + L"\"";
}

// A value ssh will see as one word that is not an option: refuses what could be read as one.
void CheckWord(const std::wstring& value, const char* what) {
    if (value.empty() || value[0] == L'-' || value.find_first_of(L" \t\r\n\"'") != std::wstring::npos)
        throw SshError(std::string("The SSH ") + what + " \"" + Narrow(value) + "\" isn't valid.");
}

std::wstring KnownHostsFile() {
    std::wstring dir = sqc::LocalDataFolder();  // issue #131: the profile's folder
    // ssh reads the value as a config word: no spaces, and forward slashes. The 8.3 name of
    // the folder takes the spaces out of a user name with one.
    if (dir.find(L' ') != std::wstring::npos) {
        wchar_t shortPath[MAX_PATH];
        if (GetShortPathNameW(dir.c_str(), shortPath, MAX_PATH)) dir = shortPath;
    }
    std::wstring path = dir + L"\\known_hosts";
    std::replace(path.begin(), path.end(), L'\\', L'/');
    return path;
}

// ssh's environment: ours, with the askpass helper and the protected secret.
std::vector<wchar_t> Environment(const std::wstring& self, const std::wstring& secret) {
    std::vector<std::wstring> vars;
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
            const std::wstring v = p;
            // Lengths from the literals themselves: the rename to Harborfell (issue #136) left a
            // hand-counted 12 here, the length of the old prefix, which matched a shorter prefix.
            static constexpr wchar_t kAskpass[] = L"SSH_ASKPASS", kOurs[] = L"HARBORFELL_SSH";
            if (_wcsnicmp(p, kAskpass, std::size(kAskpass) - 1) == 0 || _wcsnicmp(p, kOurs, std::size(kOurs) - 1) == 0) continue;
            vars.push_back(v);
        }
        FreeEnvironmentStringsW(block);
    }
    vars.push_back(L"SSH_ASKPASS=" + self);
    vars.push_back(L"SSH_ASKPASS_REQUIRE=force");
    vars.push_back(std::wstring(kAskpassFlag) + L"=1");
    if (!secret.empty()) vars.push_back(std::wstring(kSecretVar) + L"=" + Protect(secret));
    std::sort(vars.begin(), vars.end(), [](const auto& a, const auto& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    std::vector<wchar_t> out;
    for (const auto& v : vars) {
        out.insert(out.end(), v.begin(), v.end());
        out.push_back(0);
    }
    out.push_back(0);
    return out;
}

// What ssh said, for the user: its last few lines, without the host-key notice.
std::string Explain(std::string text) {
    std::string out;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line.rfind("Warning: Permanently added", 0) == 0) continue;
        if (!out.empty()) out += " ";
        out += line;
    }
    if (out.size() > 600) out = out.substr(out.size() - 600);
    return out;
}

std::shared_ptr<SshTunnel> Launch(const SshSettings& ssh, const std::wstring& targetHost, int targetPort) {
    const std::wstring exe = SshExePath();
    if (exe.empty())
        throw SshError("SSH needs Windows' OpenSSH Client, which isn't installed. Add it in Settings > System > Optional features.");
    CheckWord(ssh.host, "host");
    if (!ssh.user.empty()) CheckWord(ssh.user, "user name");
    CheckWord(targetHost, "tunnel's database host");
    if (ssh.auth == SshAuth::Key && GetFileAttributesW(ssh.keyFile.c_str()) == INVALID_FILE_ATTRIBUTES)
        throw SshError("The SSH key file \"" + Narrow(ssh.keyFile) + "\" can't be found.");

    auto t = std::make_shared<SshTunnel>();
    t->localPort = FreePort();
    if (!t->localPort) throw SshError("No free local port for the SSH tunnel.");
    const std::wstring target = targetHost.find(L':') != std::wstring::npos ? L"[" + targetHost + L"]" : targetHost;

    std::wstring cmd = Quote(exe) + L" -N -T";
    cmd += L" -p " + std::to_wstring(ssh.port);
    if (!ssh.user.empty()) cmd += L" -l " + ssh.user;
    for (const wchar_t* o : {L"ExitOnForwardFailure=yes", L"ServerAliveInterval=30", L"ServerAliveCountMax=3", L"ConnectTimeout=15",
                             L"StrictHostKeyChecking=accept-new", L"NumberOfPasswordPrompts=1"})
        cmd += std::wstring(L" -o ") + o;
    cmd += L" -o UserKnownHostsFile=" + KnownHostsFile();
    if (ssh.auth == SshAuth::Password) cmd += L" -o PreferredAuthentications=password,keyboard-interactive";
    if (ssh.auth == SshAuth::Key) cmd += L" -o IdentitiesOnly=yes -i " + Quote(ssh.keyFile);
    cmd += L" -L 127.0.0.1:" + std::to_wstring(t->localPort) + L":" + target + L":" + std::to_wstring(targetPort);
    cmd += L" -- " + ssh.host;

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::vector<wchar_t> env = Environment(self, ssh.auth == SshAuth::Agent ? std::wstring() : ssh.secret);

    // stderr (and stdout, which -N leaves empty) into a pipe a thread drains, so ssh never
    // blocks on a full one. stdin is NUL: nothing is ever typed at it.
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE errWrite = nullptr;
    if (!CreatePipe(&t->errRead, &errWrite, &sa, 0)) throw SshError("Couldn't start ssh.");
    SetHandleInformation(t->errRead, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    // Only these two handles go to ssh, even if another thread is starting a process too.
    HANDLE inherit[] = {nul, errWrite};
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<BYTE> attrs(attrSize);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
    InitializeProcThreadAttributeList(list, 1, 0, &attrSize);
    UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul;
    si.StartupInfo.hStdOutput = errWrite;
    si.StartupInfo.hStdError = errWrite;
    si.lpAttributeList = list;

    t->job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(t->job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                        env.data(), nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(list);
    CloseHandle(errWrite);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) throw SshError("Couldn't start ssh.exe (error " + std::to_string(GetLastError()) + ").");
    AssignProcessToJobObject(t->job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    t->process = pi.hProcess;
    t->pid = pi.dwProcessId;

    SshTunnel* raw = t.get();
    t->reader = std::thread([raw] {
        char buffer[1024];
        DWORD got = 0;
        while (ReadFile(raw->errRead, buffer, sizeof buffer, &got, nullptr) && got) {
            std::lock_guard lock(raw->m);
            raw->stderrText.append(buffer, got);
            if (raw->stderrText.size() > 16384) raw->stderrText.erase(0, raw->stderrText.size() - 8192);
        }
    });

    // Up when the forward listens; failed when ssh exits first. ConnectTimeout bounds the
    // network; the rest is a password prompt answered at once.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
        if (Listening(t->pid, t->localPort)) return t;
        if (WaitForSingleObject(t->process, 100) != WAIT_TIMEOUT) {
            if (t->reader.joinable()) t->reader.join();
            const std::string why = Explain(t->Errors());
            throw SshError("SSH to " + Narrow(ssh.host) + " failed: " + (why.empty() ? std::string("ssh exited") : why));
        }
        if (std::chrono::steady_clock::now() > until)
            throw SshError("SSH to " + Narrow(ssh.host) + " didn't open the tunnel within 30 seconds. " + Explain(t->Errors()));
    }
}

}  // namespace

std::wstring SshExePath() {
    wchar_t system[MAX_PATH];
    if (!GetSystemDirectoryW(system, MAX_PATH)) return {};
    std::wstring path = std::wstring(system) + L"\\OpenSSH\\ssh.exe";
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES ? std::wstring() : path;
}

std::shared_ptr<SshTunnel> OpenSshTunnel(const SshSettings& ssh, const std::wstring& targetHost, int targetPort, int& localPort) {
    static std::mutex m;
    static std::map<std::wstring, std::weak_ptr<SshTunnel>> open;
    const std::wstring key = ssh.host + L"|" + std::to_wstring(ssh.port) + L"|" + ssh.user + L"|" +
                             std::to_wstring(static_cast<int>(ssh.auth)) + L"|" + ssh.keyFile + L"|" + targetHost + L"|" +
                             std::to_wstring(targetPort);
    std::lock_guard lock(m);
    if (auto t = open[key].lock(); t && t->Alive()) {
        localPort = t->localPort;
        return t;
    }
    auto t = Launch(ssh, targetHost, targetPort);
    open[key] = t;
    localPort = t->localPort;
    return t;
}

bool RunSshAskpassIfAsked(int& exitCode) {
    wchar_t flag[8] = {};
    if (GetEnvironmentVariableW(kAskpassFlag, flag, 8) == 0 || wcscmp(flag, L"1") != 0) return false;
    exitCode = 1;
    // ssh runs "askpass <prompt>". Only a password or a passphrase is answered: a yes/no
    // question (a host key) is refused, never agreed to.
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring prompt = argv && argc >= 2 ? argv[1] : L"";
    LocalFree(argv);
    std::transform(prompt.begin(), prompt.end(), prompt.begin(), ::towlower);
    if (prompt.find(L"password") == std::wstring::npos && prompt.find(L"passphrase") == std::wstring::npos) return true;
    std::wstring hex(4096, L'\0');
    const DWORD n = GetEnvironmentVariableW(kSecretVar, hex.data(), static_cast<DWORD>(hex.size()));
    if (n == 0 || n >= hex.size()) return true;
    hex.resize(n);
    std::vector<BYTE> blob = Unhex(hex);
    DATA_BLOB in{static_cast<DWORD>(blob.size()), blob.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return true;
    std::wstring secret(reinterpret_cast<const wchar_t*>(out.pbData), out.cbData / sizeof(wchar_t));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    std::string line = Narrow(secret) + "\n";
    SecureZeroMemory(secret.data(), secret.size() * sizeof(wchar_t));
    DWORD wrote = 0;
    const HANDLE outHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    if (outHandle && outHandle != INVALID_HANDLE_VALUE && WriteFile(outHandle, line.data(), static_cast<DWORD>(line.size()), &wrote, nullptr))
        exitCode = 0;
    SecureZeroMemory(line.data(), line.size());
    return true;
}

}  // namespace sqc
