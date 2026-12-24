#include "ClaudeClient.h"

#include <windows.h>
#include <dpapi.h>
#include <winhttp.h>

#include <mutex>

#include "AppPaths.h"
#include "Assistant.h"

namespace sqc {

namespace {

constexpr wchar_t kHost[] = L"api.anthropic.com";
constexpr wchar_t kUserAgent[] = L"HarborfellSQL/1.0";
// The API version these requests are written against (see Docs/engineering-notes.md).
constexpr wchar_t kApiVersion[] = L"2026-10-21";
// Server-side refusal fallback (assistant::BuildRequestBody's "fallbacks": "default").
constexpr wchar_t kBeta[] = L"server-side-fallback-2026-07-01";

const std::wstring& SettingsKeyName() { static const std::wstring k = sqc::SettingsKey(); return k; }  // issue #131
constexpr wchar_t kKeyValue[] = L"AssistantKey";

std::wstring SystemMessage(DWORD code) {
    if (code == ERROR_WINHTTP_TIMEOUT) return L"The Claude API did not answer in time.";
    if (code == ERROR_WINHTTP_NAME_NOT_RESOLVED) return L"api.anthropic.com could not be found: check the network connection.";
    if (code == ERROR_WINHTTP_CANNOT_CONNECT) return L"Could not connect to api.anthropic.com: check the network or proxy.";
    if (code == ERROR_WINHTTP_CONNECTION_ERROR) return L"The connection to the Claude API was dropped.";
    if (code == ERROR_WINHTTP_SECURE_FAILURE) return L"The secure connection to the Claude API failed (TLS).";
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   GetModuleHandleW(L"winhttp.dll"), code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring out = text ? text : L"";
    if (text) LocalFree(text);
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L' ')) out.pop_back();
    return L"Network error " + std::to_wstring(code) + (out.empty() ? L"" : L": " + out);
}

struct Handle {
    HINTERNET h = nullptr;
    Handle() = default;
    explicit Handle(HINTERNET handle) : h(handle) {}
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

HINTERNET OpenSession() {
    HINTERNET s = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return nullptr;
    // Resolve, connect, send, receive. The receive timeout is per read, not for the whole
    // reply: a stream sends pings while the model thinks, so a long answer never trips it.
    WinHttpSetTimeouts(s, 15000, 15000, 30000, 120000);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(s, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    return s;
}

int StatusOf(HINTERNET request) {
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
                        &size, WINHTTP_NO_HEADER_INDEX);
    return static_cast<int>(status);
}

std::string HeaderOf(HINTERNET request, const wchar_t* name) {
    wchar_t buf[256]{};
    DWORD size = sizeof(buf);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, buf, &size, WINHTTP_NO_HEADER_INDEX)) return {};
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out += static_cast<char>(*p < 128 ? *p : '?');
    return out;
}

}  // namespace

struct ClaudeRequest::State {
    std::mutex lock;
    std::vector<Event> events;
    Outcome outcome;
    bool finished = false;
    bool cancelled = false;
    HINTERNET request = nullptr;  // so Cancel can close it from the UI thread
    std::function<void()> notify;

    void Push(Event e) {
        bool wasEmpty;
        {
            std::lock_guard l(lock);
            wasEmpty = events.empty();
            events.push_back(std::move(e));
        }
        if (wasEmpty && notify) notify();
    }
    void Finish(Outcome o) {
        {
            std::lock_guard l(lock);
            o.cancelled = cancelled;
            outcome = std::move(o);
            finished = true;
        }
        if (notify) notify();
    }
};

