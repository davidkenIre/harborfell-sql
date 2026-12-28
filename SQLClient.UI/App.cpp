#include "App.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <thread>

#include "AppPaths.h"
#include "AppVersion.h"
#include "Engines.h"
#include "FileLog.h"
#include "Format.h"
#include "OracleDebugger.h"
#include "ShellOps.h"
#include "Text.h"
#include "resource.h"

using sqc::Narrow;
using sqc::Widen;

namespace {

constexpr UINT_PTR kTimerAnimation = 1, kTimerCaret = 2, kTimerRun = 3, kTimerMonitor = 4;
constexpr float kCaptionButtonWidth = 46;
// Issue #35: where Report an Issue goes. A page on the product's own site, not a tracker's URL
// (issue #102): this repository is private, so its new-issue page was a 404 for everyone else,
// and wherever public feedback ends up (issue #101) the site can send /feedback/ there without
// every installed copy having to change.
constexpr wchar_t kReportIssueUrl[] = L"https://harborfell.com/feedback/";
const Id kSearchId = MakeId("title.search");

// DWM attributes newer than some SDKs name.
constexpr DWORD kDwmUseImmersiveDarkMode = 20;
constexpr DWORD kDwmWindowCornerPreference = 33;
constexpr DWORD kDwmSystemBackdropType = 38;
constexpr int kDwmBackdropMainWindow = 2;  // Mica
constexpr int kDwmCornerRound = 2;

// Dark context menus. Win32 menus only follow dark mode through uxtheme's undocumented
// SetPreferredAppMode/FlushMenuThemes (ordinals 135/136) - the same calls Explorer and
// Notepad make. Looked up by ordinal and skipped if absent, so a future Windows that drops
// them just gets light menus rather than a crash. (Same as DiskSpaceMap.)
enum class PreferredAppMode { Default, AllowDark, ForceDark, ForceLight };
using SetPreferredAppModeFn = PreferredAppMode(WINAPI*)(PreferredAppMode);
using FlushMenuThemesFn = void(WINAPI*)();
using AllowDarkModeForWindowFn = bool(WINAPI*)(HWND, bool);

std::wstring TabsDirectory() {
    const std::wstring dir = sqc::LocalDataFolder();  // issue #131: the profile's folder
    return dir.empty() ? dir : dir + L"\\Tabs";
}

std::wstring Preview(std::wstring_view sql, size_t max = 80) {
    std::wstring s;
    for (wchar_t c : sqc::TrimView(sql)) {
        if (c == L'\r') continue;
        if (c == L'\n' || c == L'\t') c = L' ';
        if (c == L' ' && !s.empty() && s.back() == L' ') continue;
        s += c;
        if (s.size() >= max) {
            s += L"\u2026";
            break;
        }
    }
    return s;
}

}  // namespace

std::wstring Document::DisplayTitle() const { return title; }

void DrawAppMark(Ui& ui, float x, float y, float size) {
    // Build\NewAppIcon.ps1's 16px frame, on the same 16-unit grid and from the same constants:
    // a database cylinder whose side is a fell rising out of harbour water, under an amber lid
    // (issue #137; it replaced the cut ironbark log of issue #80). The script draws the shore
    // and rim as sampled polygons for exactly this reason, so the two cannot differ. Its pale
    // shoreline and lid ring start at 20 and 32px, so neither belongs at this size.
    constexpr float cx = 8, rx = 6.5f, ry = 2.5f, topY = 3, bottomY = 13, shoreY = 9.8f;
    constexpr D2D1_POINT_2F ridge[] = {{1.5f, 9.5f}, {5.3f, 6.7f}, {7.4f, 8.4f}, {10.2f, 6.1f}, {14.5f, 9.1f}};
    constexpr int arcSteps = 24;
    const float u = size / 16;
    auto at = [&](float gx, float gy) { return D2D1::Point2F(x + gx * u, y + gy * u); };
    // The lower half of an ellipse of the cylinder's width centred at centreY, appended.
    auto arc = [&](std::vector<D2D1_POINT_2F>& out, float centreY, bool leftToRight) {
        for (int i = 0; i <= arcSteps; ++i) {
            const float a = 3.14159265f * static_cast<float>(leftToRight ? i : arcSteps - i) / arcSteps;
            out.push_back(at(cx - rx * std::cos(a), centreY + ry * std::sin(a)));
        }
    };
    const Color sky = Rgb(0x3A86A8), fell = Rgb(0x7C5433), water = Rgb(0x245C78), lid = Rgb(0xD97706);
    ui.Fill(D2D1::RectF(x + (cx - rx) * u, y + topY * u, x + (cx + rx) * u, y + bottomY * u), sky);
    ui.dc->FillEllipse(D2D1::Ellipse(at(cx, bottomY), rx * u, ry * u), ui.Brush(sky));
    std::vector<D2D1_POINT_2F> shape;
    for (const auto& p : ridge) shape.push_back(at(p.x, p.y));
    arc(shape, shoreY, false);
    ui.FillPolygon(shape, fell);
    shape.clear();
    arc(shape, shoreY, true);
    arc(shape, bottomY, false);
    ui.FillPolygon(shape, water);
    ui.dc->FillEllipse(D2D1::Ellipse(at(cx, topY), rx * u, ry * u), ui.Brush(lid));
}

wchar_t ObjectGlyph(sqc::ObjectType type) {
    switch (type) {
        case sqc::ObjectType::Table: return L'\uE80A';      // grid
        case sqc::ObjectType::View: return L'\uE7B3';       // eye
        case sqc::ObjectType::Procedure: return L'\uE943';  // code
        case sqc::ObjectType::Function: return L'\uE8EF';   // calculator
        case sqc::ObjectType::Trigger: return L'\uE945';    // lightning
        case sqc::ObjectType::Index: return L'\uE8FD';      // list
        case sqc::ObjectType::Package: return L'\uE7B8';    // package
        case sqc::ObjectType::Sequence: return L'\uE8CB';   // sort (an ascending series)
        case sqc::ObjectType::Type: return L'\uE71D';       // building blocks
        case sqc::ObjectType::Event: return L'\uE787';      // calendar: it runs on a schedule
    }
    return L'\uE80A';
}

App::App() : connections_(*this) {
    QueryPerformanceFrequency(&clockFrequency_);
    QueryPerformanceCounter(&clockStart_);
    ws_ = &AddWorkspace();  // the unconnected workspace: ws_ is never null
}

App::~App() {
    // A debug run's commands hold the engine; breaking its target ends the run, and the engine,
    // released by the last of them, rolls back and closes its sessions (issue #49).
    if (debug_ && debug_->engine) debug_->engine->Interrupt();
    // The process is ending: cancel whatever runs and close the sessions here, on this thread,
    // so connections are closed properly (a server-side transaction rolls back now rather
    // than when the server notices the socket died).
    for (auto& w : workspaces)
        if (w->session_) {
            w->session_->Cancel();
            w->session_.reset();
        }
    RemoveExportFolders();  // the Database export page's temporary copies (issue #28)
}

double App::Now() const {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - clockStart_.QuadPart) / static_cast<double>(clockFrequency_.QuadPart);
}

int App::Run(HINSTANCE instance, int show) {
    settings.Load();
    breakpoints_ = sqc::debug::LoadBreakpoints(settings.breakpoints);  // issue #50
    callValues_ = sqc::call::LoadValues(settings.callValues);         // issue #51
    for (const std::string& w : sqc::debug::SplitLines(Narrow(settings.watches)))  // issue #52
        if (!w.empty()) watches_.push_back(w);
    assistantKey = sqc::HasApiKey();
    copilotPath = sqc::FindCopilot();  // issue #105
    autocommit = settings.autocommit;
    navWidth_ = settings.navExpanded ? kNavExpandedWidth : kNavCompactWidth;
    ReloadProfiles();
    if (!CreateMainWindow(instance, show)) return 1;
    RestoreTabs(*ws_);  // the unconnected tabs; a connection's own come back when it opens
    if (docs.empty()) NewDocument();
    // Like Toad: the app opens on its login - the Connections page since issue #74. Escape
    // leaves you at an unconnected editor. Issue #75: on the tab it was left on, which may be
    // Instances (the form is still made ready, for a click on the Connections tab).
    const bool instancesTab = settings.connectionsTabInstances;
    OpenConnections();
    if (instancesTab) Navigate(Page::Instances);
    // After the window exists: the answer comes back as a dialog over the Connections page.
    if (!OfferRemoveMachineInstall()) CheckForUpdate();  // issue #31: one prompt at a time

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

bool App::CreateMainWindow(HINSTANCE instance, int show) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"HarborfellSQL";
    RegisterClassExW(&wc);

    const UINT systemDpi = GetDpiForSystem();
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int w = std::min(MulDiv(1400, systemDpi, 96), static_cast<int>(work.right - work.left));
    const int h = std::min(MulDiv(900, systemDpi, 96), static_cast<int>(work.bottom - work.top));
    const int x = work.left + (work.right - work.left - w) / 2;
    const int y = work.top + (work.bottom - work.top - h) / 2;

    // WS_EX_NOREDIRECTIONBITMAP: there is no GDI surface; everything the window shows comes
    // from the DirectComposition visual (see Graphics.h).
    // No WS_SYSMENU (issue #32): with the frame extended over the whole window (below), Windows
    // still draws its own minimise/maximise/close buttons in that glass, a few pixels off the
    // ones PaintCaptionButtons draws, so every glyph looked doubled. Without the system menu
    // Windows draws no caption buttons at all. Alt+F4, taskbar minimise/close and snap still
    // work - they hang off the min/max boxes and the thick frame, which stay. Only the
    // Alt+Space menu goes, which the app never offered. (Rejected: dropping our buttons for
    // Windows' own - their size and hover would not match the title bar's height or theme.)
    hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"Harborfell SQL", WS_OVERLAPPEDWINDOW & ~WS_SYSMENU, x, y, w, h,
                            nullptr, nullptr, instance, this);
    if (!hwnd_) return false;

    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    const int backdropType = kDwmBackdropMainWindow;
    backdrop_ = SUCCEEDED(DwmSetWindowAttribute(hwnd_, kDwmSystemBackdropType, &backdropType, sizeof(backdropType)));
    const int corner = kDwmCornerRound;
    DwmSetWindowAttribute(hwnd_, kDwmWindowCornerPreference, &corner, sizeof(corner));
    ApplyTheme();

    if (!gfx_.Initialize(hwnd_) || !ui.Initialize(gfx_.DWrite())) {
        MessageBoxW(nullptr, L"Harborfell SQL needs Direct2D, which is not available on this PC.", L"Harborfell SQL",
                    MB_ICONERROR);
        return false;
    }
    gfx_.SetDpi(static_cast<float>(GetDpiForWindow(hwnd_)));
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    if (settings.hasPlacement && MonitorFromRect(&settings.normalRect, MONITOR_DEFAULTTONULL)) {
        WINDOWPLACEMENT wp{sizeof(wp)};
        wp.rcNormalPosition = settings.normalRect;
        wp.showCmd = settings.maximized ? SW_SHOWMAXIMIZED : (show == SW_SHOWMINIMIZED ? SW_SHOWMINIMIZED : SW_SHOWNORMAL);
        SetWindowPlacement(hwnd_, &wp);
    } else {
        ShowWindow(hwnd_, show);
    }
    UpdateWindow(hwnd_);
    StartMcpHost();
    return true;
}

// Issue #98: answers the "--mcp" helper for the connections switched on for agents. It runs
// whether or not any is (the list is read for each request, so switching one on needs no
// restart), and answers nothing for the rest. Each call is logged and added to History, on
// this thread, as "AI agent (MCP)".
void App::StartMcpHost() {
    const HWND hwnd = hwnd_;
    mcpHost_ = std::make_unique<sqc::McpHost>(
        [] { return sqc::ProfileStore().Load(); },
        [this, hwnd](const sqc::McpCallRecord& r) {
            auto* posted = new std::function<void()>([this, r] {
                FileLog::Write(L"MCP %s on %s: %s (%s)", Widen(r.tool).c_str(), r.connection.c_str(), Widen(r.summary).c_str(),
                               r.ok ? L"ok" : L"failed");
                sqc::HistoryEntry h;
                h.when = static_cast<int64_t>(std::time(nullptr));
                h.connection = r.connection;
                // A query is listed as itself, so it can be opened and run again from History;
                // any other tool as a comment naming it and what it was asked.
                sqc::json::Value input;
                try {
                    input = sqc::json::Parse(r.input);
                } catch (...) {
                }
                const std::string sql = input.Get("sql").AsString();
                h.sql = !sql.empty() ? Widen(sql) : Widen("-- AI agent (MCP): " + r.tool + " " + r.input);
                h.seconds = r.seconds;
                h.ok = r.ok;
                h.message = L"AI agent (MCP): " + Widen(r.summary);
                history.Add(h);
                ++historyRevision;
            });
            if (!PostMessageW(hwnd, WM_APP_CALLBACK, 0, reinterpret_cast<LPARAM>(posted))) delete posted;
        });
    mcpHost_->Start();
}

