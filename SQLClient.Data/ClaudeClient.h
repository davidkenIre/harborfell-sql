#pragma once

// The Claude API over HTTP (issues #13, #15). There is no official C++ SDK, so this is
// WinHTTP: in Windows already, so the installer stays one exe with no new DLLs, and it picks
// up the system proxy settings the way the user's browser does.
//
// One ClaudeRequest is one streamed POST /v1/messages on its own thread. Like Session, it
// never calls the UI: it queues the server-sent events and calls notify (which posts a window
// message); the UI drains them on its own thread with Take.

#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace sqc {

class ClaudeRequest {
public:
    struct Event {
        std::string name, data;
    };
    // The end of the request, once Take reports it finished.
    struct Outcome {
        int status = 0;            // HTTP status; 0 = no response (network failure, cancelled)
        std::string errorBody;     // the response body when status is not 200
        std::wstring networkError; // when status is 0
        std::string requestId;     // the API's request-id header, for the log
        bool cancelled = false;
    };

    ClaudeRequest(std::wstring apiKey, std::string body, std::function<void()> notify);
    ~ClaudeRequest();  // cancels; never waits for the network
    ClaudeRequest(const ClaudeRequest&) = delete;
    ClaudeRequest& operator=(const ClaudeRequest&) = delete;

    void Cancel();
    // Moves the waiting events into `events`; true once the request has finished and every
    // event has been taken, with `outcome` filled in.
    bool Take(std::vector<Event>& events, Outcome& outcome);

private:
    struct State;
    std::shared_ptr<State> state_;
};

// Checks a key with GET /v1/models (no tokens used). Blocking: call it off the UI thread.
// Returns the HTTP status, or 0 with `message` set when the API could not be reached.
int TestApiKey(const std::wstring& apiKey, std::wstring& message);

// The API key, DPAPI-encrypted for the Windows user in HKCU\Software\HarborfellSQL
// (AssistantKey), as saved connection passwords are. Never shown again once saved.
std::wstring LoadApiKey();
void SaveApiKey(const std::wstring& key);
void RemoveApiKey();
bool HasApiKey();

}  // namespace sqc
