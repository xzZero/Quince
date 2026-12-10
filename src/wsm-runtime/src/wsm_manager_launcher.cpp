// WsmacManager.exe — True Native Win32 + Windows 11 DWM Dark/Mica + Embedded WebView2 Desktop Application
// No external Edge browser window, no --app= flag, no browser chrome.
// Automatically starts wsmacd.exe in the background and hosts the WSMac Manager interface inside a native HWND.

#include <winsock2.h>
#include "wsm/vm_paths.hpp"
#include "wsm/product.hpp"
#include <ws2tcpip.h>
#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <wrl.h>
#include <WebView2.h>

#include "wsm/api_client.hpp"
#include "wsm/api_listener.hpp"
#include "wsm/api_token.hpp"
#include "wsm/paths.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/single_instance.hpp"

#include <atomic>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_webview;
std::atomic<bool> g_password_busy{false};
std::string g_api_token;  // set once in wWinMain before the WebView exists
constexpr UINT kPasswordResult = WM_APP + 42;
struct PasswordResult { bool ok; std::string error; bool get = false; };

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::wstring json_string(const std::wstring& value) {
    std::wstring out = L"\"";
    for (wchar_t c : value) {
        if (c == L'\\' || c == L'\"') { out += L'\\'; out += c; }
        else if (c == L'\n') out += L"\\n";
        else if (c == L'\r') out += L"\\r";
        else if (c == L'\t') out += L"\\t";
        else if (c >= 32) out += c;
    }
    return out + L"\"";
}

void send_password_result(const wchar_t* action, bool ok, const std::string& value) {
    if (!g_webview) return;
    std::wstring json = L"{\"type\":\"runtimePassword\",\"action\":" + json_string(action) +
        L",\"ok\":" + (ok ? L"true" : L"false") + (ok && wcscmp(action, L"get") == 0 ? L",\"password\":" : L",\"message\":") +
        json_string(utf8_to_wide(value)) + L"}";
    g_webview->PostWebMessageAsJson(json.c_str());
}

bool is_wsmd_listening() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool ok = false;
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(wsm::product::kApiPort);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        ok = (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        closesocket(s);
    }
    WSACleanup();
    return ok;
}

// Title bar in the Manager's theme. Attribute 20 works on Windows 10 2004+; 35 and 36 (caption
// colours) only on Windows 11 and are ignored elsewhere. Colours match option A's --bg and --ink.
void set_caption_theme(HWND hwnd, bool dark) {
    const BOOL use_dark = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &use_dark, sizeof(use_dark));
    const COLORREF caption = dark ? RGB(0x20, 0x20, 0x20) : RGB(0xF3, 0xF3, 0xF3);
    const COLORREF text = dark ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x1B, 0x1B, 0x1B);
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
}

// Wakes (resumes or boots) the macOS runtime through wsmd, so a password change never fails only
// because the runtime was paused while idle. Waits for the start job to end, at most ~3 minutes.
void wake_runtime() {
    wsm::api::run_job("/api/vm/start", nlohmann::json::object(), g_api_token, 180000);
}

// L-302: the ready marker and the runtime password are the files of the instance wsmacd works on,
// not of the default instance. Unchanged (the default) when wsmacd does not answer.
void follow_service_instance() {
    if (const auto instance = wsm::api::service_instance(g_api_token)) wsm::runtime::set_active_instance(*instance);
}

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path().wstring();
}