LRESULT CALLBACK App::WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        app->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!app) return DefWindowProcW(hwnd, message, wParam, lParam);
    // The equivalent of the house DispatcherUnhandledException handler: a C++ exception in a
    // message handler is logged and the message dropped, rather than taking the app down.
    try {
        return app->Handle(message, wParam, lParam);
    } catch (const std::exception& e) {
        FileLog::Write(L"Unhandled exception in message 0x%04X: %S", message, e.what());
        app->inFrame_ = false;
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

LRESULT App::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
    const float toDip = 96.0f / gfx_.Dpi();
    switch (message) {
        case WM_NCCALCSIZE:
            if (wParam) {
                // Keep the default left/right/bottom borders (the invisible resize zones on
                // Windows 11) but take the caption away: the app draws its own title bar.
                auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                const LONG top = p->rgrc[0].top;
                DefWindowProcW(hwnd_, message, wParam, lParam);
                p->rgrc[0].top = top;
                if (IsZoomed(hwnd_)) {
                    const UINT dpi = GetDpiForWindow(hwnd_);
                    p->rgrc[0].top += GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                }
                return 0;
            }
            break;

        case WM_NCHITTEST:
            return HitTest({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});

        case WM_NCMOUSEMOVE: {
            const int hover = (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) ? static_cast<int>(wParam) : 0;
            if (hover != captionHover_) {
                captionHover_ = hover;
                Invalidate();
            }
            if (ui.in.mouseX > -1000) {
                ui.in.mouseX = ui.in.mouseY = -10000;
                Invalidate();
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
            TrackMouseEvent(&tme);
            if (hover) return 0;
            break;
        }
        case WM_NCMOUSELEAVE:
            captionHover_ = 0;
            captionPressed_ = 0;
            Invalidate();
            break;
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) {
                captionPressed_ = static_cast<int>(wParam);
                Invalidate();
                return 0;
            }
            if (searchOpen) {  // a click on the title bar closes the search flyout
                searchOpen = false;
                Invalidate();
            }
            break;
        case WM_NCLBUTTONUP:
            if (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) {
                if (captionPressed_ == static_cast<int>(wParam)) {
                    if (wParam == HTMINBUTTON)
                        ShowWindow(hwnd_, SW_MINIMIZE);
                    else if (wParam == HTMAXBUTTON)
                        ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
                    else
                        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                }
                captionPressed_ = 0;
                Invalidate();
                return 0;
            }
            break;

        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                gfx_.Resize(LOWORD(lParam), HIWORD(lParam));
                Render();
            }
            return 0;

        case WM_DPICHANGED: {
            gfx_.SetDpi(static_cast<float>(HIWORD(wParam)));
            const RECT* r = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 96;
            mmi->ptMinTrackSize = {MulDiv(900, dpi, 96), MulDiv(600, dpi, 96)};
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            Render();
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;

        case WM_ACTIVATE:
            active_ = LOWORD(wParam) != WA_INACTIVE;
            if (!active_) {  // as a menu closes when its window loses the focus
                CloseBranchFlyout();
                CloseMenu();
            }
            Invalidate();
            break;

        case WM_MOUSEMOVE: {
            ui.in.mouseX = GET_X_LPARAM(lParam) * toDip;
            ui.in.mouseY = GET_Y_LPARAM(lParam) * toDip;
            if (captionHover_) captionHover_ = 0;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
            // A drag (text selection, splitter, column resize) renders every move at once so
            // it tracks the mouse; plain hover can wait for the next paint.
            if (ui.in.leftDown)
                FrameNow();
            else
                Invalidate();
            return 0;
        }
        case WM_MOUSELEAVE:
            ui.in.mouseX = ui.in.mouseY = -10000;
            Invalidate();
            return 0;

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            SetCapture(hwnd_);
            ui.in.mouseX = GET_X_LPARAM(lParam) * toDip;
            ui.in.mouseY = GET_Y_LPARAM(lParam) * toDip;
            ui.in.leftDown = true;
            ui.in.leftPressed = true;
            ui.in.doubleClick = message == WM_LBUTTONDBLCLK;
            ui.in.ctrl = GetKeyState(VK_CONTROL) < 0;
            ui.in.shift = GetKeyState(VK_SHIFT) < 0;
            FrameNow();
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            ui.in.mouseX = GET_X_LPARAM(lParam) * toDip;
            ui.in.mouseY = GET_Y_LPARAM(lParam) * toDip;
            ui.in.leftDown = false;
            ui.in.leftReleased = true;
            FrameNow();
            return 0;
        case WM_CAPTURECHANGED:
            if (ui.in.leftDown) {
                ui.in.leftDown = false;
                ui.in.leftReleased = true;
                FrameNow();
            }
            return 0;
        case WM_MBUTTONUP:
            ui.in.mouseX = GET_X_LPARAM(lParam) * toDip;
            ui.in.mouseY = GET_Y_LPARAM(lParam) * toDip;
            ui.in.middleReleased = true;
            FrameNow();
            return 0;
        case WM_RBUTTONUP:
            ui.in.mouseX = GET_X_LPARAM(lParam) * toDip;
            ui.in.mouseY = GET_Y_LPARAM(lParam) * toDip;
            ui.in.rightReleased = true;
            ui.in.ctrl = GetKeyState(VK_CONTROL) < 0;
            ui.in.shift = GetKeyState(VK_SHIFT) < 0;
            FrameNow();
            return 0;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd_, &pt);
            ui.in.mouseX = pt.x * toDip;
            ui.in.mouseY = pt.y * toDip;
            ui.in.shift = GetKeyState(VK_SHIFT) < 0;
            const float notches = GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA);
            (message == WM_MOUSEWHEEL ? ui.in.wheel : ui.in.hwheel) += notches;
            FrameNow();
            return 0;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            ui.in.ctrl = GetKeyState(VK_CONTROL) < 0;
            ui.in.shift = GetKeyState(VK_SHIFT) < 0;
            if (HandleShortcut(static_cast<UINT>(wParam))) {
                RunDeferred();
                // A frame now, not at the next WM_PAINT: Windows delivers paint after queued input,
                // so text typed straight after Ctrl+N arrived before the new tab's editor had been
                // drawn and claimed the keyboard, and was dropped (issue #55).
                FrameNow();
                return 0;
            }
            if (message == WM_SYSKEYDOWN) break;  // Alt+F4, Alt+Space and friends
            ui.in.keys.push_back(static_cast<UINT>(wParam));
            FrameNow();
            return 0;
        case WM_CHAR:
            if (swallowSpace_) {
                swallowSpace_ = false;
                if (wParam == L' ') return 0;
            }
            if (TerminalFocused()) {  // issue #36: every character, control codes included
                TerminalChar(static_cast<wchar_t>(wParam));
                return 0;
            }
            if (ui.IsTextBoxFocused()) {
                ui.in.chars += static_cast<wchar_t>(wParam);
                FrameNow();
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, ui.CursorShape() ? ui.CursorShape() : ui.OverTextInput() ? IDC_IBEAM : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_TIMER:
            Invalidate();
            return 0;

        case WM_SETTINGCHANGE:
            if (lParam && wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0) ApplyTheme();
            break;

        case WM_APP_SESSION:
            OnSessionEvents(static_cast<uint64_t>(wParam));  // wParam: the workspace whose session it is
            return 0;
        case WM_APP_TESTED: {
            std::unique_ptr<sqc::TestResult> result(reinterpret_cast<sqc::TestResult*>(lParam));
            connections_.OnTested(static_cast<int>(wParam), *result);
            Invalidate();
            return 0;
        }
        case WM_APP_ASSISTANT:
            OnAssistantEvents();
            return 0;
        case WM_APP_TERMINAL:
            OnTerminalEvents(static_cast<uint64_t>(wParam));
            return 0;
        case WM_APP_CALLBACK: {
            // Work finished on another thread (the git worker, issue #17) continues here.
            std::unique_ptr<std::function<void()>> then(reinterpret_cast<std::function<void()>*>(lParam));
            if (*then) (*then)();
            Invalidate();
            return 0;
        }
        case WM_APP_KEYTEST: {
            std::unique_ptr<KeyTestResult> result(reinterpret_cast<KeyTestResult*>(lParam));
            keyTesting = false;
            keyTestOk = result->status == 200;
            keyTestMessage = result->message;
            FileLog::Write(L"Assistant key test: HTTP %d", result->status);
            Invalidate();
            return 0;
        }

        case WM_CLOSE:
            // Removing the old per-machine install: its package's util:CloseApplication asks every
            // SQLClient.UI.exe to close, this one (the per-user install asking) included (issue #31).
            if (removingMachineInstall_) {
                FileLog::Write(L"WM_CLOSE ignored while the old installation is being removed");
                return 0;
            }
            RequestClose();
            RunDeferred();
            return 0;
        case WM_DESTROY:
            if (mcpHost_) mcpHost_->Stop();  // issue #98: before the history it reports to goes
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

LRESULT App::HitTest(POINT pt) {
    const LRESULT standard = DefWindowProcW(hwnd_, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
    if (standard != HTCLIENT) return standard;

    POINT cp = pt;
    ScreenToClient(hwnd_, &cp);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const UINT dpi = GetDpiForWindow(hwnd_);
    const int frame = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    if (!IsZoomed(hwnd_) && cp.y < frame) {
        if (cp.x < frame * 2) return HTTOPLEFT;
        if (cp.x >= rc.right - frame * 2) return HTTOPRIGHT;
        return HTTOP;
    }

    const float toDip = 96.0f / gfx_.Dpi();
    const float x = cp.x * toDip, y = cp.y * toDip, w = rc.right * toDip;
    if (y < kTitleBarHeight) {
        // HTMAXBUTTON for the maximise button is what makes Windows 11 show snap layouts.
        if (x >= w - kCaptionButtonWidth) return HTCLOSE;
        if (x >= w - 2 * kCaptionButtonWidth) return HTMAXBUTTON;
        if (x >= w - 3 * kCaptionButtonWidth) return HTMINBUTTON;
        if (dialog_.open) return HTCAPTION;
        if (Contains(hamburgerRect_, x, y) || Contains(searchRect_, x, y) || Contains(pillRect_, x, y) ||
            Contains(reportRect_, x, y))
            return HTCLIENT;
        return HTCAPTION;
    }
    return HTCLIENT;
}

bool App::HandleShortcut(UINT key) {
    const bool ctrl = ui.in.ctrl, shift = ui.in.shift;
    if (menu_.open) return MenuKey(key);  // above the dialogs, as it is drawn (issue #30)
    if (callDialog_.open && !dialog_.open) return CallDialogKey(key);  // issue #51
    if (varDialog_.open && !dialog_.open) return VariablesDialogKey(key);  // issue #87
    if (viewer_.open && !dialog_.open) return ValueViewerKey(key);        // issue #97
    if (importer_.open && !dialog_.open) return ImportDialogKey(key);     // issue #91
    if (designer_.open && !dialog_.open) return DesignerKey(key);         // issue #90
    if (comparer_.open && !dialog_.open) return CompareKey(key);          // issue #95
    if (diagram_.open && !dialog_.open) return DiagramKey(key);           // issue #99
    if (dialog_.open && dialog_.input) {
        // Issue #77: the box has the keys; only Enter and Escape are the dialog's. The user
        // opened this one, so Enter needs no guard against arriving mid-typing.
        if (key == VK_ESCAPE) {
            dialog_.open = false;
            ui.focus = 0;
        } else if (key == VK_RETURN) {
            SubmitDialog();
        } else {
            return false;
        }
        Invalidate();
        return true;
    }
    if (dialog_.open) {
        if (key == VK_ESCAPE) {
            dialog_.open = false;
            if (!dialog_.tertiary.empty()) {
                if (dialog_.onTertiary) Defer(dialog_.onTertiary);
            } else if (dialog_.onSecondary) {
                Defer(dialog_.onSecondary);
            }
        } else if (key == VK_RETURN) {
            // Not in the first moment: a dialog can now open by itself while the user types (the
            // assistant asking to commit or push, issue #63), and an Enter meant for the chat box
            // must not approve it.
            if (Now() - dialog_.openedAt < 0.6) return true;
            dialog_.open = false;
            if (dialog_.onPrimary) Defer(dialog_.onPrimary);
        } else if (key == 'C' && ctrl && dialog_.monospace) {
            SetClipboardText(dialog_.message);
        } else {
            return true;  // everything else is swallowed while a dialog is up
        }
        Invalidate();
        return true;
    }
    // A terminal with the keyboard takes the keys ahead of the shortcuts (issue #36): F5 or
    // Ctrl+N mean what they mean to the program. Only a menu or a dialog comes first.
    if (TerminalFocused()) return TerminalKey(key);
    if (TerminalOverlayKey(key)) return true;  // the terminal's find and rename boxes (issue #39)
    if (EditorFindKey(key)) return true;       // the SQL editor's find bar (issue #83)
    // Code completion (issue #84): the list's keys while it is open, and Ctrl+Space to open it.
    if (CompletionKey(key)) return true;
    if (ctrl && !shift && key == VK_SPACE && page == Page::Editor && !TerminalFocused()) {
        if (Document* d = ActiveDoc(); d && ui.focus == MakeId("editor", reinterpret_cast<uintptr_t>(d))) {
            completion_.dismissedAt = ~0u;
            OpenCompletion(*d, true);
            swallowSpace_ = true;  // the space its WM_CHAR brings
            Invalidate();
            return true;
        }
    }
    // The Connections page's Enter (Connect), Escape (back) and Tab (next field). Not while the
    // search box has the keys; anything else goes on to the shortcuts, as on any page - as a
    // dialog it swallowed them all.
    if (page == Page::Connections && !searchOpen && !ui.IsFocused(kSearchId) && connections_.HandleKey(key)) {
        Invalidate();
        return true;
    }
    if (branchFlyout_.open) return BranchFlyoutKey(key);  // issue #29
    if (searchOpen || ui.IsFocused(kSearchId)) {
        if (key == VK_ESCAPE) {
            searchOpen = false;
            searchText.clear();
            searchResults.clear();
            ui.focus = 0;
            Invalidate();
            return true;
        }
        if (searchOpen && !searchResults.empty()) {
            const int n = static_cast<int>(std::min<size_t>(searchResults.size(), 12));
            if (key == VK_DOWN || key == VK_UP) {
                searchHot = (searchHot + (key == VK_DOWN ? 1 : n - 1)) % n;
                Invalidate();
                return true;
            }
            if (key == VK_RETURN) {
                const sqc::ObjectInfo o = searchResults[std::clamp(searchHot, 0, n - 1)];
                searchOpen = false;
                ui.focus = 0;
                searchText.clear();
                searchResults.clear();
                ShowObject(o);
                return true;
            }
        }
    }

    // While a debug run is showing, F5, F10 and F11 drive it (issue #50) rather than run SQL.
    if (DebugKey(key)) return true;
    // Execution keys work wherever the focus is, as in Toad.
    switch (key) {
        case VK_F9:
            if (shift) Explain(ctrl); else ExecuteCurrent();
            return true;
        case VK_F5:
            RunScript();
            return true;
        case VK_RETURN:
            if (ctrl) {
                shift ? RunScript() : ExecuteCurrent();
                return true;
            }
            break;
        case VK_CANCEL:  // Ctrl+Break
            StopRun();
            return true;
    }
    if (ctrl && shift && key == 'A') {
        ToggleAssistant();
        return true;
    }
    if (ctrl && shift && key == 'F' && page == Page::Editor && !TerminalFocused()) {  // issue #88
        FormatSql();
        return true;
    }
    if (ctrl && shift && key == 'G') {  // as in VS Code (issue #27)
        ToggleSourceControl();
        return true;
    }
    if (ctrl) {
        switch (key) {
            case 'K':
                ui.ClaimFocus(kSearchId);
                searchState.anchor = 0;
                searchState.caret = searchText.size();
                searchState.lastEdit = Now();
                Invalidate();
                UpdateTimers();
                return true;
            case 'N':
                // The new tab's editor takes the keyboard even from the search box or the chat
                // input: Ctrl+N means "let me type a query" (issue #55).
                ui.focus = 0;
                NewDocument();
                Navigate(Page::Editor);
                return true;
            case 'O':
                Defer([this] { OpenFile(); });
                return true;
            case 'S':
                if (Document* d = ActiveDoc()) Defer([this, d, shift] { SaveDocument(*d, shift); });
                return true;
            case 'W':
            case VK_F4:
                if (!docs.empty()) CloseDocument(activeDoc);
                return true;
            case VK_TAB:
                if (docs.size() > 1) {
                    activeDoc = (activeDoc + (shift ? docs.size() - 1 : 1)) % docs.size();
                    Invalidate();
                }
                return true;
        }
        if (key >= '1' && key <= '6' && !ui.IsTextBoxFocused()) {
            Navigate(static_cast<Page>(key - '1'));
            return true;
        }
    }
    if (key == VK_ESCAPE && ui.IsSingleLineFocused()) {
        ui.focus = 0;
        Invalidate();
        return true;
    }
    return false;
}

// -------------------------------------------------------------------------------------------
// Frame

Rect App::ContentRect(float width, float height) const {
    return D2D1::RectF(std::round(navWidth_), kTitleBarHeight, width, height);
}

void App::Render() {
    if (inFrame_ || !hwnd_) return;
    if (IsIconic(hwnd_) || !gfx_.EnsureDevice()) {
        ui.in.ClearTransient();
        return;
    }
    inFrame_ = true;
    ID2D1DeviceContext* dc = gfx_.Context();
    if (boundGeneration_ != gfx_.Generation()) {
        ui.ReleaseDevice();
        boundGeneration_ = gfx_.Generation();
    }
    ui.BindDevice(dc);

    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float toDip = 96.0f / gfx_.Dpi();
    const float w = rc.right * toDip, h = rc.bottom * toDip;

    const double now = Now();
    const double dt = std::clamp(now - lastFrame_, 0.0, 0.05);
    lastFrame_ = now;
    const float navTarget = settings.navExpanded ? kNavExpandedWidth : kNavCompactWidth;
    if (std::abs(navWidth_ - navTarget) > 0.5f)
        navWidth_ += (navTarget - navWidth_) * static_cast<float>(std::min(1.0, dt * 16));
    else
        navWidth_ = navTarget;

    ui.BeginFrame(theme, now);
    if (navWidth_ != navTarget) ui.RequestAnimationFrame();

    gfx_.BindTarget();
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(theme.backdrop ? D2D1::ColorF(0, 0, 0, 0) : theme.windowSolid);
    PaintFrame(w, h);
    ui.DrawOverlays();
    ui.EndFrame();
    const HRESULT hr = dc->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        gfx_.DiscardDevice();
        Invalidate();
    } else {
        gfx_.Present();
    }
    ui.in.ClearTransient();
    inFrame_ = false;
    RunDeferred();
    UpdateTimers();
}

void App::RunDeferred() {
    while (!deferred_.empty()) {
        auto actions = std::move(deferred_);
        deferred_.clear();
        for (auto& action : actions) action();
    }
}

void App::UpdateTimers() {
    auto set = [&](bool want, bool& on, UINT_PTR id, UINT ms) {
        if (want == on) return;
        if (want)
            SetTimer(hwnd_, id, ms, nullptr);
        else
            KillTimer(hwnd_, id);
        on = want;
    };
    bool running = connecting;
    for (const auto& d : docs) running = running || d->running || (d->chat && d->chat->busy);
    set(ui.WantsAnimation(), animationTimer_, kTimerAnimation, 15);
    set(ui.IsTextBoxFocused() && GetForegroundWindow() == hwnd_, caretTimer_, kTimerCaret, 530);
    set(running, runTimer_, kTimerRun, 100);  // elapsed-time counter and progress ring
    // Issue #48: a Monitor page with auto-refresh on wakes once a second to see whether it is
    // due (the page decides, from when its grid last arrived); off otherwise, so an idle app
    // never polls the server.
    const bool monitoring = page == Page::Sessions || page == Page::Locks || page == Page::TopSql;
    set(monitoring && Connected() && settings.monitorRefreshSeconds > 0, monitorTimer_, kTimerMonitor, 1000);
}

void App::PaintFrame(float w, float h) {
    // When the Connections page goes (Connect, Cancel, Esc, a nav click - it has several exits),
    // its last text box keeps the focus and the editor never claims it back, so typing in a new
    // tab went nowhere. Release it on the frame the page goes away.
    if (connectWasOpen_ && page != Page::Connections) ui.focus = 0;
    connectWasOpen_ = page == Page::Connections;
    const bool modal = dialog_.open || callDialog_.open || varDialog_.open || viewer_.open || importer_.open || designer_.open || comparer_.open || diagram_.open;
    // Layer 1 was the connect dialog's; the Connections page is a page now (issue #74).
    ui.inputLayer = menu_.open ? 3 : modal ? 2 : 0;  // menus: issue #30
    ui.layer = 0;

    // The search flyout floats over the page: while the mouse is over it, the page must not
    // see the mouse (it would hover and click what is underneath).
    const float savedX = ui.in.mouseX, savedY = ui.in.mouseY, savedWheel = ui.in.wheel;
    const bool overFlyout = searchOpen && Contains(flyoutRect_, savedX, savedY);
    // The branch dropdown (issue #29) is modal for the mouse, like a menu: nothing under it or
    // around it sees the mouse until it closes, so a click outside it only closes it.
    if (modal) CloseBranchFlyout();
    const bool branchOpen = branchFlyout_.open;
    branchFlyout_.anchorSeen = false;  // the Source control panel sets it if it draws the button
    if (overFlyout || branchOpen) ui.in.mouseX = ui.in.mouseY = -10000;
    if (branchOpen) ui.in.wheel = 0;

    PaintNav(h);
    const Rect content = ContentRect(w, h);
    ui.FillRound(D2D1::RectF(content.left, content.top, w + 16, h + 16), 8, theme.layer);
    ui.StrokeRound(D2D1::RectF(content.left + 0.5f, content.top + 0.5f, w + 16, h + 16), 8, theme.layerStroke);
    ui.PushClip(content);
    switch (page) {
        case Page::Editor: PaintEditorPage(*this, content); break;
        case Page::Schema: PaintSchemaPage(*this, content); break;
        case Page::History: PaintHistoryPage(*this, content); break;
        case Page::Connections: connections_.Paint(content); break;
        case Page::Instances: PaintInstancesPage(*this, content); break;
        case Page::Export: PaintExportPage(*this, content); break;
        case Page::Sessions: PaintMonitorPage(*this, content, sqc::MonitorView::Sessions); break;
        case Page::Locks: PaintMonitorPage(*this, content, sqc::MonitorView::Locks); break;
        case Page::TopSql: PaintMonitorPage(*this, content, sqc::MonitorView::TopSql); break;  // issue #96
        case Page::Settings: PaintSettingsPage(*this, content); break;
    }
    ui.PopClip();
    // Production: a red rule along the top of the work area, so it is never out of sight.
    if (Connected() && current.environment == sqc::Environment::Production)
        ui.Fill(D2D1::RectF(content.left + 8, content.top, w, content.top + 3), theme.EnvironmentColor(current.environment));

    if (!branchOpen) {
        ui.in.mouseX = savedX;
        ui.in.mouseY = savedY;
    }
    PaintTitleBar(w);
    if (searchOpen && !modal) PaintSearchFlyout();
    if (branchOpen) {
        ui.in.mouseX = savedX;
        ui.in.mouseY = savedY;
        ui.in.wheel = savedWheel;
        PaintBranchFlyout(w, h);
    }
    if (callDialog_.open && !dialog_.open) {  // a message over it takes the screen for a moment
        ui.layer = 2;
        PaintCallDialog(w, h);
        ui.layer = 0;
    }
    if (varDialog_.open && !dialog_.open) {  // issue #87
        ui.layer = 2;
        PaintVariablesDialog(w, h);
        ui.layer = 0;
    }
    if (viewer_.open && !dialog_.open) {  // issue #97
        ui.layer = 2;
        PaintValueViewer(w, h);
        ui.layer = 0;
    }
    if (importer_.open && !dialog_.open) {  // issue #91
        ui.layer = 2;
        PaintImportDialog(w, h);
        ui.layer = 0;
    }
    if (designer_.open && !dialog_.open) {  // issue #90
        ui.layer = 2;
        PaintDesigner(w, h);
        ui.layer = 0;
    }
    if (comparer_.open && !dialog_.open) {  // issue #95
        ui.layer = 2;
        PaintCompare(w, h);
        ui.layer = 0;
    }
    if (diagram_.open && !dialog_.open) {  // issue #99
        ui.layer = 2;
        PaintDiagram(w, h);
        ui.layer = 0;
    }
    if (dialog_.open) {
        ui.layer = 2;
        PaintDialog(w, h);
        ui.layer = 0;
    }
    if (menu_.open) {  // over everything, the dialogs included
        ui.layer = 3;
        PaintMenu(w, h);
        ui.layer = 0;
    }
}

void App::PaintTitleBar(float w) {
    const Theme& t = theme;
    hamburgerRect_ = MakeRect(4, 6, 40, 36);
    if (ui.Button(MakeId("title.nav"), hamburgerRect_, L"", L'\uE700', ButtonStyle::Subtle)) {
        settings.navExpanded = !settings.navExpanded;
        settings.Save();
    }

    const float markX = 56;
    DrawAppMark(ui, markX, kTitleBarHeight / 2 - 8, 16);
    const wchar_t* title = L"Harborfell SQL";
    const float titleW = ui.Measure(title, Font::Caption);
    ui.Text(title, D2D1::RectF(markX + 28, 0, markX + 28 + titleW + 4, kTitleBarHeight), Font::Caption,
            active_ ? t.text : t.textTertiary);
    // The version, as vMajor.Minor.Build, so a screenshot or a bug report says which build it
    // was without opening Settings.
    const std::wstring version = std::wstring(L"v") + AppVersion();
    const float versionX = markX + 28 + titleW + 10;
    ui.Text(version, D2D1::RectF(versionX, 0, versionX + ui.Measure(version, Font::Caption) + 4, kTitleBarHeight), Font::Caption,
            t.textTertiary);

    // The feedback link (issue #35), beside the caption buttons: harborfell.com/feedback in the
    // browser, which leads to the public issue forms (issue #101). A link rather than a button,
    // so it reads as leaving the app. Issue #141: it says what it is for, rather than
    // "Report an Issue", which read as for problems only.
    const float captionLeft = w - 3 * kCaptionButtonWidth;
    const wchar_t* report = L"Report a bug or ask for a feature";
    const float reportW = ui.Measure(report, Font::Caption) + 34;
    reportRect_ = MakeRect(captionLeft - 8 - reportW, 8, reportW, 32);
    bool reportHover = false, reportPressed = false;
    if (ui.Behavior(MakeId("title.report"), reportRect_, &reportHover, &reportPressed))
        shell::Open(hwnd_, kReportIssueUrl);
    if (reportHover) ui.FillRound(reportRect_, 4, reportPressed ? t.subtlePressed : t.subtleHover);
    ui.Glyph(L'\uEBE8', MakeRect(reportRect_.left + 6, reportRect_.top, 20, 32), t.accentText, Font::IconSmall);
    ui.Text(report, D2D1::RectF(reportRect_.left + 28, reportRect_.top, reportRect_.right - 4, reportRect_.bottom), Font::Caption,
            t.accentText);
    if (reportHover) {
        ui.Line(reportRect_.left + 28, reportRect_.bottom - 8.5f, reportRect_.right - 6, reportRect_.bottom - 8.5f, t.accentText);
        ui.Tooltip(L"Opens harborfell.com/feedback in your browser");
    }

    // Connection pill, right of centre: environment colour, name, user@host. Click = connect.
    std::wstring pill;
    Color dot = t.textTertiary;
    if (Connected()) {
        pill = current.name + L"  \u00B7  " + current.Describe();
        dot = t.EnvironmentColor(current.environment);
    } else if (connecting) {
        pill = L"Connecting to " + current.name + L"\u2026";
    } else {
        pill = L"Not connected";
    }
    const float pillW = std::min(320.0f, ui.Measure(pill, Font::Caption) + 44);
    pillRect_ = MakeRect(reportRect_.left - 10 - pillW, 8, pillW, 32);
    bool pillHover = false, pillPressed = false;
    if (ui.Behavior(MakeId("title.pill"), pillRect_, &pillHover, &pillPressed)) OpenConnections();
    // Right-click: what can be done with this connection - its client, logged in (issue #38).
    if (Connected() && ui.in.rightReleased && Contains(pillRect_, ui.in.mouseX, ui.in.mouseY)) {
        const Rect anchor = pillRect_;
        Defer([this, anchor] { ShowConnectionMenu(current, &anchor); });
    }
    const bool prod = Connected() && current.environment == sqc::Environment::Production;
    ui.FillRound(pillRect_, 16, pillPressed ? t.subtlePressed : pillHover ? t.controlHover : t.control);
    ui.StrokeRound(Inflate(pillRect_, -0.5f, -0.5f), 15.5f, prod ? WithAlpha(dot, 0.7f) : t.controlStroke);
    if (connecting)
        ui.ProgressRing(pillRect_.left + 18, (pillRect_.top + pillRect_.bottom) / 2, 5, t.accent);
    else
        ui.FillCircle(pillRect_.left + 18, (pillRect_.top + pillRect_.bottom) / 2, 4.5f, dot);
    ui.Text(pill, D2D1::RectF(pillRect_.left + 32, pillRect_.top, pillRect_.right - 12, pillRect_.bottom), Font::Caption,
            Connected() ? t.text : t.textSecondary);
    if (pillHover) ui.Tooltip(Connected() ? L"Switch connection" : L"Connect to a database");

    // Search box between the title and the pill.
    const float left = markX + 28 + titleW + 24;
    const float right = pillRect_.left - 16;
    const float sw = std::min(460.0f, right - left);
    if (sw >= 200) {
        float sx = std::max(left, std::round((w - sw) / 2));
        if (sx + sw > right) sx = right - sw;
        searchRect_ = MakeRect(sx, 8, sw, 32);
        if (ui.TextBox(kSearchId, searchRect_, searchText, searchState, L"Search tables, columns, routines (Ctrl+K)",
                       L'\uE721'))
            SearchChanged();
        if (ui.IsFocused(kSearchId) && !searchText.empty()) searchOpen = true;
    } else {
        searchRect_ = {};
    }
    PaintCaptionButtons(w);
}

void App::SearchChanged() {
    searchHot = 0;
    searchOpen = !searchText.empty();
    if (searchText.empty()) {
        searchResults.clear();
        searchFor.clear();
        return;
    }
    // Each keystroke queues a search on the metadata worker; results for stale text are
    // dropped on arrival (searchFor), so the flyout only ever shows the latest.
    if (Connected()) session_->Search(Narrow(searchText));
}

void App::PaintSearchFlyout() {
    const Theme& t = theme;
    const float x = searchRect_.left, w = RectWidth(searchRect_);
    const size_t n = std::min<size_t>(searchResults.size(), 12);
    std::wstring note;
    if (!Connected())
        note = L"Connect to a database to search its objects.";
    else if (searchFor != Narrow(searchText))
        note = L"Searching\u2026";
    else if (n == 0)
        note = L"No tables, views, routines or columns match.";
    const float h = n > 0 && note.empty() ? n * 40.0f + 8 : 44.0f;
    flyoutRect_ = MakeRect(x, searchRect_.bottom + 4, w, h);
    for (int i = 1; i <= 4; ++i)
        ui.FillRound(Inflate(flyoutRect_, i * 2.0f, i * 2.0f), 8 + i * 2.0f, Rgb(0x000000, 0.03f));
    ui.FillRound(flyoutRect_, 8, t.flyout);
    ui.StrokeRound(Inflate(flyoutRect_, -0.5f, -0.5f), 8, t.cardStroke);
    if (!note.empty()) {
        ui.Text(note, Inflate(flyoutRect_, -16, 0), Font::Body, t.textSecondary);
        return;
    }
    for (size_t i = 0; i < n; ++i) {
        const sqc::ObjectInfo& o = searchResults[i];
        const Rect r = MakeRect(x + 4, flyoutRect_.top + 4 + i * 40.0f, w - 8, 40);
        bool hov = false;
        if (ui.Behavior(MakeId("search.item", i), r, &hov)) {
            const sqc::ObjectInfo pick = o;
            searchOpen = false;
            ui.focus = 0;
            Defer([this, pick] {
                searchText.clear();  // done with it; the box goes back to its placeholder
                searchResults.clear();
                ShowObject(pick);
            });
        }
        if (hov) searchHot = static_cast<int>(i);
        if (static_cast<int>(i) == searchHot) ui.FillRound(r, 4, t.subtleHover);
        // A column hit comes back as its table with the column name in detail (Connection::Search).
        const bool column = !o.detail.empty() && (o.type == sqc::ObjectType::Table || o.type == sqc::ObjectType::View);
        ui.Glyph(column ? L'\uE8A9' : ObjectGlyph(o.type), MakeRect(r.left + 8, r.top, 24, 40), t.textSecondary);
        const std::wstring name = Widen(o.name);
        ui.Text(name, D2D1::RectF(r.left + 40, r.top + 3, r.right - 8, r.top + 22), Font::Body, t.text);
        std::wstring detail = Widen(o.schema) + L"  \u00B7  " + ObjectTypeName(o.type);
        if (!o.detail.empty()) detail += (column ? L"  \u00B7  column " : L"  \u00B7  ") + Widen(o.detail);
        ui.Text(detail, D2D1::RectF(r.left + 40, r.top + 21, r.right - 8, r.top + 37), Font::Caption, t.textSecondary);
    }
}

void App::PaintCaptionButtons(float w) {
    const Theme& t = theme;
    const int hits[3] = {HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
    const wchar_t glyphs[3] = {L'\uE921', IsZoomed(hwnd_) ? L'\uE923' : L'\uE922', L'\uE8BB'};
    for (int i = 0; i < 3; ++i) {
        const Rect r = MakeRect(w - kCaptionButtonWidth * (3 - i), 0, kCaptionButtonWidth, kTitleBarHeight - 16);
        const bool hover = captionHover_ == hits[i];
        const bool pressed = hover && captionPressed_ == hits[i];
        const bool close = hits[i] == HTCLOSE;
        Color fill = pressed ? (close ? t.closePressed : t.subtlePressed)
                             : hover ? (close ? t.closeHover : t.subtleHover) : Color{0, 0, 0, 0};
        ui.Fill(r, fill);
        const Color ink = close && hover ? Rgb(0xFFFFFF) : active_ ? t.text : t.textTertiary;
        ui.Glyph(glyphs[i], r, ink, Font::IconSmall);
    }
}

void App::PaintNav(float h) {
    const Theme& t = theme;
    struct Item {
        Page page;
        wchar_t glyph;
        const wchar_t* label;
    };
    // One row: a page, or (page unset) the Monitor group's header. indent moves a group's
    // pages in under its header; it shrinks to nothing as the pane closes, since the compact
    // pane is only wide enough for the icons.
    auto row = [&](uint64_t id, wchar_t glyph, const wchar_t* label, bool selected, float y, float indent) {
        const Rect r = MakeRect(4, y, navWidth_ - 8, 36);
        bool hov = false, pr = false;
        const bool clicked = ui.Behavior(MakeId("nav", id), r, &hov, &pr);
        const Color fill = selected ? (hov ? t.navSelectedHover : t.navSelected)
                                    : pr ? t.subtlePressed : hov ? t.subtleHover : Color{0, 0, 0, 0};
        ui.FillRound(r, 4, fill);
        const float cy = (r.top + r.bottom) / 2;
        if (selected) ui.FillRound(D2D1::RectF(r.left, cy - 8, r.left + 3, cy + 8), 1.5f, t.accent);
        ui.PushClip(r);
        ui.Glyph(glyph, MakeRect(r.left + 4 + indent, r.top, 32, 36), t.text);
        ui.Text(label, D2D1::RectF(r.left + 48 + indent, r.top, std::max(r.left + 48 + indent, r.right - 8), r.bottom - 1),
                Font::Body, t.text);
        ui.PopClip();
        if (hov && navWidth_ < 100) ui.Tooltip(label);
        return clicked;
    };
    float y = kTitleBarHeight + 2;
    auto item = [&](const Item& it, float indent = 0) {
        if (row(static_cast<uint64_t>(it.page), it.glyph, it.label, page == it.page, y, indent)) Navigate(it.page);
        y += 40;
    };
    // Issue #74: Connections first - it is where a session starts, and the page the app opens on.
    // Issue #75: one entry for both of its tabs, opening on the one last shown.
    {
        const bool on = page == Page::Connections || page == Page::Instances;
        if (row(static_cast<uint64_t>(Page::Connections), L'\uE968', L"Connections", on, y, 0) && !on)
            Navigate(settings.connectionsTabInstances ? Page::Instances : Page::Connections);
        y += 40;
    }
    item({Page::Editor, L'\uE943', L"SQL editor"});
    item({Page::Schema, L'\uE8F1', L"Schema browser"});
    // Issue #28: was a section of the Source control panel; it needs a table's width.
    item({Page::Export, L'\uEDE1', L"Database export"});

    // Issue #48: Monitor is a group, not a page - its header opens and closes it (remembered),
    // so the pages it gathers stay one click away without lengthening the menu for someone who
    // never uses them. Closed over the page on screen, the header takes the selected look, so
    // the menu still says where you are.
    const bool monitoring = page == Page::Sessions || page == Page::Locks || page == Page::TopSql;
    const bool open = settings.navMonitorOpen;
    if (row(1000, L'\uE9D9', L"Monitor", monitoring && !open, y, 0)) {
        settings.navMonitorOpen = !open;
        settings.Save();
    }
    if (navWidth_ > 100) {
        const Rect chevron = MakeRect(navWidth_ - 36, y, 24, 36);
        ui.Glyph(open ? L'\uE70E' : L'\uE70D', chevron, t.textSecondary, Font::IconSmall);
    }
    y += 40;
    if (open) {
        const float indent = 16 * std::clamp((navWidth_ - kNavCompactWidth) / (kNavExpandedWidth - kNavCompactWidth), 0.0f, 1.0f);
        item({Page::Sessions, L'\uE716', L"Sessions"}, indent);
        item({Page::Locks, L'\uE72E', L"Locks"}, indent);
        item({Page::TopSql, L'\uEC4A', L"Top SQL"}, indent);  // issue #96
    }

    item({Page::History, L'\uE81C', L"History"});
    y = h - 44;
    item({Page::Settings, L'\uE713', L"Settings"});
}

void App::PaintDialog(float w, float h) {
    const Theme& t = theme;
    const float age = static_cast<float>(ui.now - dialog_.openedAt);
    const float a = std::clamp(age / 0.15f, 0.0f, 1.0f);
    if (a < 1) ui.RequestAnimationFrame();
    ui.Fill(D2D1::RectF(0, 0, w, h), WithAlpha(t.overlay, t.overlay.a * a));

    const Font font = dialog_.monospace ? Font::Mono : Font::BodyWrap;
    const float dw = std::min(dialog_.monospace ? 760.0f : 480.0f, w - 48);
    float messageH = dialog_.monospace ? 0 : ui.MeasureHeight(dialog_.message, Font::BodyWrap, dw - 48);
    const float noteH = dialog_.monospace && !dialog_.note.empty()
                            ? ui.MeasureHeight(dialog_.note, Font::BodyWrap, dw - 48) + 12
                            : 0;
    if (dialog_.monospace) {
        // A value viewer: as tall as the text needs, up to most of the window; it scrolls.
        // Measured wrapped (the format is no-wrap by default), so a long line is not clipped.
        IDWriteTextFormat* f = ui.Format(Font::Mono);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        const float textH = ui.MeasureHeight(dialog_.message, Font::Mono, dw - 48 - 20);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        messageH = std::min(h - 260 - noteH, std::max(80.0f, textH + 16));
    }
    const float footerH = 80;
    const float inputH = dialog_.input ? 46.0f : 0.0f;
    const float dh = 24 + 28 + 12 + noteH + messageH + inputH + 24 + footerH;
    const float slide = (1 - a) * 12;
    const Rect d = MakeRect(std::round((w - dw) / 2), std::round((h - dh) / 2 + slide), dw, dh);

    for (int i = 1; i <= 6; ++i)
        ui.FillRound(Inflate(D2D1::RectF(d.left, d.top + 4, d.right, d.bottom + 4), i * 2.5f, i * 2.5f), 8 + i * 2.5f,
                     Rgb(0x000000, 0.035f * a));
    ui.FillRound(d, 8, WithAlpha(t.dialog, a));
    ui.PushClip(D2D1::RectF(d.left, d.bottom - footerH, d.right, d.bottom));
    ui.FillRound(d, 8, WithAlpha(t.dialogFooter, a));
    ui.PopClip();
    ui.Line(d.left, d.bottom - footerH, d.right, d.bottom - footerH, t.divider);
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);

    ui.Text(dialog_.title, D2D1::RectF(d.left + 24, d.top + 24, d.right - 24, d.top + 52), Font::Subtitle, t.text);
    if (noteH > 0)
        ui.Text(dialog_.note, D2D1::RectF(d.left + 24, d.top + 64, d.right - 24, d.top + 64 + noteH), Font::BodyWrap, t.text,
                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    const float msgTop = d.top + 64 + noteH;
    const Rect msg = D2D1::RectF(d.left + 24, msgTop, d.right - 24, msgTop + messageH + 4);
    if (dialog_.monospace) {
        ui.FillRound(msg, 4, t.editor);
        ui.StrokeRound(Inflate(msg, -0.5f, -0.5f), 4, t.controlStroke);
        const Rect inner = Inflate(msg, -10, -8);
        IDWriteTextFormat* f = ui.Format(Font::Mono);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        const float fullH = ui.MeasureHeight(dialog_.message, Font::Mono, RectWidth(inner));
        if (ui.Hovered(MakeId("dialog.value"), msg)) dialog_.scroll -= ui.in.wheel * 54;
        dialog_.scroll = std::clamp(dialog_.scroll, 0.0f, std::max(0.0f, fullH - RectHeight(inner)));
        ui.PushClip(inner);
        ui.dc->DrawText(dialog_.message.c_str(), static_cast<UINT32>(dialog_.message.size()), f,
                        D2D1::RectF(inner.left, inner.top - dialog_.scroll, inner.right, inner.top - dialog_.scroll + fullH + 4),
                        ui.Brush(t.text));
        ui.PopClip();
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ui.ScrollBar(MakeId("dialog.value.scroll"), D2D1::RectF(msg.right - 12, msg.top, msg.right, msg.bottom),
                     dialog_.scroll, fullH, RectHeight(inner));
    } else {
        ui.Text(dialog_.message, msg, font, t.text, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    if (dialog_.input)
        ui.TextBox(MakeId("dialog.input"), MakeRect(d.left + 24, msg.bottom + 10, dw - 48, 34), dialog_.inputText,
                   dialog_.inputState, dialog_.placeholder);

    const bool three = !dialog_.tertiary.empty();
    const float bw = three ? (dw - 48 - 16) / 3 : (dw - 48 - 8) / 2;
    const float by = d.bottom - footerH + 24;
    const bool two = !dialog_.secondary.empty();
    const Rect primary = two ? MakeRect(d.left + 24, by, bw, 32) : MakeRect(d.right - 24 - bw, by, bw, 32);
    if (ui.Button(MakeId("dialog.primary"), primary, dialog_.primary, 0,
                  dialog_.destructive ? ButtonStyle::Danger : ButtonStyle::Accent)) {
        SubmitDialog();
    }
    if (two && ui.Button(MakeId("dialog.secondary"), MakeRect(d.left + 24 + bw + 8, by, bw, 32), dialog_.secondary)) {
        dialog_.open = false;
        if (dialog_.onSecondary) Defer(dialog_.onSecondary);
    }
    if (three && ui.Button(MakeId("dialog.tertiary"), MakeRect(d.left + 24 + 2 * (bw + 8), by, bw, 32), dialog_.tertiary)) {
        dialog_.open = false;
        if (dialog_.onTertiary) Defer(dialog_.onTertiary);
    }
}

// -------------------------------------------------------------------------------------------
// Dialogs, theme, navigation

void App::Navigate(Page p) {
    if (page == p) return;
    const auto connectionTabs = [](Page x) { return x == Page::Connections || x == Page::Instances; };
    if (connectionTabs(p)) {
        // The tab is remembered (issue #75), however it was reached: the tab strip, the menu, or
        // a link such as Manage instances...
        const bool toInstances = p == Page::Instances;
        if (settings.connectionsTabInstances != toInstances) {
            settings.connectionsTabInstances = toInstances;
            settings.Save();
        }
        // Switching tabs is not leaving: Connect and Escape still go back to where it came from.
        if (!connectionTabs(page)) connectionsReturn_ = page;
    }
    if (p == Page::Connections) {
        // Reached from the nav rather than OpenConnections: on the current or last-used one.
        if (!connections_.Started()) connections_.Open(Connected() || connecting ? current.id : settings.lastProfile);
    }
    if (p == Page::Settings) CheckVsCode();  // each visit: it may have been added or removed since
    page = p;
    Invalidate();
}

void App::ShowMessage(std::wstring title, std::wstring message) {
    dialog_ = {};
    dialog_.open = true;
    dialog_.title = std::move(title);
    dialog_.message = std::move(message);
    dialog_.primary = L"OK";
    dialog_.openedAt = Now();
    Invalidate();
}

void App::Confirm(std::wstring title, std::wstring message, std::wstring primary, bool destructive,
                  std::function<void()> onPrimary, std::wstring secondary, std::function<void()> onSecondary) {
    dialog_ = {};
    dialog_.open = true;
    dialog_.title = std::move(title);
    dialog_.message = std::move(message);
    dialog_.primary = std::move(primary);
    dialog_.secondary = std::move(secondary);
    dialog_.destructive = destructive;
    dialog_.onPrimary = std::move(onPrimary);
    dialog_.onSecondary = std::move(onSecondary);
    dialog_.openedAt = Now();
    Invalidate();
}

void App::Prompt(std::wstring title, std::wstring message, std::wstring initial, std::wstring placeholder,
                 std::wstring primary, std::function<void(std::wstring)> onInput) {
    dialog_ = {};
    dialog_.open = true;
    dialog_.input = true;
    dialog_.title = std::move(title);
    dialog_.message = std::move(message);
    dialog_.inputText = std::move(initial);
    dialog_.inputState.anchor = 0;
    dialog_.inputState.caret = dialog_.inputText.size();
    dialog_.placeholder = std::move(placeholder);
    dialog_.primary = std::move(primary);
    dialog_.secondary = L"Cancel";
    dialog_.onInput = std::move(onInput);
    dialog_.openedAt = Now();
    ui.focus = MakeId("dialog.input");
    Invalidate();
}

void App::SubmitDialog() {
    dialog_.open = false;
    if (dialog_.input) {
        ui.focus = 0;
        // The text is taken now: the callback may open another dialog over this one's state.
        if (dialog_.onInput) Defer([f = dialog_.onInput, text = dialog_.inputText] { f(text); });
    } else if (dialog_.onPrimary) {
        Defer(dialog_.onPrimary);
    }
}

void App::ShowValue(std::wstring title, std::wstring value) {
    dialog_ = {};
    dialog_.open = true;
    dialog_.monospace = true;
    dialog_.title = std::move(title);
    dialog_.message = std::move(value);
    dialog_.primary = L"Copy";
    dialog_.secondary = L"Close";
    dialog_.onPrimary = [this, text = dialog_.message] { SetClipboardText(text); };
    dialog_.openedAt = Now();
    Invalidate();
}

void App::ApplyTheme() {
    const bool dark = settings.theme == ThemeChoice::System ? SystemUsesDarkTheme() : settings.theme == ThemeChoice::Dark;
    theme = MakeTheme(dark, backdrop_);
    const BOOL darkFrame = dark;
    DwmSetWindowAttribute(hwnd_, kDwmUseImmersiveDarkMode, &darkFrame, sizeof(darkFrame));
    SetMenuTheme();
    Invalidate();
}

void App::SetMenuTheme() {
    static HMODULE uxtheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme) return;
    auto setMode = reinterpret_cast<SetPreferredAppModeFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)));
    auto allow = reinterpret_cast<AllowDarkModeForWindowFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(133)));
    auto flush = reinterpret_cast<FlushMenuThemesFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(136)));
    if (setMode) setMode(theme.dark ? PreferredAppMode::ForceDark : PreferredAppMode::ForceLight);
    if (allow) allow(hwnd_, theme.dark);
    if (flush) flush();
}