ClaudeRequest::ClaudeRequest(std::wstring apiKey, std::string body, std::function<void()> notify)
    : state_(std::make_shared<State>()) {
    state_->notify = std::move(notify);
    // The thread owns a reference to the state, not to this object: the UI can drop a request
    // (Stop, New chat, closing the tab) without waiting for the network to notice.
    std::thread([state = state_, key = std::move(apiKey), body = std::move(body)]() mutable {
        Outcome o;
        Handle session(OpenSession());
        if (!session.h) {
            o.networkError = SystemMessage(GetLastError());
            state->Finish(std::move(o));
            return;
        }
        Handle connect(WinHttpConnect(session.h, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
        HINTERNET request = connect.h ? WinHttpOpenRequest(connect.h, L"POST", L"/v1/messages", nullptr, WINHTTP_NO_REFERER,
                                                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                      : nullptr;
        if (!request) {
            o.networkError = SystemMessage(GetLastError());
            state->Finish(std::move(o));
            return;
        }
        {
            std::lock_guard l(state->lock);
            if (state->cancelled) {
                WinHttpCloseHandle(request);
                state->Finish(std::move(o));
                return;
            }
            state->request = request;
        }
        std::wstring headers = L"content-type: application/json\r\naccept: text/event-stream\r\nanthropic-version: ";
        headers += kApiVersion;
        headers += L"\r\nanthropic-beta: ";
        headers += kBeta;
        headers += L"\r\nx-api-key: " + key + L"\r\n";
        SecureZeroMemory(key.data(), key.size() * sizeof(wchar_t));

        bool ok = WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1L), body.data(),
                                     static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
                  WinHttpReceiveResponse(request, nullptr);
        SecureZeroMemory(headers.data(), headers.size() * sizeof(wchar_t));
        DWORD error = ok ? 0 : GetLastError();
        if (ok) {
            o.status = StatusOf(request);
            o.requestId = HeaderOf(request, L"request-id");
            assistant::SseParser parser;
            std::string buffer(16384, '\0');
            for (;;) {
                DWORD read = 0;
                if (!WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) {
                    error = GetLastError();
                    break;
                }
                if (read == 0) break;  // the end of the response
                const std::string_view chunk(buffer.data(), read);
                if (o.status == 200)
                    parser.Feed(chunk, [&](const std::string& name, const std::string& data) { state->Push({name, data}); });
                else if (o.errorBody.size() < 65536)
                    o.errorBody.append(chunk);
            }
        }
        bool cancelled;
        {
            std::lock_guard l(state->lock);
            cancelled = state->cancelled;
            if (state->request) WinHttpCloseHandle(state->request);  // else Cancel closed it
            state->request = nullptr;
        }
        if (error && !cancelled) {
            o.networkError = SystemMessage(error);
            if (o.status == 200) o.status = 0;  // a stream cut off part way is a network failure
        }
        state->Finish(std::move(o));
    }).detach();
}

ClaudeRequest::~ClaudeRequest() {
    Cancel();
    std::lock_guard l(state_->lock);
    state_->notify = nullptr;  // the UI has stopped listening
}

void ClaudeRequest::Cancel() {
    std::lock_guard l(state_->lock);
    state_->cancelled = true;
    // Closing the request handle from another thread is WinHTTP's way to abort a blocking
    // send or read: the worker's call fails at once and it winds down.
    if (state_->request) {
        WinHttpCloseHandle(state_->request);
        state_->request = nullptr;
    }
}

bool ClaudeRequest::Take(std::vector<Event>& events, Outcome& outcome) {
    std::lock_guard l(state_->lock);
    events.insert(events.end(), std::make_move_iterator(state_->events.begin()), std::make_move_iterator(state_->events.end()));
    state_->events.clear();
    if (state_->finished) outcome = state_->outcome;
    return state_->finished;
}

int TestApiKey(const std::wstring& apiKey, std::wstring& message) {
    Handle session(OpenSession());
    Handle connect(session.h ? WinHttpConnect(session.h, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr);
    Handle request(connect.h ? WinHttpOpenRequest(connect.h, L"GET", L"/v1/models?limit=1", nullptr, WINHTTP_NO_REFERER,
                                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                             : nullptr);
    if (!request.h) {
        message = SystemMessage(GetLastError());
        return 0;
    }
    std::wstring headers = L"anthropic-version: " + std::wstring(kApiVersion) + L"\r\nx-api-key: " + apiKey + L"\r\n";
    const bool ok = WinHttpSendRequest(request.h, headers.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(request.h, nullptr);
    SecureZeroMemory(headers.data(), headers.size() * sizeof(wchar_t));
    if (!ok) {
        message = SystemMessage(GetLastError());
        return 0;
    }
    const int status = StatusOf(request.h);
    std::string body;
    std::string buffer(8192, '\0');
    DWORD read = 0;
    while (WinHttpReadData(request.h, buffer.data(), static_cast<DWORD>(buffer.size()), &read) && read && body.size() < 65536)
        body.append(buffer.data(), read);
    message = status == 200 ? L"The key works." : assistant::DescribeHttpError(status, body);
    return status;
}

std::wstring LoadApiKey() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKeyName().c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
    DWORD size = 0;
    std::wstring out;
    if (RegGetValueW(key, nullptr, kKeyValue, RRF_RT_REG_BINARY, nullptr, nullptr, &size) == ERROR_SUCCESS && size) {
        std::vector<BYTE> blob(size);
        if (RegGetValueW(key, nullptr, kKeyValue, RRF_RT_REG_BINARY, nullptr, blob.data(), &size) == ERROR_SUCCESS) {
            DATA_BLOB in{size, blob.data()}, plain{};
            if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
                out.assign(reinterpret_cast<const wchar_t*>(plain.pbData), plain.cbData / sizeof(wchar_t));
                SecureZeroMemory(plain.pbData, plain.cbData);
                LocalFree(plain.pbData);
            }
        }
    }
    RegCloseKey(key);
    return out;
}

void SaveApiKey(const std::wstring& apiKey) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKeyName().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    DATA_BLOB in{static_cast<DWORD>(apiKey.size() * sizeof(wchar_t)), reinterpret_cast<BYTE*>(const_cast<wchar_t*>(apiKey.data()))};
    DATA_BLOB out{};
    if (CryptProtectData(&in, L"Harborfell SQL assistant key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        RegSetValueExW(key, kKeyValue, 0, REG_BINARY, out.pbData, out.cbData);
        LocalFree(out.pbData);
    }
    RegCloseKey(key);
}

void RemoveApiKey() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKeyName().c_str(), 0, KEY_WRITE, &key) != ERROR_SUCCESS) return;
    RegDeleteValueW(key, kKeyValue);
    RegCloseKey(key);
}

bool HasApiKey() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKeyName().c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    DWORD size = 0;
    const bool has = RegGetValueW(key, nullptr, kKeyValue, RRF_RT_REG_BINARY, nullptr, nullptr, &size) == ERROR_SUCCESS && size > 0;
    RegCloseKey(key);
    return has;
}

}  // namespace sqc
