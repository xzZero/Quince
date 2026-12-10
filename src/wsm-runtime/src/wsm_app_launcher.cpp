// wsmaclaunch.exe — the target of every Mac app's Start menu and Desktop shortcut.
//
// A GUI-subsystem executable, so clicking a shortcut never flashes a console. It makes sure the
// WSM service is running, asks it to open the app (the service wakes the macOS runtime when it
// is asleep), and returns. If something goes wrong it says so in a normal Windows dialog.
//
//   wsmaclaunch.exe <bundle-id>          open an installed Mac app
//   wsmaclaunch.exe --install <file>     install a .dmg/.pkg/.zip/.app (Explorer double-click)
//   wsmaclaunch.exe --background         start WSMac's service at sign-in (warms the runtime)
#include <winsock2.h>
#include "wsm/api_client.hpp"
#include "wsm/api_listener.hpp"
#include "wsm/api_token.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

#pragma comment(lib, "ws2_32.lib")

namespace {

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path().wstring();
}

SOCKET connect_wsmd() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return s;
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(wsm::product::kApiPort);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) { closesocket(s); return INVALID_SOCKET; }
    return s;
}

bool ensure_service() {
    SOCKET s = connect_wsmd();
    if (s != INVALID_SOCKET) { closesocket(s); return true; }
    std::wstring path = exe_dir() + L"\\" + std::wstring(wsm::product::kDaemonExe);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(path.c_str(), nullptr, nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS,
                        nullptr, exe_dir().c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    for (int i = 0; i < 100; ++i) {
        Sleep(100);
        s = connect_wsmd();
        if (s != INVALID_SOCKET) { closesocket(s); return true; }
    }
    return false;
}

// The API token wsmacd wrote on its first start; waits for it at most 5 s. "" if missing, or
// if the API port's listener is not this install's wsmacd run by this user (never send it there).
std::string api_token() {
    const std::string root = wsm::core::resolve_wsm_root();
    for (int i = 0; i < 50; ++i) {
        if (auto token = wsm::core::read_api_token(root);
            token && wsm::core::verify_api_listener(wsm::core::sibling_daemon_exe(), wsm::product::kApiPort))
            return *token;
        Sleep(100);
    }
    return {};
}

// The reply body as JSON; a discarded value when there was no reply or it isn't JSON.
nlohmann::json call(const std::string& method, const std::string& path, const std::string& token,
                    const nlohmann::json& body, DWORD timeout_ms) {
    const auto reply = wsm::api::request(method, path, token, method == "POST" ? body.dump() : std::string(), timeout_ms);
    if (reply.status == 0) return nlohmann::json(nlohmann::json::value_t::discarded);
    return nlohmann::json::parse(reply.body, nullptr, false);
}

std::string text_field(const nlohmann::json& j, const char* key) {
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

void error_box(const std::wstring& msg) {
    MessageBoxW(nullptr, msg.c_str(), L"WSMac", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}

std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

} // namespace

std::string utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// Progress dialog for an install started from Explorer. The service does the work; this
// polls its status and closes when the app is installed (the app then opens by itself).
struct InstallUi { nlohmann::json result; std::string token; };

HRESULT CALLBACK install_cb(HWND h, UINT msg, WPARAM, LPARAM, LONG_PTR ref) {
    auto* ui = reinterpret_cast<InstallUi*>(ref);
    if (msg == TDN_CREATED) {
        SendMessageW(h, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 100));
    } else if (msg == TDN_TIMER) {
        const nlohmann::json st = call("GET", "/api/apps/install/status", ui->token, {}, 10000);
        if (!st.is_object()) return S_OK;
        SendMessageW(h, TDM_SET_PROGRESS_BAR_POS, st.value("percent", 0), 0);
        std::wstring stage = widen(text_field(st, "stage"));
        SendMessageW(h, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, reinterpret_cast<LPARAM>(stage.c_str()));
        if (st.value("done", false)) {
            ui->result = st;
            SendMessageW(h, TDM_CLICK_BUTTON, IDOK, 0);
        }
    }
    return S_OK;
}

int install(const std::wstring& file, const std::string& token) {
    std::wstring name = std::filesystem::path(file).filename().wstring();
    const nlohmann::json r = call("POST", "/api/apps/install", token, {{"path", utf8(file)}}, 60000);
    if (!r.is_object()) { error_box(L"WSMac's service didn't respond."); return 1; }
    if (!r.value("ok", false)) { error_box(widen(text_field(r, "error"))); return 1; }

    InstallUi ui;
    ui.token = token;
    TASKDIALOGCONFIG c{};
    c.cbSize = sizeof(c);
    c.dwFlags = TDF_SHOW_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    c.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    c.pszWindowTitle = L"WSMac";
    std::wstring head = L"Installing " + name;
    c.pszMainInstruction = head.c_str();
    c.pszContent = L"Getting ready";
    c.pszFooter = L"You can close this window. The app opens when it's ready.";
    c.pfCallback = install_cb;
    c.lpCallbackData = reinterpret_cast<LONG_PTR>(&ui);
    using TdiFn = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
    HMODULE cc = LoadLibraryW(L"comctl32.dll");
    auto tdi = cc ? reinterpret_cast<TdiFn>(GetProcAddress(cc, "TaskDialogIndirect")) : nullptr;
    if (tdi) {
        tdi(&c, nullptr, nullptr, nullptr);
    } else {
        for (int i = 0; i < 3600 && ui.result.is_null(); ++i) {
            Sleep(1000);
            const nlohmann::json st = call("GET", "/api/apps/install/status", token, {}, 10000);
            if (st.is_object() && st.value("done", false)) ui.result = st;
        }
    }
    if (ui.result.is_object() && !ui.result.value("ok", true)) {
        error_box(widen(text_field(ui.result, "error")));
        return 1;
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc < 2) { error_box(L"This shortcut doesn't name an app. Remove it and add the app again in WSMac."); return 2; }
    if (std::wstring(argv[1]) == L"--background") {
        WSADATA w{}; WSAStartup(MAKEWORD(2, 2), &w);
        ensure_service();
        return 0;
    }
    if (std::wstring(argv[1]) == L"--install" || std::wstring(argv[1]) == L"open") {
        if (argc < 3) return 2;
        WSADATA w{}; WSAStartup(MAKEWORD(2, 2), &w);
        if (!ensure_service()) { error_box(L"WSMac's service couldn't start."); return 1; }
        const std::string token = api_token();
        if (token.empty()) { error_box(L"WSMac's service didn't start."); return 1; }
        AllowSetForegroundWindow(ASFW_ANY);
        return install(argv[2], token);
    }
    const std::string id = utf8(argv[1]);

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    if (!ensure_service()) { error_box(L"The macOS runtime couldn't start. Open WSMac to see what's wrong."); return 1; }
    const std::string token = api_token();
    if (token.empty()) { error_box(L"WSMac's service didn't start."); return 1; }

    // Let the service bring the app's window to the front (the user just clicked its shortcut).
    AllowSetForegroundWindow(ASFW_ANY);
    // The launch job may boot macOS first (minutes); wait for it at most 15 minutes.
    const nlohmann::json r = wsm::api::run_job("/api/apps/launch", {{"id", id}}, token, 900000).value_or(nlohmann::json());
    WSACleanup();
    if (!r.is_object()) { error_box(L"The macOS runtime didn't respond. Open WSMac to see what's wrong."); return 1; }
    if (!r.value("ok", false)) {
        std::string e = text_field(r, "error");
        error_box(e.empty() ? L"The app couldn't be opened." : widen(e));
        return 1;
    }
    return 0;
}