// -------------------------------------------------------------------------------------------
// Connections

void App::ReloadProfiles() {
    // Only what the user typed in. There used to be a built-in MySQL connection read from the
    // machine registry; it was retired on request (2026-12-20): every connection is now
    // entered on the Connections page.
    profiles.clear();
    for (auto& p : profileStore.Load()) profiles.push_back(std::move(p));
    // After Load: the first load after instances arrived creates them (issue #23).
    instances = profileStore.LoadInstances();
    // Renaming or re-badging the live connection shows at once (pill, caption, the production
    // rule and confirmation follow environment). Host, file and credentials deliberately do not
    // change under an open session; they take effect on the next connect.
    // Every open connection, not only the one on screen.
    for (auto& w : workspaces) {
        WorkspaceScope scope(*this, *w);
        if (const int i = current.id.empty() ? -1 : FindProfile(current.id); i >= 0) {
            current.name = profiles[i].name;
            current.environment = profiles[i].environment;
            // So does a new git folder: nothing about the session depends on it.
            if (profiles[i].gitFolder != current.gitFolder) {
                current.gitFolder = profiles[i].gitFolder;
                SetGitFolder(current.gitFolder);
            }
        }
    }
}

int App::FindInstance(const std::wstring& id) const {
    for (size_t i = 0; i < instances.size(); ++i)
        if (instances[i].id == id) return static_cast<int>(i);
    return -1;
}