void ensure_wsmd_running() {
    if (is_wsmd_listening()) return;
    std::wstring wsmd_path = exe_dir() + L"\\" + std::wstring(wsm::product::kDaemonExe);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(wsmd_path.c_str(), nullptr, nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, exe_dir().c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        for (int i = 0; i < 40; ++i) {
            Sleep(80);
            if (is_wsmd_listening()) break;
        }
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case kPasswordResult: {
            auto* result = reinterpret_cast<PasswordResult*>(lParam);
            g_password_busy = false;
            if (result) { send_password_result(result->get ? L"get" : L"set", result->ok, result->error); delete result; }
            return 0;
        }
        case WM_SIZE:
            if (g_controller) {
                RECT bounds{};
                GetClientRect(hwnd, &bounds);
                g_controller->put_Bounds(bounds);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = 960;
            mmi->ptMinTrackSize.y = 640;
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    // One manager window (TD-11): a second start brings the first one to the front. L-326: while
    // WSMac quits (wsmacd shuts macOS down, then closes the Manager and exits) it waits instead,
    // at most 90 s, then starts normally, wsmacd included.
    std::optional<wsm::core::SingleInstance> one_manager;
    one_manager.emplace(wsm::product::kManagerMutex);
    HWND notice = nullptr;
    HANDLE waiting = nullptr;   // the marker wsmacd's quit skips; created before the notice
    const ULONGLONG wait_start = GetTickCount64();
    for (;;) {
        const auto action = wsm::core::manager_start_action(one_manager->acquired(),
                                                            wsm::core::event_exists(wsm::product::kQuittingEvent),
                                                            GetTickCount64() - wait_start, 90000);
        if (action == wsm::core::ManagerStart::Run) break;
        if (action == wsm::core::ManagerStart::Activate) {
            if (HWND existing = FindWindowW(wsm::product::kManagerWindowClass, nullptr)) {
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            return 0;
        }
        if (action == wsm::core::ManagerStart::GiveUp) {
            if (notice) DestroyWindow(notice);
            MessageBoxW(nullptr, L"WSMac is still closing. Start it again when it has finished.", L"WSMac",
                        MB_OK | MB_ICONWARNING);
            return 1;
        }
        if (!waiting)
            waiting = CreateEventW(nullptr, TRUE, FALSE, wsm::core::manager_waiting_name(GetCurrentProcessId()).c_str());
        if (!notice) {
            const int nw = 360, nh = 80;
            notice = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"WSMac is closing, will reopen\u2026",
                                     WS_POPUP | WS_BORDER | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
                                     (GetSystemMetrics(SM_CXSCREEN) - nw) / 2, (GetSystemMetrics(SM_CYSCREEN) - nh) / 2,
                                     nw, nh, nullptr, nullptr, hInstance, nullptr);
        }
        MSG pending{};
        while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&pending); DispatchMessageW(&pending); }
        Sleep(250);
        // A held name stays held while any handle is open, ours too: close ours before asking again.
        one_manager.reset();
        one_manager.emplace(wsm::product::kManagerMutex);
    }
    if (notice) DestroyWindow(notice);
    if (waiting) CloseHandle(waiting);   // a running Manager: the next quit closes it as usual
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    ensure_wsmd_running();
    // wsmacd writes the API token on its first start: wait for it (at most 5 s). Without it the
    // UI would load but every API call would fail, so say so instead.
    // The token goes only to this install's wsmacd, run by this user, listening on the API port.
    const std::string root = wsm::core::resolve_wsm_root();
    for (int i = 0; i < 50; ++i) {
        if (auto token = wsm::core::read_api_token(root);
            token && wsm::core::verify_api_listener(wsm::core::sibling_daemon_exe(), wsm::product::kApiPort)) {
            g_api_token = *token;
            break;
        }
        Sleep(100);
    }
    if (g_api_token.empty()) {
        MessageBoxW(nullptr, L"WSMac's service didn't start.", L"WSMac", MB_OK | MB_ICONWARNING);
        CoUninitialize();
        return 1;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = wsm::product::kManagerWindowClass;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, 0));
    RegisterClassExW(&wc);

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int w = 1280, h = 820;
    int x = (sw - w) / 2, y = (sh - h) / 2;

    HWND hwnd = CreateWindowExW(
        0, wsm::product::kManagerWindowClass, L"WSMac",
        WS_OVERLAPPEDWINDOW, x, y, w, h,
        nullptr, nullptr, hInstance, nullptr
    );
    if (!hwnd) {
        CoUninitialize();
        return 1;
    }

    // Dark caption until the page reports its theme ("theme:light"/"theme:dark"); Mica on Windows 11.
    set_caption_theme(hwnd, true);
    DWORD backdrop = 2; /* DWMSBT_MAINWINDOW (Mica) */
    DwmSetWindowAttribute(hwnd, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &backdrop, sizeof(backdrop));

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    std::wstring user_data_dir = utf8_to_wide(wsm::core::resolve_wsm_root() + "\\cache\\webview2");
    std::filesystem::create_directories(user_data_dir);

    CreateCoreWebView2EnvironmentWithOptions(
        nullptr, user_data_dir.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) return result;
                env->CreateCoreWebView2Controller(
                    hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [hwnd](HRESULT res, ICoreWebView2Controller* ctrl) -> HRESULT {
                            if (FAILED(res) || !ctrl) return res;
                            g_controller = ctrl;
                            g_controller->get_CoreWebView2(&g_webview);

                            ComPtr<ICoreWebView2Settings> settings;
                            if (SUCCEEDED(g_webview->get_Settings(&settings))) {
                                settings->put_AreDefaultContextMenusEnabled(FALSE);
                                settings->put_AreDevToolsEnabled(FALSE);
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_IsZoomControlEnabled(FALSE);
                            }

                            RECT bounds{};
                            GetClientRect(hwnd, &bounds);
                            g_controller->put_Bounds(bounds);
                            // Transparent WebView so the window's Mica backdrop shows through.
                            ComPtr<ICoreWebView2Controller2> c2;
                            if (SUCCEEDED(g_controller.As(&c2))) c2->put_DefaultBackgroundColor({0, 0, 0, 0});
                            follow_service_instance();
                            const bool ready = std::filesystem::exists(wsm::runtime::active_vm(wsm::core::resolve_wsm_root()).ready_marker());
                            const std::wstring origin = L"http://127.0.0.1:" + std::to_wstring(wsm::product::kApiPort) + L"/";
                            std::wstring url = ready ? origin : origin + L"setup";
                            if (ready && wcsstr(GetCommandLineW(), L"--settings")) url += L"#settings";
                            // Every request to wsmacd carries the API token; the page never sees it.
                            g_webview->AddWebResourceRequestedFilter((origin + L"*").c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                            g_webview->add_WebResourceRequested(
                                Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                    [](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                        ComPtr<ICoreWebView2WebResourceRequest> request;
                                        ComPtr<ICoreWebView2HttpRequestHeaders> headers;
                                        if (SUCCEEDED(args->get_Request(&request)) && SUCCEEDED(request->get_Headers(&headers)))
                                            headers->SetHeader(L"Authorization", utf8_to_wide("Bearer " + g_api_token).c_str());
                                        return S_OK;
                                    }).Get(),
                                nullptr);
                            // The WebView only shows wsmacd's pages; anything else is cancelled.
                            g_webview->add_NavigationStarting(
                                Callback<ICoreWebView2NavigationStartingEventHandler>(
                                    [origin](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                        LPWSTR raw = nullptr;
                                        std::wstring uri;
                                        if (SUCCEEDED(args->get_Uri(&raw)) && raw) uri = raw;
                                        CoTaskMemFree(raw);
                                        if (uri.rfind(origin, 0) != 0) args->put_Cancel(TRUE);
                                        return S_OK;
                                    }).Get(),
                                nullptr);
                            // New windows (the Apple licence link) open in the default browser, https only.
                            g_webview->add_NewWindowRequested(
                                Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                    [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                        args->put_Handled(TRUE);
                                        LPWSTR raw = nullptr;
                                        std::wstring uri;
                                        if (SUCCEEDED(args->get_Uri(&raw)) && raw) uri = raw;
                                        CoTaskMemFree(raw);
                                        if (uri.rfind(L"https://", 0) == 0)
                                            ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                                        return S_OK;
                                    }).Get(),
                                nullptr);
                            // Drag and drop: the page posts dropped files ("install"); a web page
                            // can't see file paths, so the host reads them and hands them back.
                            g_webview->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [hwnd](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                        LPWSTR raw_source = nullptr;
                                        std::wstring source;
                                        if (SUCCEEDED(args->get_Source(&raw_source)) && raw_source) source = raw_source;
                                        CoTaskMemFree(raw_source);
                                        const std::wstring allowed = L"http://127.0.0.1:" + std::to_wstring(wsm::product::kApiPort) + L"/";
                                        const bool trusted = source == allowed || source.rfind(allowed + L"#", 0) == 0;
                                        LPWSTR raw_message = nullptr;
                                        if (trusted && SUCCEEDED(args->TryGetWebMessageAsString(&raw_message)) && raw_message) {
                                            std::wstring message(raw_message); CoTaskMemFree(raw_message);
                                            if (message == L"runtime-password:capabilities") {
                                                send_password_result(L"capabilities", true, "");
                                                return S_OK;
                                            }
                                            if (message == L"theme:light" || message == L"theme:dark") {
                                                // UI-2: the caption follows the Manager's theme (colours = Fluent --bg / --ink).
                                                set_caption_theme(hwnd, message == L"theme:dark");
                                                return S_OK;
                                            }
                                            if (message.rfind(L"runtime-password:", 0) == 0) follow_service_instance();
                                            if (message == L"runtime-password:get" &&
                                                wsm::runtime::runtime_password_pending(wsm::core::resolve_wsm_root())) {
                                                // An earlier change was interrupted: ask macOS which password it
                                                // accepts before showing one (off the UI thread; needs SSH).
                                                if (g_password_busy.exchange(true)) { send_password_result(L"get", false, "A password change is in progress."); return S_OK; }
                                                const std::string root = wsm::core::resolve_wsm_root();
                                                std::thread([hwnd, root] {
                                                    auto* result = new PasswordResult{};
                                                    result->get = true;
                                                    wake_runtime();
                                                    std::string error, password;
                                                    if (wsm::runtime::reconcile_runtime_password(root, error) &&
                                                        wsm::runtime::read_runtime_password(root, password, error)) {
                                                        result->ok = true; result->error = password;
                                                    } else {
                                                        result->ok = false; result->error = error;
                                                    }
                                                    if (!PostMessageW(hwnd, kPasswordResult, 0, reinterpret_cast<LPARAM>(result))) delete result;
                                                }).detach();
                                                return S_OK;
                                            }
                                            if (message == L"runtime-password:get") {
                                                std::string password, error;
                                                bool ok = !g_password_busy && wsm::runtime::read_runtime_password(wsm::core::resolve_wsm_root(), password, error);
                                                if (g_password_busy) error = "A password change is in progress.";
                                                send_password_result(L"get", ok, ok ? password : error);
                                                return S_OK;
                                            }
                                            const std::wstring prefix = L"runtime-password:set:";
                                            if (message.rfind(prefix, 0) == 0) {
                                                std::wstring proposed = message.substr(prefix.size());
                                                std::string password;
                                                for (wchar_t c : proposed) {
                                                    if (c < 32 || c > 126) { send_password_result(L"set", false, "Use standard printable characters without line breaks."); return S_OK; }
                                                    password.push_back(static_cast<char>(c));
                                                }
                                                if (g_password_busy.exchange(true)) { send_password_result(L"set", false, "A password change is already in progress."); return S_OK; }
                                                const std::string root = wsm::core::resolve_wsm_root();
                                                std::thread([hwnd, root, password] {
                                                    auto* result = new PasswordResult{};
                                                    try {
                                                        wake_runtime();
                                                        result->ok = wsm::runtime::change_runtime_password(root, password, result->error);
                                                    } catch (...) {
                                                        result->ok = false;
                                                        result->error = "The password change stopped unexpectedly. Check the runtime and any pending password file before retrying.";
                                                    }
                                                    if (!PostMessageW(hwnd, kPasswordResult, 0, reinterpret_cast<LPARAM>(result))) delete result;
                                                }).detach();
                                                return S_OK;
                                            }
                                        } else if (raw_message) CoTaskMemFree(raw_message);
                                        // Dropped files are handed only to the trusted page (TD-34).
                                        if (!trusted) return S_OK;
                                        ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> a2;
                                        ComPtr<ICoreWebView2ObjectCollectionView> objs;
                                        if (FAILED(ComPtr<ICoreWebView2WebMessageReceivedEventArgs>(args).As(&a2)) ||
                                            FAILED(a2->get_AdditionalObjects(&objs)) || !objs) return S_OK;
                                        UINT32 n = 0;
                                        objs->get_Count(&n);
                                        for (UINT32 i = 0; i < n; ++i) {
                                            ComPtr<IUnknown> o;
                                            ComPtr<ICoreWebView2File> file;
                                            LPWSTR path = nullptr;
                                            if (FAILED(objs->GetValueAtIndex(i, &o)) || FAILED(o.As(&file)) ||
                                                FAILED(file->get_Path(&path)) || !path) continue;
                                            std::wstring json = L"{\"installPath\":\"";
                                            for (const wchar_t* c = path; *c; ++c) {
                                                if (*c == L'\\' || *c == L'"') json += L'\\';
                                                json += *c;
                                            }
                                            json += L"\"}";
                                            CoTaskMemFree(path);
                                            if (g_webview) g_webview->PostWebMessageAsJson(json.c_str());
                                        }
                                        return S_OK;
                                    }).Get(),
                                nullptr);
                            g_webview->Navigate(url.c_str());
                            return S_OK;
                        }
                    ).Get()
                );
                return S_OK;
            }
        ).Get()
    );

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_webview.Reset();
    g_controller.Reset();
    CoUninitialize();
    return 0;
}