int App::FindProfile(const std::wstring& id) const {
    for (size_t i = 0; i < profiles.size(); ++i)
        if (profiles[i].id == id) return static_cast<int>(i);
    return -1;
}

void App::OpenConnections(const std::wstring& selectId, bool asNew) {
    connections_.Open(!selectId.empty() ? selectId : Connected() || connecting ? current.id : settings.lastProfile, asNew);
    ui.focus = 0;
    Navigate(Page::Connections);
    Invalidate();
}

void App::LeaveConnections() {
    Navigate(connectionsReturn_ == Page::Connections || connectionsReturn_ == Page::Instances ? Page::Editor : connectionsReturn_);
}

// -------------------------------------------------------------------------------------------
// Workspaces: one per open connection

Workspace& App::AddWorkspace() {
    auto w = std::make_unique<Workspace>();
    w->id = nextWorkspaceId_++;
    w->autocommit = settings.autocommit;
    workspaces.push_back(std::move(w));
    return *workspaces.back();
}

Workspace* App::FindWorkspaceById(uint64_t id) {
    for (auto& w : workspaces)
        if (w->id == id) return w.get();
    return nullptr;
}

Workspace* App::FindWorkspace(const std::wstring& profileId) {
    if (profileId.empty()) return nullptr;
    for (auto& w : workspaces)
        if (w->current.id == profileId) return w.get();
    return nullptr;
}

void App::SwitchWorkspace(Workspace& w) {
    if (&w == ws_) return;
    ui.focus = 0;  // the focused editor or box belongs to the other workspace
    ws_ = &w;
    if (docs.empty()) NewDocument();
    activeDoc = std::min(activeDoc, docs.size() - 1);
    searchResults.clear();
    searchFor.clear();
    // Git answers for this workspace may have been applied while it was in the background,
    // but a pull or a commit elsewhere could have moved the folder on: look again.
    if (!git.folder.empty()) RefreshGit(false);
    if (!current.id.empty()) {
        settings.lastProfile = current.id;
        settings.Save();
    }
    UpdateTimers();
    Invalidate();
}

// The tabs the user typed before connecting go to the first connection that opens, after its
// own saved tabs, so nothing typed while unconnected is lost. Blank untitled tabs are dropped.
void App::AdoptUnconnectedTabs(Workspace& into) {
    for (auto it = workspaces.begin(); it != workspaces.end(); ++it) {
        Workspace& u = **it;
        if (!u.Unconnected() || &u == &into) continue;
        // The connection's own blank starter tab goes first, so it neither sits in front of
        // the adopted tabs nor makes the first of them look like a duplicate "Query 1".
        if (into.docs.size() == 1 && into.docs.front()->path.empty() && !into.docs.front()->Dirty() &&
            sqc::IsBlank(into.docs.front()->buffer.GetText())) {
            into.docs.clear();
            into.activeDoc = 0;
        }
        for (auto& d : u.docs) {
            if (d->path.empty() && !d->Dirty() && sqc::IsBlank(d->buffer.GetText())) continue;
            // A tab with the same title would be ambiguous in the strip; number it on.
            for (const auto& mine : into.docs)
                if (mine->title == d->title && d->path.empty()) d->title += L" (unconnected)";
            into.docs.push_back(std::move(d));
        }
        // The blank leftovers of an adopted set are not worth keeping either: the unconnected
        // folder is emptied, and the tabs now live (and are saved) with the connection. Saved
        // there first, and straight away: tabs are otherwise only written on a clean close, so
        // emptying the old folder before the new one exists lost them all to a crash (found
        // testing this, by ending the process).
        SaveTabs(into);
        u.docs.clear();
        SaveTabs(u);
        if (ws_ == &u) ws_ = &into;
        workspaces.erase(it);
        break;
    }
    if (into.docs.empty()) {
        WorkspaceScope scope(*this, into);
        NewDocument();
    }
    into.activeDoc = std::min(into.activeDoc, into.docs.size() - 1);
}

void App::RemoveWorkspace(Workspace& w) {
    CloseMenu();  // its items may point into this workspace's tabs (issue #30)
    SaveTabs(w);
    const bool wasActive = ws_ == &w;
    std::erase_if(workspaces, [&](const std::unique_ptr<Workspace>& p) { return p.get() == &w; });
    if (workspaces.empty()) {
        // The last connection closed: back to an unconnected workspace, with its saved tabs.
        Workspace& u = AddWorkspace();
        ws_ = &u;
        RestoreTabs(u);
        if (u.docs.empty()) NewDocument();
    } else if (wasActive) {
        ws_ = workspaces.back().get();
        if (docs.empty()) NewDocument();
    }
    ui.focus = 0;
    if (!git.folder.empty() && wasActive) RefreshGit(false);
    UpdateTimers();
    Invalidate();
}

void App::DisconnectWorkspace(Workspace& w) {
    auto close = [this, &w] {
        {
            WorkspaceScope scope(*this, w);
            Disconnect();
        }
        RemoveWorkspace(w);
    };
    // As on closing the app: a disconnect rolls back what is open, so say so first.
    if (w.connected && w.pendingChanges) {
        // Only locks (issue #54): nothing is lost, but the user may not know the locks exist.
        if (w.pendingLocksOnly)
            Confirm(L"Open transaction",
                    L"There is an open transaction holding locks on " + w.current.name +
                        L" (LOCK TABLE or SELECT ... FOR UPDATE). Disconnecting rolls it back and releases them.",
                    L"Roll back and disconnect", true, close);
        else
            Confirm(L"Uncommitted changes",
                    L"There are uncommitted changes on " + w.current.name +
                        L". Disconnecting rolls them back.\n\nCommit them first if you want to keep them.",
                    L"Roll back and disconnect", true, close);
        return;
    }
    close();
}

void App::ConnectTo(const sqc::ConnectionProfile& profile) {
    // A connection already open is reconnected in place (with its tabs); otherwise it gets a
    // workspace of its own, with the tabs it had when it was last open.
    Workspace* w = FindWorkspace(profile.id);
    if (!w) {
        w = &AddWorkspace();
        w->current = profile;
        RestoreTabs(*w);
    }
    ws_ = w;
    ui.focus = 0;
    Disconnect();
    current = profile;
    connecting = true;
    connected = false;
    serverVersion.clear();
    connectError.clear();
    schemaName.clear();
    databaseName.clear();
    databases.clear();
    pendingChanges = false;
    pendingLocksOnly = false;
    schemas.clear();
    browsed = {};
    browsedLoaded = browsedLoading = false;
    browsedSchema.clear();
    searchResults.clear();
    searchFor.clear();

    if (docs.empty()) NewDocument();

    const HWND hwnd = hwnd_;
    auto pending = notifyPending_;
    const WPARAM workspaceId = static_cast<WPARAM>(ws_->id);
    // One window message per batch of events, not per event: the flag stays set until the
    // UI thread has taken the queue (OnSessionEvents clears it first, then drains). The
    // message names the workspace, so a background connection's events reach its own tabs.
    session_ = std::make_unique<sqc::Session>(profile, [hwnd, pending, workspaceId] {
        if (!pending->exchange(true)) PostMessageW(hwnd, WM_APP_SESSION, workspaceId, 0);
    });
    autocommit = settings.autocommit;
    session_->Connect(autocommit);
    // The repo needs no database: it is read straight away, in parallel with the connect.
    SetGitFolder(profile.gitFolder);
    settings.lastProfile = profile.id;
    settings.Save();
    FileLog::Write(L"Connecting to %s (%s, %s)", profile.name.c_str(), sqc::EngineName(profile.engine),
                   profile.Describe().c_str());
    UpdateTimers();
    Invalidate();
}

void App::Disconnect() {
    for (auto& d : docs) {
        d->running = false;
        d->runId = 0;  // the closing session's late events must not land in any tab
    }
    // A question waiting on tool results would wait for ever: the closing session drops them.
    for (auto& d : docs)
        if (d->chat && d->chat->busy && !d->chat->pending.empty())
            FailTurn(*d, L"The connection closed while Claude was reading the schema. Ask again once connected.", true);
    if (!session_) return;
    session_->Cancel();
    // Closing a session joins its worker threads, which can wait on the network (a KILL in
    // flight, a slow server's goodbye); a background thread pays for that, not the window.
    std::thread([s = std::move(session_)]() mutable { s.reset(); }).detach();
    connected = connecting = false;
    pendingChanges = false;
    pendingLocksOnly = false;
    if (dbExport.exporting) {  // its session is gone, so no ExportFinished will come
        dbExport.exporting = false;
        dbExport.cancel.reset();
        dbExport.resultOk = false;
        dbExport.result = L"The export stopped: the connection was closed. Nothing was copied into the git folder.";
    }
    FileLog::Write(L"Disconnected from %s", current.name.c_str());
    Invalidate();
}

// -------------------------------------------------------------------------------------------
// Session events

void App::OnSessionEvents(uint64_t workspaceId) {
    Workspace* w = FindWorkspaceById(workspaceId);
    if (!w) return;  // closed since: its session's last events go nowhere
    {
        // Handled as that workspace, active or not: a run finishing on a background
        // connection fills in its own tab.
        WorkspaceScope scope(*this, *w);
        notifyPending_->store(false);
        if (session_) {
            auto events = session_->TakeEvents();
            for (auto& e : events) {
                HandleEvent(e);
                if (!FindWorkspaceById(workspaceId)) break;  // a failed connect removed it
            }
        }
    }
    UpdateTimers();
    Invalidate();
}

Document* App::DocForRun(uint64_t run) {
    for (auto& d : docs)
        if (d->running && d->runId == run) return d.get();  // a finished tab never takes events (issue #12)
    return nullptr;
}

void App::HandleEvent(sqc::SessionEvent& e) {
    using T = sqc::SessionEvent::Type;
    // A schema browser action's run (issue #41) belongs to no tab. Its end still says what the
    // transaction holds now.
    if (e.type == T::RunFinished && e.run != 0 && e.run == objectAction.runId) {
        pendingChanges = e.pendingChanges;
        pendingLocksOnly = e.locksOnly;
    }
    if (OnObjectActionEvent(e)) return;
    if (OnAssistantRunEvent(e)) return;  // issue #69
    switch (e.type) {
        case T::Connected:
            connecting = false;
            connected = true;
            serverVersion = Widen(e.message);
            schemaName = Widen(e.schema);
            databaseName = Widen(e.database);
            if (!e.database.empty()) session_->LoadDatabases();  // issue #117: for the picker
            FileLog::Write(L"Connected to %s: %s", current.name.c_str(), serverVersion.c_str());
            AdoptUnconnectedTabs(*ws_);
            // Issue #48: a reconnect is a new session; what was loading never answers. A grid menu
            // may point into these grids.
            CloseMenu();
            monitor.clear();
            RefreshTree();
            if (!searchText.empty() && ui.IsFocused(kSearchId)) SearchChanged();
            // Code tabs compare again now there is a database to compare with (issue #17).
            for (auto& d : docs)
                if (d->code) RequestSource(*d);
            break;

        case T::ConnectFailed: {
            connecting = false;
            connectError = Widen(e.message);
            FileLog::Write(L"Connect to %s failed: %s", current.name.c_str(), connectError.c_str());
            const std::wstring name = current.name, id = current.id, error = connectError;
            Disconnect();
            // It never opened, so it leaves the panel; its tabs stay saved for next time.
            RemoveWorkspace(*ws_);
            Confirm(L"Couldn't connect", name + L"\n\n" + error, L"Change connection", false,
                    [this, id] { OpenConnections(id); }, L"Close");
            break;
        }

        case T::ResultStarted: {
            Document* d = DocForRun(e.run);
            if (!d) break;
            auto rs = std::make_unique<ResultSet>();
            rs->data.columns = std::move(e.columns);
            rs->explain = d->runExplain;
            rs->statementIndex = e.statement;
            if (e.statement >= 0 && e.statement < static_cast<int>(d->runStatements.size())) {
                rs->statement = d->runStatements[e.statement];
                d->runResultOf[e.statement] = static_cast<int>(d->results.size());
            }
            const bool first = d->results.empty();
            d->results.push_back(std::move(rs));
            if (first) d->resultTab = d->textOutput ? -1 : 0;
            break;
        }
        case T::Rows: {
            Document* d = DocForRun(e.run);
            if (!d || d->results.empty()) break;
            auto& rows = d->results.back()->data.rows;
            if (rows.empty())
                rows = std::move(e.rows);
            else
                rows.insert(rows.end(), std::make_move_iterator(e.rows.begin()), std::make_move_iterator(e.rows.end()));
            break;
        }
        case T::ResultFinished: {
            Document* d = DocForRun(e.run);
            if (!d || d->results.empty()) break;
            ResultSet& rs = *d->results.back();
            rs.data.limited = e.limited;
            rs.data.complete = !e.limited;
            break;
        }
        case T::StatementFinished: {
            Document* d = DocForRun(e.run);
            if (!d) break;
            const std::wstring sql =
                e.statement >= 0 && e.statement < static_cast<int>(d->runStatements.size()) ? d->runStatements[e.statement] : L"";
            int64_t fetched = -1;
            const int ri = e.statement >= 0 && e.statement < static_cast<int>(d->runResultOf.size()) ? d->runResultOf[e.statement] : -1;
            if (ri >= 0) {
                fetched = static_cast<int64_t>(d->results[ri]->data.rows.size());
                d->results[ri]->elapsed = e.elapsed;
            }
            MessageLine m;
            if (e.error) {
                ++d->runFailed;
                m.kind = MessageLine::Kind::Error;
                m.text = Widen(e.message);
                m.sql = Preview(sql, 200);
                // An error with nothing else to show: go straight to the message.
                if (d->results.empty() && !d->textOutput) d->resultTab = 0;
            } else {
                ++d->runOk;
                m.kind = MessageLine::Kind::Ok;
                std::wstring what;
                if (fetched >= 0)
                    what = sqc::FormatCount(static_cast<uint64_t>(fetched)) + (fetched == 1 ? L" row fetched" : L" rows fetched");
                else if (e.affected >= 0)
                    what = sqc::FormatCount(static_cast<uint64_t>(e.affected)) +
                           (e.affected == 1 ? L" row affected" : L" rows affected");
                else
                    what = sqc::FirstKeyword(sql) + L" done";
                m.text = what + L"  \u00B7  " + sqc::FormatDuration(e.elapsed);
                if (!e.message.empty()) m.text += L"  \u00B7  " + Widen(e.message);
                m.sql = Preview(sql, 200);
            }
            d->runSeconds += e.elapsed;
            d->messages.push_back(std::move(m));
            // Issue #86: the statement's DBMS_OUTPUT, under its own line, in the form the
            // debugger's output already takes there (issue #52) - the first lines on the row,
            // all of them on a double-click.
            if (!e.output.empty() || e.outputCut) {
                std::wstring text;
                for (const auto& l : e.output) text += (text.empty() ? L"" : L"\n") + Widen(l);
                std::wstring title = e.output.size() == 1 ? L"DBMS_OUTPUT"
                                                          : L"DBMS_OUTPUT, " + sqc::FormatCount(e.output.size()) + L" lines";
                if (e.outputCut) title += L" (more was written; the rest was dropped)";
                d->messages.push_back({MessageLine::Kind::Info, std::move(title), std::move(text)});
            }
            if (d->textOutput) AppendScriptOutput(*d, e, sql);  // issue #104
            RecordHistory(*d, e);
            break;
        }
        case T::RunFinished: {
            pendingChanges = e.pendingChanges;
            pendingLocksOnly = e.locksOnly;
            if (!e.schema.empty()) schemaName = Widen(e.schema);
            // Issue #117: a USE run in the editor moved the query connection; the tree follows.
            if (!e.database.empty() && Widen(e.database) != databaseName) SwitchDatabase(Widen(e.database));
            Document* d = DocForRun(e.run);
            if (!d) break;
            d->running = false;
            // Edit data, or a save's query again (issue #85): editing on once the rows are in.
            if (d->unsavedEdits && d->runFailed > 0) {
                // The save failed: the edits come back, in front, to fix and save again. The
                // statements that did run are still in the transaction (Rollback, then Save).
                d->results.insert(d->results.begin(), std::move(d->unsavedEdits));
                d->resultTab = static_cast<int>(d->results.size());  // the error first (Messages follows the results)
                d->editWhenRun = false;
            }
            d->unsavedEdits.reset();
            // Issue #121: SQL Server's explain with statistics answers with the query's rows and
            // then the plan; the plan is what was asked for, so its tab is the one shown.
            if (d->runExplain && d->runFailed == 0 && d->results.size() > 1)
                for (int i = static_cast<int>(d->results.size()) - 1; i >= 0; --i)
                    if (PlanOf(*d, *d->results[i])) {
                        d->resultTab = i;
                        break;
                    }
            if (d->editWhenRun) {
                d->editWhenRun = false;
                if (!d->results.empty() && d->runFailed == 0) ToggleEditing(*d, *d->results.back());
            }
            const int total = static_cast<int>(d->runStatements.size());
            std::wstring summary;
            if (e.cancelled) {
                summary = L"Cancelled";
                d->messages.push_back({MessageLine::Kind::Info, L"Cancelled by the user.", {}});
                if (d->textOutput) d->output.push_back({L"Cancelled by the user.", Document::OutputLine::Style::Note});
            } else if (d->runFailed > 0) {
                summary = total == 1 ? L"Failed" : std::to_wstring(d->runFailed) + L" of " + std::to_wstring(total) + L" statements failed";
            } else if (total > 1) {
                summary = std::to_wstring(d->runOk) + L" statements run";
            } else if (!d->results.empty()) {
                const ResultSet& rs = *d->results.front();
                summary = sqc::FormatCount(rs.data.rows.size()) + (rs.data.rows.size() == 1 ? L" row" : L" rows") + L" fetched";
            } else if (!d->messages.empty()) {
                summary = d->messages.back().text;
                const size_t dot = summary.find(L"  \u00B7  ");
                if (dot != std::wstring::npos) summary.resize(dot);
            }
            d->runSummary = summary + L" in " + sqc::FormatDuration(Now() - d->runStarted);
            // Fetch more (issue #89): the sort and filter the grid had before.
            if (d->restoreView && d->results.size() == 1) {
                ResultSet& rs = *d->results.front();
                rs.view = std::move(*d->restoreView);
                rs.filterText = rs.view.filter;
                if (rs.view.Active()) ApplyResultView(rs);
            }
            d->restoreView.reset();
            // Export all (issue #92): the file asked for before the query ran again.
            if (d->exportAfterRun && d->results.size() == 1 && d->runFailed == 0 && !e.cancelled)
                WriteExport(*d->results.front(), d->exportAfterRun->path, d->exportAfterRun->format);
            d->exportAfterRun.reset();
            // If the run failed or produced no grid, show the messages.
            // As text (issue #104) the log already says it, in its place: stay there.
            if ((d->results.empty() || d->runFailed > 0) && !d->textOutput) d->resultTab = static_cast<int>(d->results.size());
            // DDL changes what the tree shows: reload the schemas that are open.
            bool ddl = false;
            for (const auto& s : d->runStatements) ddl = ddl || sqc::Classify(s) == sqc::StatementKind::Ddl;
            if (ddl) RefreshTree();
            // A code tab's object may have just changed (a sync, or running the tab): compare
            // again rather than show a verdict from before the run (issue #17).
            if (d->code && (d->code->syncing || ddl)) {
                if (d->code->syncing && d->runFailed == 0 && !e.cancelled)
                    FileLog::Write(L"Synced %s on %s", d->title.c_str(), current.name.c_str());
                d->code->syncing = false;
                d->code->uncommitted = pendingChanges && !pendingLocksOnly && d->runOk > 0;
                RequestSource(*d);
            }
            break;
        }
        case T::TransactionEnded: {
            pendingChanges = e.pendingChanges;
            pendingLocksOnly = e.locksOnly;
            if (e.error) {
                ShowMessage(L"Transaction", Widen(e.message));
            } else if (Document* d = ActiveDoc()) {
                d->messages.push_back({MessageLine::Kind::Info, Widen(e.message), {}});
                d->runSummary = Widen(e.message);
            }
            FileLog::Write(L"%s: %S", current.name.c_str(), e.message.c_str());
            // Committed or rolled back: what the metadata connection sees has changed.
            if (!pendingChanges)
                for (auto& doc : docs)
                    if (doc->code && doc->code->uncommitted) {
                        doc->code->uncommitted = false;
                        RequestSource(*doc);
                    }
            break;
        }
        case T::Databases: {
            databases.clear();
            for (const auto& name : e.names) databases.push_back(Widen(name));
            const std::wstring now = Widen(e.database);
            if (now != databaseName) {
                FileLog::Write(L"%s: database %s", current.name.c_str(), now.c_str());
                databaseName = now;
                schemas.clear();  // another database's schemas, even the ones of the same name
                RefreshTree();
            }
            break;
        }
        case T::Schemas: {
            schemasLoading = false;
            std::vector<SchemaNode> next;
            for (auto& name : e.names) {
                SchemaNode n;
                n.name = name;
                for (auto& old : schemas)
                    if (old.name == name) {
                        n.expanded = old.expanded;
                        std::copy(std::begin(old.groupExpanded), std::end(old.groupExpanded), n.groupExpanded);
                        // Open packages and types stay open; their parts are asked for again
                        // once the schema's objects arrive (below), and the old ones show
                        // until then rather than the rows collapsing and reopening.
                        n.members = std::move(old.members);
                        for (auto& [key, m] : n.members) m.loaded = m.loading = false;
                    }
                next.push_back(std::move(n));
            }
            const bool first = schemas.empty();
            schemas = std::move(next);
            for (auto& n : schemas) {
                // On first load, open the connection's default schema, as Toad does.
                if (first && Widen(n.name) == schemaName) n.expanded = true;
                if (n.expanded) ExpandSchema(n);
            }
            if (browsedSchema.empty() && !schemaName.empty()) browsedSchema = Narrow(schemaName);
            break;
        }
        case T::Objects:
            for (auto& n : schemas)
                if (n.name == e.schema) {
                    n.objects = std::move(e.objects);
                    n.loaded = true;
                    n.loading = false;
                    if (completion_.open) Defer([this] { RebuildCompletion(); });  // issue #84: the names it waited for
                    // Forget objects that have gone; reload the parts of those still open.
                    std::map<std::string, MembersNode> kept;
                    for (const auto& o : n.objects) {
                        auto it = n.members.find(MembersKey(o));
                        if (it == n.members.end()) continue;
                        MembersNode& m = kept[it->first] = std::move(it->second);
                        if (m.expanded && !m.loaded && !m.loading) {
                            m.loading = true;
                            session_->LoadMembers(o);
                        }
                    }
                    n.members = std::move(kept);
                }
            break;
        case T::Members:
            // Code completion's request (issue #84), whether or not the tree has it open.
            if (const std::string key = Narrow(current.id) + "\x1F" + e.object.schema + "\x1F" + MembersKey(e.object);
                completionMembersLoading_.erase(key)) {
                completionMembers_[key] = e.members;
                if (completion_.open) RebuildCompletion();
            }
            for (auto& n : schemas)
                if (n.name == e.object.schema) {
                    auto it = n.members.find(MembersKey(e.object));
                    if (it == n.members.end()) break;
                    it->second.members = std::move(e.members);
                    it->second.loaded = true;
                    it->second.loading = false;
                }
            break;
        case T::Value:  // issue #97
            OnValueLoaded(e);
            break;
        case T::ImportProgress:  // issue #91
        case T::ImportFinished:
            OnImportEvent(e);
            break;
        case T::Designs:  // issue #95, and the ER diagram's (issue #99)
            if (OnDiagramDesigns(e)) break;
            OnCompareDesigns(e);
            break;
        case T::Columns: {  // issue #84
            if (e.run != 0 && OnImportColumns(e)) break;  // the import dialog's table (issue #91)
            if (e.run != 0 && OnDesignerCatalog(e)) break;  // the table designer's (issue #90)
            if (e.run != 0) {  // a table to edit the rows of (issue #85)
                OnEditInfo(e);
                break;
            }
            const std::string key = Narrow(current.id) + "\x1F" + e.object.schema + "\x1F" + e.object.name;
            completionColumnsLoading_.erase(key);
            completionColumns_[key] = std::move(e.tableColumns);  // a failure caches "none" rather than asking on every key
            if (completion_.open) RebuildCompletion();
            break;
        }
        case T::TableDetails:
            if (e.object.schema == browsed.schema && e.object.name == browsed.name && e.object.type == browsed.type) {
                browsedColumns = std::move(e.tableColumns);
                browsedIndexes = std::move(e.indexes);
                browsedDdl = std::move(e.ddl);
                browsedDdlError = e.error ? e.message : std::string();
                browsedLoaded = true;
                browsedLoading = false;
            }
            break;
        case T::Detail:
            // Issue #45: the Used by list an open confirmation asked for, browsed object or not.
            if (usedByWait.waiting && e.tab == sqc::DetailTab::UsedBy && e.object.schema == usedByWait.object.schema &&
                e.object.name == usedByWait.object.name && e.object.type == usedByWait.object.type)
                OnUsedByForDialog(e.detail);
            if (e.object.schema == browsed.schema && e.object.name == browsed.name && e.object.type == browsed.type) {
                BrowsedDetail& d = browsedDetails[e.tab];
                d.result.data.columns = std::move(e.detail.columns);
                d.result.data.rows = std::move(e.detail.rows);
                d.result.data.complete = !e.detail.limited;
                d.result.data.limited = e.detail.limited;
                d.result.grid = GridState{};
                // The Data tab's rows are the table's: an INSERT export can name it (issue #92).
                d.result.sourceTable = e.tab == sqc::DetailTab::Data ? QualifiedName(browsed) : std::wstring();
                d.text = std::move(e.detail.text);
                d.error = std::move(e.detail.error);
                d.schemaColumn = e.detail.schemaColumn;
                d.nameColumn = e.detail.nameColumn;
                d.typeColumn = e.detail.typeColumn;
                d.linkType = e.detail.linkType;
                d.loaded = true;
                d.loading = false;
            }
            break;
        case T::Monitor: {  // issue #48
            BrowsedDetail& d = monitor[e.monitor];
            // A refresh keeps the grid's scroll, column widths and selection when the shape is
            // the same, so auto-refresh does not throw the user back to the top every few seconds.
            const bool sameShape = d.result.data.columns.size() == e.detail.columns.size();
            // Issue #56: this app's own sessions (the "This app" column), left out when asked.
            d.hiddenOwn = 0;
            if (settings.monitorHideOwn) {
                int own = -1;
                for (size_t i = 0; i < e.detail.columns.size(); ++i)
                    if (e.detail.columns[i].name == "This app") own = static_cast<int>(i);
                if (own >= 0) {
                    auto& rows = e.detail.rows;
                    const size_t before = rows.size();
                    rows.erase(std::remove_if(rows.begin(), rows.end(),
                                              [own](const sqc::Row& r) { return !r[own].null && r[own].text == "Yes"; }),
                               rows.end());
                    d.hiddenOwn = before - rows.size();
                }
            }
            d.result.data.columns = std::move(e.detail.columns);
            d.result.data.rows = std::move(e.detail.rows);
            d.result.data.complete = !e.detail.limited;
            d.result.data.limited = e.detail.limited;
            if (!sameShape) {
                d.result.grid = GridState{};
                d.result.view = sqc::RowView{};
            } else if (d.result.view.Active()) {  // Top SQL's sort (issue #96), kept through a refresh
                d.result.view.order.clear();
                d.result.view.hidden.clear();
                d.result.view.hiddenOrder.clear();
                sqc::ApplyRowView(d.result.data, d.result.view);
            }
            const int last = static_cast<int>(d.result.data.rows.size()) - 1;
            d.result.grid.curRow = std::clamp(d.result.grid.curRow, 0, std::max(0, last));
            d.result.grid.ancRow = std::clamp(d.result.grid.ancRow, 0, std::max(0, last));
            d.error = std::move(e.detail.error);
            d.schemaColumn = e.detail.schemaColumn;
            d.nameColumn = e.detail.nameColumn;
            d.typeColumn = e.detail.typeColumn;
            d.linkType = e.detail.linkType;
            d.sessionColumn = e.detail.sessionColumn;
            d.serialColumn = e.detail.serialColumn;
            d.loaded = true;
            d.loading = false;
            d.loadedAt = Now();
            break;
        }
        case T::Killed:  // issue #59
            FileLog::Write(L"%S: %S", e.summary.c_str(), e.error ? e.message.c_str() : "done");
            if (e.error)
                ShowMessage(L"Couldn't end the session", Widen(e.message) + L"\n\n" + Widen(e.summary));
            LoadMonitor(e.monitor, true);  // either way: show what the server now says
            break;
        case T::SearchResults:
            if (e.message == Narrow(searchText)) {
                searchResults = std::move(e.objects);
                searchFor = e.message;
                searchHot = 0;
            }
            break;
        case T::MetadataFailed:
            schemasLoading = false;
            browsedLoading = false;
            {
                // Issues #34, #48: a grid waiting on a dropped connection would wait for ever.
                auto fail = [&](auto& grids) {
                    for (auto& [key, d] : grids)
                        if (d.loading) {
                            d.loading = false;
                            d.loaded = true;
                            d.error = e.message;
                            d.loadedAt = Now();
                        }
                };
                fail(browsedDetails);
                fail(monitor);
            }
            for (auto& n : schemas) {
                n.loading = false;
                for (auto& [key, m] : n.members) m.loading = false;
            }
            FileLog::Write(L"Metadata query failed: %S", e.message.c_str());
            if (Document* d = ActiveDoc()) d->messages.push_back({MessageLine::Kind::Error, Widen(e.message), L"(object browser)"});
            break;
        case T::ToolResult:
            OnToolResult(e);
            break;
        case T::SourceLoaded:
            OnSourceLoaded(e);
            break;
        case T::QueryResult:
            if (OnDesignerCatalog(e)) break;  // issue #90
            if (OnSchemaDdl(e)) break;  // issue #47
            OnCallArguments(e);  // issue #51
            break;
        case T::ExportProgress:
        case T::ExportFinished:
            if (OnAssistantCompareEvent(e)) break;  // Claude's, not the page's (issue #67)
            OnExportEvent(e);
            break;
        default:
            break;
    }
}

void App::RecordHistory(Document& doc, const sqc::SessionEvent& e) {
    if (e.statement < 0 || e.statement >= static_cast<int>(doc.runStatements.size())) return;
    sqc::HistoryEntry h;
    h.when = static_cast<int64_t>(std::time(nullptr));
    h.connection = current.name;
    h.sql = doc.runStatements[e.statement];
    h.seconds = e.elapsed;
    h.ok = !e.error;
    h.message = Widen(e.message);
    const int ri = e.statement < static_cast<int>(doc.runResultOf.size()) ? doc.runResultOf[e.statement] : -1;
    h.rows = ri >= 0 ? static_cast<int64_t>(doc.results[ri]->data.rows.size()) : e.affected;
    history.Add(h);
    ++historyRevision;
}

// -------------------------------------------------------------------------------------------
// Running SQL

void App::StartRun(Document& doc, std::vector<std::wstring> statements, bool explain, RunBinds binds, bool script) {
    if (statements.empty()) return;
    if (!Connected()) {
        if (connecting)
            ShowMessage(L"Still connecting", L"Wait for the connection to " + current.name + L" to open, then run again.");
        else
            OpenConnections();
        return;
    }
    if (doc.running || session_->Busy()) {
        ShowMessage(L"Already running", L"A statement is still running on this connection. Stop it (Ctrl+Break) or "
                                        L"wait for it to finish.");
        return;
    }
    // Production safety (issue #9): one deliberate confirmation before anything that
    // changes data or structure on a Production connection - Toad's "are you sure" moment.
    if (!explain && settings.confirmProduction && current.environment == sqc::Environment::Production) {
        int modifying = 0;
        std::wstring first;
        for (const auto& s : statements)
            if (sqc::IsModifying(sqc::Classify(s))) {
                if (modifying++ == 0) first = Preview(s, 120);
            }
        if (modifying > 0) {
            std::wstring message = L"This changes " + current.name + L", a Production connection.\n\n" + first;
            if (modifying > 1) message += L"\n\n\u2026and " + std::to_wstring(modifying - 1) + L" more modifying statement" + (modifying > 2 ? L"s" : L"") + L".";
            Document* target = &doc;
            Confirm(L"Run on Production?", message, L"Run", true,
                    [this, target, statements = std::move(statements), explain, binds = std::move(binds), script]() mutable {
                        for (auto& d : docs)
                            if (d.get() == target) BeginRun(*target, std::move(statements), explain, std::move(binds), script);
                    });
            return;
        }
    }
    BeginRun(doc, std::move(statements), explain, std::move(binds), script);
}

void App::BeginRun(Document& doc, std::vector<std::wstring> statements, bool explain, RunBinds binds, bool script) {
    if (!Connected()) return;
    CloseMenu();  // a grid menu's items point at the results being cleared (issue #30)
    doc.results.clear();
    doc.messages.clear();
    // Issue #104: a script of several statements as one text log. One statement, or Execute,
    // keeps its grid: that is the result the user is looking at.
    doc.textOutput = script && !explain && settings.scriptTextOutput && statements.size() > 1;
    doc.output.clear();
    doc.outputWidest = 0;
    doc.outputScroll = doc.outputScrollX = 0;
    doc.resultTab = doc.textOutput ? -1 : 0;
    doc.runStatements = std::move(statements);
    doc.runResultOf.assign(doc.runStatements.size(), -1);
    doc.runExplain = explain;
    doc.runOk = doc.runFailed = 0;
    doc.runSeconds = 0;
    doc.runSummary.clear();
    doc.running = true;
    doc.runStarted = Now();
    std::vector<std::string> utf8;
    for (const auto& s : doc.runStatements) utf8.push_back(Narrow(s));
    sqc::RunOptions options;
    options.fetchLimit = doc.fetchLimitOnce ? doc.fetchLimitOnce : static_cast<size_t>(settings.fetchLimit);
    doc.fetchLimitOnce = 0;
    // A grid save (issue #85) always stops at its first error: the edits come back to be fixed,
    // and the statements after the failure must not have run, or saving again repeats them.
    options.stopOnError = settings.stopOnError || doc.unsavedEdits != nullptr;
    // An explain runs to its end whatever fails: SQL Server's last statement switches SHOWPLAN
    // or STATISTICS PROFILE off again, and must run after an error too (issue #121).
    if (explain) options.stopOnError = false;
    options.drainPastLimit = explain && doc.explainActual;  // the profile follows the last row (issue #121)
    options.serverOutput = settings.serverOutput;
    doc.runBinds = binds;  // for Fetch more (issue #89)
    options.binds = std::move(binds);
    doc.runId = session_->Run(std::move(utf8), options);
    UpdateTimers();
    Invalidate();
}

void App::ExecuteCurrent() {
    Document* d = ActiveDoc();
    if (!d) return;
    Navigate(Page::Editor);
    sqc::TextBuffer& b = d->buffer;
    const sqc::Dialect dialect = CurrentDialect();
    if (b.HasSelection()) {
        const std::wstring text = b.SelectedText();
        std::vector<std::wstring> statements;
        for (const auto& s : sqc::SplitStatements(text, dialect)) statements.push_back(text.substr(s.begin, s.end - s.begin));
        d->view.flashBegin = b.SelStart();
        d->view.flashEnd = b.SelEnd();
        d->view.flashAt = Now();
        RunWithVariables(*d, std::move(statements), false);
        return;
    }
    const std::wstring text = b.GetText();
    uint32_t begin = 0, end = 0;
    if (!sqc::StatementAtCaret(text, dialect, b.OffsetOf(b.caret), begin, end)) {
        d->runSummary = L"No statement at the caret";
        Invalidate();
        return;
    }
    d->view.flashBegin = b.PosOf(begin);
    d->view.flashEnd = b.PosOf(end);
    d->view.flashAt = Now();
    RunWithVariables(*d, {text.substr(begin, end - begin)}, false);
}

void App::RunScript() {
    Document* d = ActiveDoc();
    if (!d) return;
    Navigate(Page::Editor);
    sqc::TextBuffer& b = d->buffer;
    const std::wstring text = b.HasSelection() ? b.SelectedText() : b.GetText();
    std::vector<std::wstring> statements;
    for (const auto& s : sqc::SplitStatements(text, CurrentDialect())) statements.push_back(text.substr(s.begin, s.end - s.begin));
    if (statements.empty()) {
        d->runSummary = L"Nothing to run";
        Invalidate();
        return;
    }
    RunWithVariables(*d, std::move(statements), false, true);
}

void App::Explain(bool actual) {
    Document* d = ActiveDoc();
    if (!d) return;
    Navigate(Page::Editor);
    sqc::TextBuffer& b = d->buffer;
    std::wstring statement;
    if (b.HasSelection()) {
        statement = std::wstring(sqc::TrimView(b.SelectedText()));
    } else {
        const std::wstring text = b.GetText();
        uint32_t begin = 0, end = 0;
        if (sqc::StatementAtCaret(text, CurrentDialect(), b.OffsetOf(b.caret), begin, end)) {
            statement = text.substr(begin, end - begin);
            d->view.flashBegin = b.PosOf(begin);
            d->view.flashEnd = b.PosOf(end);
            d->view.flashAt = Now();
        }
    }
    if (statement.empty()) return;
    ExplainText(*d, std::move(statement), actual);
}

// The engines' own plan statements (sqc::plan, issue #96); the UI builds them (it knows the
// engine) so the session needs no special path - an explain is just a run whose result tab
// says so, drawn as a tree. Through RunWithVariables first: a &name must be filled in before
// the plan can be asked for (RunFilledIn wraps it).
void App::ExplainText(Document& d, std::wstring text, bool actual) {
    d.explainedText = text;
    d.explainActual = actual;
    RunWithVariables(d, {std::move(text)}, true);
}

sqc::plan::Server App::PlanServer() const { return sqc::plan::ParseServer(CurrentDialect(), Narrow(serverVersion)); }

// Issue #88. Ctrl+Shift+F: the selection, or the whole tab, through sqc::FormatSql - in one
// Replace, so one Undo puts it back. When the formatter's own check refuses its result (it
// would have changed more than whitespace and case), nothing changes and the status bar says
// so: a formatter that might alter what runs is worse than none.
void App::FormatSql() {
    Document* d = ActiveDoc();
    if (!d) return;
    Navigate(Page::Editor);
    sqc::TextBuffer& b = d->buffer;
    sqc::FormatOptions o;
    o.keywords = static_cast<sqc::FormatOptions::Case>(std::clamp(settings.formatKeywords, 0, 2));
    o.identifiers = static_cast<sqc::FormatOptions::Case>(std::clamp(settings.formatIdentifiers, 0, 2));
    o.indent = settings.formatIndent;
    o.commaFirst = settings.formatCommaFirst;
    o.breakAndOr = settings.formatBreakAndOr;
    const bool sel = b.HasSelection();
    const std::wstring text = sel ? b.SelectedText() : b.GetText();
    const sqc::TextPos from = sel ? b.SelStart() : sqc::TextPos{};
    const sqc::TextPos to = sel ? b.SelEnd() : b.PosOf(static_cast<uint32_t>(text.size()));
    const sqc::FormatResult r = sqc::FormatSql(text, CurrentDialect(), o);
    if (!r.ok) {
        d->runSummary = L"Not formatted: the result would have differed in more than layout";
        FileLog::Write(L"Format refused its own result (%zu characters)", text.size());
        Invalidate();
        return;
    }
    // The line breaks after the last token, which the formatter does not give back: a whole
    // tab keeps its final line end, a selection of whole lines stays whole lines.
    std::wstring out = r.text;
    size_t tail = text.size();
    while (tail > 0 && text[tail - 1] == L'\n') --tail;
    if (!out.empty()) out += text.substr(tail);
    if (out == text) {
        d->runSummary = L"Already formatted";
        Invalidate();
        return;
    }
    const int line = b.caret.line;
    b.Replace(from, to, out);
    if (sel)
        b.anchor = from;  // the formatted text stays selected (the caret is at its end)
    else
        b.caret = b.anchor = {std::min(line, b.LineCount() - 1), 0};
    d->view.revealCaret = true;
    d->runSummary = sel ? L"Formatted the selection (Ctrl+Z undoes it)" : L"Formatted (Ctrl+Z undoes it)";
    Invalidate();
}

void App::StopRun() {
    if (session_ && session_->Busy()) {
        session_->Cancel();
        if (Document* d = ActiveDoc()) d->runSummary = L"Cancelling\u2026";
        Invalidate();
        return;
    }
    // The tab says it is running but the session is idle: its run's end was lost (issue #12
    // was one way). Stop must still bring the tab back rather than be a dead button.
    if (Document* d = ActiveDoc(); d && d->running) {
        d->running = false;
        d->runId = 0;
        d->runSummary = L"Stopped";
        d->messages.push_back({MessageLine::Kind::Info, L"Stopped: the connection had no statement running.", {}});
        FileLog::Write(L"Stop cleared a tab whose run had already ended");
        UpdateTimers();
        Invalidate();
    }
}

void App::Commit() {
    if (!Connected()) return;
    if (session_->Busy()) {
        ShowMessage(L"Still running", L"Wait for the running statement to finish, or stop it, before committing.");
        return;
    }
    session_->Commit();
}

void App::Rollback() {
    if (!Connected()) return;
    if (session_->Busy()) {
        ShowMessage(L"Still running", L"Wait for the running statement to finish, or stop it, before rolling back.");
        return;
    }
    session_->Rollback();
}

void App::RunInNewTab(std::wstring sql) {
    Document& d = NewDocument(sql);
    Navigate(Page::Editor);
    StartRun(d, {sql}, false);
}

void App::CopyResult(const ResultSet& result, bool headers) {
    sqc::CellRange all;
    all.row0 = 0;
    all.col0 = 0;
    all.row1 = static_cast<int>(result.data.rows.size()) - 1;
    all.col1 = static_cast<int>(result.data.columns.size()) - 1;
    SetClipboardText(sqc::ToTsv(result.data, all, headers));
}

void App::ExportResult(const ResultSet& result) {
    const ResultSet* r = &result;
    Defer([this, r] {
        // Issue #92: CSV, Excel, JSON, XML, Markdown, HTML or INSERTs, by the type picked.
        auto path = shell::PickSaveFile(hwnd_, shell::FileKind::Export, L"result");
        if (!path) return;
        const sqc::ExportFormat format = sqc::ExportFormatForPath(*path).value_or(sqc::ExportFormat::Csv);
        // The fetch limit stopped this result short: the file can have every row, by running
        // the query again (Fetch all, issue #89) and writing it when that is in.
        Document* owner = nullptr;
        for (auto& d : docs)
            if (d->results.size() == 1 && d->results.front().get() == r) owner = d.get();
        if (owner && CanFetchMore(*owner, *r)) {
            const std::wstring fetched = sqc::FormatCount(r->data.rows.size());
            const std::wstring file = *path;
            Confirm(L"Export every row?",
                    L"Only the first " + fetched + L" rows were fetched (the fetch limit). Run the query again and export "
                    L"all of its rows, or export the " + fetched + L" in the grid?",
                    L"Run again, export all", false,
                    [this, owner, file, format] {
                        for (auto& d : docs)
                            if (d.get() == owner && !d->results.empty()) {
                                d->exportAfterRun = {file, format};
                                FetchMore(*d, true);
                            }
                    },
                    L"Export " + fetched + L" rows",
                    [this, owner, file, format] {
                        for (auto& d : docs)
                            if (d.get() == owner && !d->results.empty()) WriteExport(*d->results.front(), file, format);
                    });
            return;
        }
        WriteExport(*r, *path, format);
    });
}

void App::WriteExport(const ResultSet& r, const std::wstring& path, sqc::ExportFormat format) {
    if (format == sqc::ExportFormat::Excel && r.data.rows.size() >= sqc::kExcelMaxRows)
        ShowMessage(L"Too many rows for Excel", L"A sheet holds " + sqc::FormatCount(sqc::kExcelMaxRows - 1) +
                                                    L" rows under its header; the rest are left out. Export to CSV for all of them.");
    // INSERTs name the table when it is known (the schema browser's Data tab); otherwise the
    // placeholder Copy as INSERT uses, rather than a guess from the SQL.
    const std::string bytes = sqc::ExportResultData(r.data, format, r.sourceTable, CurrentDialect());
    std::wstring error;
    if (!shell::WriteBytes(path, bytes, error))
        ShowMessage(L"Couldn't export", error);
    else
        FileLog::Write(L"Exported %zu rows to %s", r.data.rows.size(), path.c_str());
}

// -------------------------------------------------------------------------------------------
// Documents

std::wstring TransactionWords(bool pendingChanges, bool locksOnly) {
    if (!pendingChanges) return {};
    return locksOnly ? L"an open transaction holding locks" : L"uncommitted changes";
}

Document& App::NewDocument(std::wstring text, std::wstring title) {
    auto d = std::make_unique<Document>();
    if (title.empty()) {
        int n = 1;
        for (;;) {
            const std::wstring candidate = L"Query " + std::to_wstring(n);
            bool used = false;
            for (const auto& o : docs) used = used || o->title == candidate;
            if (!used) break;
            ++n;
        }
        title = L"Query " + std::to_wstring(n);
    }
    d->title = std::move(title);
    d->buffer.SetText(text);
    d->buffer.MarkSaved();
    docs.push_back(std::move(d));
    activeDoc = docs.size() - 1;
    Invalidate();
    return *docs.back();
}

void App::CloseDocument(size_t index) {
    if (index >= docs.size()) return;
    CloseMenu();  // its items may point at this tab (issue #30)
    Document* d = docs[index].get();
    auto close = [this, d] {
        for (size_t i = 0; i < docs.size(); ++i)
            if (docs[i].get() == d) {
                if (d->running) StopRun();
                // A tab left of the active one closed (issue #79: background tabs close directly now):
                // the active tab moved down one, and must stay the active one.
                if (i < activeDoc) --activeDoc;
                docs.erase(docs.begin() + static_cast<ptrdiff_t>(i));
                if (docs.empty()) NewDocument();
                activeDoc = std::min(activeDoc, docs.size() - 1);
                break;
            }
        Invalidate();
    };
    // Unsaved scratch SQL survives a restart (SaveTabs), so only a file that has diverged
    // from what is on disk is worth asking about.
    if (d->Dirty() && !d->path.empty())
        Confirm(L"Save changes?", L"Save the changes to " + shell::FileName(d->path) + L" before closing?", L"Save", false,
                [this, d, close] {
                    if (SaveDocument(*d, false)) close();
                },
                L"Don't save", close);
    else
        close();
}

void App::OpenFile() {
    auto picked = shell::PickOpenFile(hwnd_, shell::FileKind::Sql, L"Open SQL script");
    if (picked) OpenFilePath(*picked);
}

void App::OpenFilePath(const std::wstring& file) {
    const std::wstring* path = &file;
    for (size_t i = 0; i < docs.size(); ++i)
        if (_wcsicmp(docs[i]->path.c_str(), path->c_str()) == 0) {
            activeDoc = i;
            Navigate(Page::Editor);
            Invalidate();
            return;
        }
    std::wstring text, error;
    if (!shell::ReadTextFile(*path, text, error)) {
        ShowMessage(L"Couldn't open", *path + L"\n\n" + error);
        return;
    }
    // Replace an untouched empty tab rather than piling up "Query 1"s.
    Document* d = ActiveDoc();
    if (!d || d->Dirty() || !d->path.empty() || !sqc::IsBlank(d->buffer.GetText())) d = &NewDocument();
    d->buffer.SetText(text);
    d->buffer.MarkSaved();
    d->path = *path;
    d->title = shell::FileName(*path);
    d->view = {};
    d->lineFeeds = text.find(L"\r\n") == std::wstring::npos && text.find(L'\n') != std::wstring::npos;
    BindCodeTabs();  // a file from the connection's git folder becomes a code tab (issue #17)
    Navigate(Page::Editor);
    Invalidate();
}

bool App::SaveDocument(Document& doc, bool saveAs) {
    std::wstring path = doc.path;
    if (path.empty() || saveAs) {
        auto picked = shell::PickSaveFile(hwnd_, shell::FileKind::Sql, doc.path.empty() ? doc.title + L".sql" : shell::FileName(doc.path));
        if (!picked) return false;
        path = *picked;
    }
    std::wstring error;
    // A code tab's file may be the first of its schema or kind: its folders may not exist yet.
    if (doc.code) {
        const size_t slash = path.find_last_of(L"\\/");
        if (slash != std::wstring::npos) SHCreateDirectoryExW(nullptr, path.substr(0, slash).c_str(), nullptr);
    }
    if (!shell::WriteTextFile(path, doc.buffer.GetText(), error, doc.lineFeeds)) {
        ShowMessage(L"Couldn't save", path + L"\n\n" + error);
        return false;
    }
    doc.path = path;
    doc.title = shell::FileName(path);
    doc.buffer.MarkSaved();
    doc.restoredDirty = false;
    if (doc.code) EvaluateCode(doc);
    // The Source control page lists it now (and a plain file saved into the folder may be code).
    if (git.Ready()) {
        BindCodeTabs();
        RefreshGit(false);
    }
    Invalidate();
    return true;
}

// Open tabs, scratch text included, are kept across restarts in %LOCALAPPDATA% - Toad and
// Workbench both do this, and losing an afternoon's ad-hoc SQL to a closed window is the
// complaint it prevents. Each tab is N.sql; N.path holds the file it came from, if any.
//
// Each connection's tabs are kept apart, in a folder named by its profile id; the unconnected
// workspace's tabs sit in the tabs folder itself, which is where every tab lived before the
// connections panel - so an existing install's tabs come back as the unconnected ones, and the
// first connection opened takes them over.
std::wstring App::TabsFolder(const Workspace& w) {
    const std::wstring dir = TabsDirectory();
    if (dir.empty() || w.Unconnected()) return dir;
    std::wstring id;
    for (wchar_t c : w.current.id) id += wcschr(L"<>:\"/\\|?*", c) ? L'_' : c;  // ids are GUIDs; be safe anyway
    return dir + L"\\" + id;
}

void App::SaveTabs() {
    for (auto& w : workspaces) SaveTabs(*w);
}

void App::SaveTabs(Workspace& w) {
    WorkspaceScope scope(*this, w);
    const std::wstring dir = TabsFolder(w);
    if (dir.empty()) return;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    std::wstring error;
    for (size_t i = 0; i < docs.size(); ++i) {
        const Document& d = *docs[i];
        const std::wstring base = dir + L"\\" + std::to_wstring(i);
        shell::WriteTextFile(base + L".sql", d.buffer.GetText(), error);
        // Line 1: the file path (may be empty); line 2: dirty flag; line 3: title.
        shell::WriteTextFile(base + L".tab", d.path + L"\n" + (d.Dirty() ? L"1" : L"0") + L"\n" + d.title, error);
    }
    const std::wstring active = std::to_wstring(activeDoc);
    shell::WriteTextFile(dir + L"\\active", active, error);
}

void App::RestoreTabs(Workspace& w) {
    WorkspaceScope scope(*this, w);
    const std::wstring dir = TabsFolder(w);
    if (dir.empty()) return;
    for (int i = 0; i < 200; ++i) {
        const std::wstring base = dir + L"\\" + std::to_wstring(i);
        std::wstring text, meta, error;
        if (!shell::ReadTextFile(base + L".sql", text, error)) break;
        shell::ReadTextFile(base + L".tab", meta, error);
        std::vector<std::wstring> parts;
        size_t start = 0;
        for (;;) {
            size_t nl = meta.find(L'\n', start);
            std::wstring part = meta.substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
            if (!part.empty() && part.back() == L'\r') part.pop_back();
            parts.push_back(part);
            if (nl == std::wstring::npos) break;
            start = nl + 1;
        }
        std::wstring normalised;
        for (wchar_t c : text)
            if (c != L'\r') normalised += c;
        const std::wstring path = !parts.empty() ? parts[0] : L"";
        const bool dirty = parts.size() > 1 && parts[1] == L"1";
        const std::wstring title = parts.size() > 2 && !parts[2].empty() ? parts[2] : (path.empty() ? L"" : shell::FileName(path));
        Document& d = NewDocument(normalised, title);
        d.path = path;
        d.restoredDirty = dirty && !path.empty();  // a file edited but not saved before the restart
    }
    std::wstring active, error;
    if (shell::ReadTextFile(dir + L"\\active", active, error) && !docs.empty())
        activeDoc = std::min<size_t>(static_cast<size_t>(_wtoi(active.c_str())), docs.size() - 1);
}

void App::RequestClose() {
    if (closing_) return;
    // Running terminals (issue #36) are asked about once, for all of them, before the rest.
    if (const int running = RunningTerminals(); running > 0 && !terminalsConfirmed_) {
        Confirm(running == 1 ? L"End the running terminal?" : L"End the running terminals?",
                (running == 1 ? std::wstring(L"A terminal is") : std::to_wstring(running) + L" terminals are") +
                    L" still running. Closing the app ends " + (running == 1 ? L"it, and anything running in it." : L"them, and anything running in them."),
                L"End and close", true, [this] {
                    terminalsConfirmed_ = true;
                    RequestClose();
                });
        return;
    }
    auto finish = [this] {
        closing_ = true;
        WINDOWPLACEMENT wp{sizeof(wp)};
        if (GetWindowPlacement(hwnd_, &wp)) {
            settings.normalRect = wp.rcNormalPosition;
            settings.maximized = IsZoomed(hwnd_) != FALSE;
            settings.hasPlacement = true;
        }
        settings.Save();
        SaveTabs();
        terminals.clear();  // each session's destructor ends its program
        for (auto& w : workspaces)
            if (w->session_) {
                w->session_->Cancel();
                w->session_.reset();  // joins the workers: closes the connections cleanly
            }
        FileLog::Write(L"Closing");
        DestroyWindow(hwnd_);
    };
    // Uncommitted changes would be rolled back by the server when the connection closes.
    // Say so, rather than letting the user find out later - for every open connection.
    std::wstring open;
    for (auto& w : workspaces)
        if (w->connected && w->pendingChanges) open += (open.empty() ? L"" : L", ") + w->current.name;
    if (!open.empty()) {
        // Changes or only locks (issue #54): either way closing rolls back, and the words cover both.
        Confirm(L"Uncommitted changes",
                L"There are uncommitted changes or held locks on " + open +
                    L". Closing rolls them back.\n\nCommit them first if you want to keep them.",
                L"Roll back and close", true, finish);
        return;
    }
    finish();
}

// -------------------------------------------------------------------------------------------
// Objects

void App::RefreshTree() {
    if (!Connected()) return;
    schemasLoading = true;
    for (auto& n : schemas) n.loaded = false;
    session_->LoadSchemas();
}

void App::SwitchDatabase(const std::wstring& database) {
    // The same one is no switch: nothing would answer to clear schemasLoading. A failed USE
    // answers with MetadataFailed, which does.
    if (!Connected() || database.empty() || database == databaseName) return;
    schemasLoading = true;
    session_->UseDatabase(Narrow(database));
}

void App::ExpandSchema(SchemaNode& node) {
    node.expanded = true;
    EnsureObjects(node);
}

void App::EnsureObjects(SchemaNode& node) {
    if (!node.loaded && !node.loading && Connected()) {
        node.loading = true;
        session_->LoadObjects(node.name);
    }
}

std::string MembersKey(const sqc::ObjectInfo& object) {
    return std::to_string(static_cast<int>(object.type)) + ":" + object.name;
}

void App::ToggleMembers(SchemaNode& node, const sqc::ObjectInfo& object) {
    MembersNode& m = node.members[MembersKey(object)];
    m.expanded = !m.expanded;
    // Loaded once, on first opening; Refresh reloads it. A package's spec rarely changes while
    // the tree is open, and reloading on every open would make the chevron feel slow.
    if (m.expanded && !m.loaded && !m.loading && Connected()) {
        m.loading = true;
        session_->LoadMembers(object);
    }
}

void App::ShowObject(const sqc::ObjectInfo& object) {
    if (!Connected()) return;
    // A search hit on a column carries the table; show the table.
    browsed = object;
    browsedSchema = object.schema;
    browsedLoaded = false;
    browsedLoading = true;
    browsedColumns.clear();
    browsedIndexes.clear();
    browsedDdl.clear();
    browsedDdlError.clear();
    CloseMenu();  // a grid menu holds a pointer into the tabs about to be dropped
    browsedDetails.clear();
    session_->LoadTableDetails(object);
    for (auto& n : schemas)
        if (n.name == object.schema) ExpandSchema(n);
    Navigate(Page::Schema);
    Invalidate();
}

void App::LoadBrowsedDetail(sqc::DetailTab tab) {
    BrowsedDetail& d = browsedDetails[tab];
    if (d.loaded || d.loading || !Connected() || browsed.name.empty()) return;
    d.loading = true;
    // The Data tab is a preview: Query top rows opens the full fetch limit in the editor.
    session_->LoadDetail(browsed, tab, tab == sqc::DetailTab::Data ? 500 : 5000);
}

void App::LoadMonitor(sqc::MonitorView view, bool force) {
    BrowsedDetail& d = monitor[view];
    if (d.loading || !Connected() || (d.loaded && !force)) return;
    d.loading = true;
    session_->LoadMonitor(view, 5000);
}

bool App::KillTargetOf(const BrowsedDetail& d, int row, KillTarget& target) const {
    const auto& rows = d.result.data.rows;
    if (d.sessionColumn < 0 || row < 0 || row >= static_cast<int>(rows.size())) return false;
    const sqc::Row& r = rows[row];
    auto cell = [&](int c) { return c >= 0 && c < static_cast<int>(r.size()) && !r[c].null ? r[c].text : std::string(); };
    target.id = cell(d.sessionColumn);
    target.serial = cell(d.serialColumn);
    if (sqc::KillStatement(current.engine, target.id, target.serial, sqc::KillKind::Session).empty()) return false;
    // Who it is, in the user's terms: the row's User column, when the query has one.
    target.who = L"session " + Widen(target.id);
    for (size_t c = 0; c < d.result.data.columns.size(); ++c)
        if (d.result.data.columns[c].name == "User" && !cell(static_cast<int>(c)).empty())
            target.who += L" (" + Widen(cell(static_cast<int>(c))) + L")";
    return true;
}

void App::KillMonitorSession(sqc::MonitorView view, const KillTarget& target, sqc::KillKind kind) {
    if (!Connected()) return;
    const std::string sql = sqc::KillStatement(current.engine, target.id, target.serial, kind);
    if (sql.empty()) return;
    const bool production = current.environment == sqc::Environment::Production;
    const std::wstring where = current.name + (production ? L", a Production connection" : L"");
    std::wstring message = kind == sqc::KillKind::Session
                               ? L"This ends " + target.who + L" on " + where +
                                     L". Its connection closes and any transaction it has open is rolled back."
                               : L"This stops the statement " + target.who + L" is running on " + where +
                                     L". The session stays connected; the statement fails with an error.";
    message += L"\n\n" + Widen(sql);
    // Always confirmed: a kill is never undone. On Production the title says so too (issue #9).
    const std::wstring title = std::wstring(kind == sqc::KillKind::Session ? L"Kill session" : L"Cancel statement") +
                               (production ? L" on Production?" : L"?");
    Confirm(title, message, kind == sqc::KillKind::Session ? L"Kill session" : L"Cancel statement", true,
            [this, view, id = target.id, sql, workspace = ws_->id] {
                // Only on the connection it was asked for: the statement names that server's session.
                if (Connected() && ws_->id == workspace) session_->KillSession(view, id, sql);
            });
}
bool App::DetailRowObject(const BrowsedDetail& d, int row, sqc::ObjectInfo& o) const {
    const auto& rows = d.result.data.rows;
    if (d.nameColumn < 0 || row < 0 || row >= static_cast<int>(rows.size())) return false;
    const sqc::Row& r = rows[row];
    auto cell = [&](int c) { return c >= 0 && c < static_cast<int>(r.size()) && !r[c].null ? r[c].text : std::string(); };
    o = {};
    o.schema = d.schemaColumn >= 0 ? cell(d.schemaColumn) : browsed.schema;
    o.name = cell(d.nameColumn);
    o.type = d.linkType;
    if (d.typeColumn >= 0 && !sqc::ObjectTypeFromName(cell(d.typeColumn), o.type)) return false;  // a synonym, a LOB...
    if (o.name.empty() || o.schema.empty()) return false;
    // The tree's entry carries its detail (a trigger's table...): use it when that schema is loaded.
    for (const auto& n : schemas)
        if (n.name == o.schema)
            for (const auto& obj : n.objects)
                if (obj.name == o.name && obj.type == o.type) o.detail = obj.detail;
    return true;
}

bool App::OpenDetailRow(const BrowsedDetail& d, int row) {
    sqc::ObjectInfo o;
    if (!DetailRowObject(d, row, o)) return false;
    ShowObject(o);
    return true;
}

std::wstring App::QualifiedName(const sqc::ObjectInfo& o) const {
    const sqc::Dialect d = CurrentDialect();
    // SQLite's "main" is implied; qualifying with it only adds noise.
    if (d == sqc::Dialect::Sqlite && o.schema == "main") return sqc::QuoteIdentifier(Widen(o.name), d);
    return sqc::QuoteIdentifier(Widen(o.schema), d) + L"." + sqc::QuoteIdentifier(Widen(o.name), d);
}

void App::ShowObjectMenu(const sqc::ObjectInfo& object, const std::string& member) {
    const bool data = object.type == sqc::ObjectType::Table || object.type == sqc::ObjectType::View;
    const std::wstring name = QualifiedName(object);
    std::vector<MenuItem> items;
    // Code first (issue #17): from the git folder when it has the file, else the database.
    if (sqc::code::IsCode(object.type)) {
        if (sqc::code::HasBody(object.type)) {
            items.push_back({L"Open specification", {}, false, true, [this, object] { OpenCode(object, false); }});
            items.push_back({L"Open body", {}, false, true, [this, object] { OpenCode(object, true); }});
        } else {
            items.push_back({L"Open code", {}, false, true, [this, object] { OpenCode(object, false); }});
        }
        // Issue #51: call it with arguments - a package's routine from its tree row, or any of
        // the package's routines from the package itself.
        using T = sqc::ObjectType;
        if (current.engine == sqc::EngineKind::Oracle &&
            (object.type == T::Procedure || object.type == T::Function || object.type == T::Package)) {
            items.push_back({L"Execute...", {}, false, true, [this, object, member] { OpenCallDialog(object, member, false); }});
            items.push_back({L"Debug...", {}, false, true, [this, object, member] { OpenCallDialog(object, member, true); }});
        } else if (current.engine == sqc::EngineKind::SqlServer && (object.type == T::Procedure || object.type == T::Function)) {
            items.push_back({L"Execute...", {}, false, true, [this, object] { OpenCallDialog(object, {}, false); }});  // issue #122
        }
        items.push_back(MenuItem::Separator());
    }
    if (data) {
        items.push_back({L"Query top rows", {}, false, true, [this, name] {
                             RunInNewTab(sqc::TopRowsQuery(name, std::min(settings.fetchLimit, 1000), CurrentDialect()));
                         }});
        items.push_back({L"Edit data", {}, false, true, [this, object] { EditTableData(object); }});  // issue #85
        if (object.type == sqc::ObjectType::Table) {
            items.push_back({L"Import data\u2026", {}, false, true, [this, object] { OpenImport(object.schema, &object); }});  // issue #91
            items.push_back({L"Design table\u2026", {}, false, true, [this, object] { OpenDesigner(object, false); }});  // issue #90
            items.push_back({L"ER diagram of this table\u2026", {}, false, true,  // issue #99: it and its neighbours
                             [this, object] { OpenDiagram(object.schema, object.name); }});
        }
        items.push_back({L"Generate SELECT", {}, false, true, [this, name] {
                             if (Document* d = ActiveDoc()) {
                                 d->buffer.Insert(L"SELECT *\nFROM " + name);
                                 d->view.revealCaret = true;
                             }
                             Navigate(Page::Editor);
                         }});
    }
    if (object.type == sqc::ObjectType::Table)
        items.push_back({L"Generate INSERT", {}, false, true, [this, object, name] {
                             // Needs the column list: the schema browser has it once loaded; until
                             // then a skeleton is still useful.
                             if (Document* d = ActiveDoc()) {
                                 std::wstring cols, values;
                                 if (browsedLoaded && browsed.name == object.name && browsed.schema == object.schema)
                                     for (const auto& c : browsedColumns) {
                                         if (!cols.empty()) cols += L", ", values += L", ";
                                         cols += sqc::QuoteIdentifier(Widen(c.name), CurrentDialect());
                                         values += L"?";
                                     }
                                 d->buffer.Insert(L"INSERT INTO " + name + L" (" + cols + L")\nVALUES (" + values + L")");
                             }
                             Navigate(Page::Editor);
                         }});
    // Issue #43: UPDATE, DELETE and MERGE (MySQL: ON DUPLICATE KEY; SQLite: ON CONFLICT), keyed
    // on the primary key. They need the columns, so they are offered once the browser has them.
    if (object.type == sqc::ObjectType::Table && browsedLoaded && browsed.name == object.name &&
        browsed.schema == object.schema && !browsedColumns.empty()) {
        using G = sqc::actions::Generate;
        const std::pair<const wchar_t*, G> kinds[] = {
            {L"Generate UPDATE", G::Update}, {L"Generate DELETE", G::Delete}, {L"Generate MERGE", G::Merge}};
        for (const auto& [label, kind] : kinds)
            items.push_back({label, {}, false, true, [this, name, kind = kind, columns = browsedColumns] {
                                 if (Document* d = ActiveDoc()) {
                                     d->buffer.Insert(sqc::actions::GenerateStatement(kind, name, columns, CurrentDialect()));
                                     d->view.revealCaret = true;
                                 }
                                 Navigate(Page::Editor);
                             }});
    }
    items.push_back({L"Show in schema browser", {}, false, true, [this, object] { ShowObject(object); }});
    items.push_back({L"Show DDL", {}, false, true, [this, object] { ShowObject(object); }});
    items.push_back(MenuItem::Separator());
    items.push_back({L"Copy name", {}, false, true, [name] { SetClipboardText(name); }});
    AddObjectActions(items, object);  // Drop and the rest, last (issue #41)
    ShowMenu(std::move(items));  // issue #30: app-drawn, was TrackPopupMenuEx
}
