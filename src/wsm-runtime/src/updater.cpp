#include "wsm/updater.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/product.hpp"
#include "wsm/version.hpp"

#include "wsm/ssh_private_key.hpp"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <softpub.h>
#include <wintrust.h>

#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

#include <nlohmann/json.hpp>

#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace wsm::runtime {
namespace {

constexpr const char* kUpdatesDisabled = "Updates are disabled in this build.";

constexpr const wchar_t* kHost = L"api.github.com";
constexpr const wchar_t* kLatestPath = wsm::product::kUpdateRepo;
constexpr const char* kWingetId = wsm::product::kWingetId;

int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string jesc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (static_cast<unsigned char>(c) >= 0x20) o += c;
    }
    return o;
}

// HTTPS GET with redirects (release assets redirect to GitHub's object storage). Writes the
// body to `file` when given, else returns it in `body`. Only https URLs are followed.
bool https_get(const std::wstring& url, std::string* body, const std::wstring& file, uint64_t max_bytes, std::string& error) {
    URL_COMPONENTS uc{}; uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[4096] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4095;
    wchar_t extra[2048] = {};
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2047;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) { error = "Bad update address."; return false; }
    HINTERNET session = WinHttpOpen(L"WSMac-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { error = "Windows' HTTP client isn't available."; return false; }
    WinHttpSetTimeouts(session, 10000, 15000, 30000, 60000);
    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    std::wstring object = std::wstring(path) + extra;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = false;
    if (request) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
        if (WinHttpSendRequest(request, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0, len = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &len, WINHTTP_NO_HEADER_INDEX);
            if (status == 200) {
                std::ofstream out;
                if (!file.empty()) out.open(fs::path(file), std::ios::binary | std::ios::trunc);
                uint64_t total = 0;
                ok = file.empty() || static_cast<bool>(out);
                for (DWORD avail = 0; ok && WinHttpQueryDataAvailable(request, &avail) && avail;) {
                    std::vector<char> buf(avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(request, buf.data(), avail, &got)) { ok = false; break; }
                    total += got;
                    if (total > max_bytes) { ok = false; error = "The update is larger than expected."; break; }
                    if (file.empty()) body->append(buf.data(), got);
                    else out.write(buf.data(), got);
                }
                if (!file.empty()) { out.close(); ok = ok && static_cast<bool>(out); }
                if (!ok && error.empty()) error = "The download was interrupted.";
            } else {
                error = status == 404 ? "No WSMac release was found." : "GitHub answered with HTTP " + std::to_string(status) + ".";
            }
        } else {
            error = "WSMac couldn't reach GitHub. Check the internet connection.";
        }
    } else {
        error = "WSMac couldn't reach GitHub.";
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

int run_capture(const std::wstring& cmdline, std::string& out, DWORD timeout_ms) {
    // Not inheritable: the child gets only its output pipe, through its handle list (review item 9).
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, nullptr, 0)) return -1;
    STARTUPINFOA si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    const int len = WideCharToMultiByte(CP_ACP, 0, cmdline.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string cl(static_cast<size_t>(len > 0 ? len : 1), '\0');
    if (len > 0) WideCharToMultiByte(CP_ACP, 0, cmdline.c_str(), -1, cl.data(), len, nullptr, nullptr);
    if (!create_owned_process_inheriting_a(cl.data(), CREATE_NO_WINDOW, nullptr, si, {wr}, &pi)) {
        CloseHandle(rd); CloseHandle(wr); return -1;
    }
    CloseHandle(wr);
    const auto deadline = GetTickCount64() + timeout_ms;
    char buf[4096]; DWORD n = 0, avail = 0;
    for (;;) {
        while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail && ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n)
            if (out.size() < (1 << 20)) out.append(buf, n);
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
        if (GetTickCount64() > deadline) { TerminateProcess(pi.hProcess, 1); break; }
    }
    while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail && ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(rd); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

// A process that outlives wsmd: no handle inheritance, outside wsmd's job, no console window.
bool launch_detached(const std::wstring& cmdline) {
    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmdline;
    BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE,
                             CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi);
    if (!ok) ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                                 nullptr, nullptr, &si, &pi);
    if (!ok) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}

std::wstring system_cmd() {
    wchar_t dir[MAX_PATH] = {};
    GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir) + L"\\cmd.exe";
}

} // namespace

int compare_versions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v) {
        std::vector<long> out;
        long cur = -1;
        for (char c : v) {
            if (c >= '0' && c <= '9') cur = (cur < 0 ? 0 : cur) * 10 + (c - '0');
            else if (c == '.' || c == '-' || c == '+') { if (cur >= 0) out.push_back(cur); cur = -1; if (c != '.') break; }
        }
        if (cur >= 0) out.push_back(cur);
        return out;
    };
    auto x = parts(a), y = parts(b);
    for (size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
        const long p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q) return p < q ? -1 : 1;
    }
    return 0;
}

Updater::Updater(std::string wsm_root) : root_(std::move(wsm_root)) {
    st_.current = kWsmVersion;
    std::error_code ec;
    st_.automatic = fs::exists(root_ + "\\runtime\\config\\auto-update", ec);
    std::ifstream last(root_ + "\\runtime\\config\\update-checked");
    last >> st_.checked_at;
}

Updater::~Updater() {
    if (worker_.joinable()) worker_.join();
    if (installer_lock_) CloseHandle(static_cast<HANDLE>(installer_lock_));
}

UpdateState Updater::state() const {
    std::lock_guard<std::mutex> l(mu_);
    return st_;
}

std::string Updater::state_json() const {
    const UpdateState s = state();
    std::ostringstream o;
    o << "{\"current\":\"" << jesc(s.current) << "\",\"latest\":\"" << jesc(s.latest) << "\",\"available\":"
      << (s.available ? "true" : "false") << ",\"checking\":" << (s.checking ? "true" : "false")
      << ",\"installing\":" << (s.installing ? "true" : "false") << ",\"automatic\":" << (s.automatic ? "true" : "false")
      << ",\"winget\":" << (s.winget ? "true" : "false") << ",\"checked_at\":" << s.checked_at
      << ",\"error\":\"" << jesc(s.error) << "\"}";
    return o.str();
}

void Updater::set_automatic(bool on) {
    std::error_code ec;
    const std::string marker = root_ + "\\runtime\\config\\auto-update";
    if (on) { fs::create_directories(root_ + "\\runtime\\config", ec); std::ofstream(marker) << "on\n"; }
    else fs::remove(marker, ec);
    std::lock_guard<std::mutex> l(mu_);
    st_.automatic = on;
}

bool Updater::detect_winget() const {
    std::string out;
    const int rc = run_capture(L"winget list --id " + widen(kWingetId) + L" -e --accept-source-agreements --disable-interactivity", out, 60000);
    return rc == 0 && out.find(kWingetId) != std::string::npos;
}

void Updater::check_async() {
    if (!wsm::product::kUpdaterEnabled) { std::lock_guard<std::mutex> l(mu_); st_.checking = false; st_.error = kUpdatesDisabled; return; }
    if (busy_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    { std::lock_guard<std::mutex> l(mu_); st_.checking = true; st_.error.clear(); }
    worker_ = std::thread([this] { check_now(); busy_ = false; });
}

void Updater::check_now() {
    std::string body, error;
    const bool got = https_get(std::wstring(L"https://") + kHost + kLatestPath, &body, L"", 4u << 20, error);
    UpdateState next;
    {
        std::lock_guard<std::mutex> l(mu_);
        next = st_;
    }
    next.checking = false;
    next.checked_at = unix_now();
    std::ofstream(root_ + "\\runtime\\config\\update-checked") << next.checked_at << "\n";
    if (!got) {
        next.error = error;
    } else {
        next.installer_url.clear(); next.installer_size = 0; next.installer_sha256.clear();
        next.available = false;
        if (const auto release = parse_release(body, error); release && !release->installer_url.empty() && !update_can_install(*release)) {
            next.latest = release->version;
            next.error = "The update has no published checksum, so it can't be installed automatically.";
        } else if (release) {
            next.latest = release->version;
            next.installer_url = release->installer_url;
            next.installer_size = release->installer_size;
            next.installer_sha256 = release->installer_sha256;
            next.error.clear();
            next.available = compare_versions(release->version, next.current) > 0 && !release->installer_url.empty();
            if (next.available) next.winget = detect_winget();
        } else {
            next.error = error;
        }
    }
    std::lock_guard<std::mutex> l(mu_);
    st_ = next;
}

bool valid_release_tag(std::string_view tag) {
    size_t i = tag.size() > 0 && tag[0] == 'v' ? 1 : 0;
    for (int group = 0; group < 3; ++group) {
        if (group > 0) {
            if (i >= tag.size() || tag[i] != '.') return false;
            ++i;
        }
        const size_t start = i;
        while (i < tag.size() && std::isdigit(static_cast<unsigned char>(tag[i]))) ++i;
        if (i == start || i - start > 6) return false;
    }
    return i == tag.size();
}

std::optional<ReleaseInfo> parse_release(std::string_view feed, std::string& error) {
    using nlohmann::json;
    const json j = json::parse(feed, nullptr, false);
    if (j.is_discarded() || !j.is_object()) { error = "The update feed couldn't be read."; return std::nullopt; }
    const auto tag = j.find("tag_name");
    if (tag == j.end() || !tag->is_string() || !valid_release_tag(tag->get<std::string>())) {
        error = "The update feed returned an invalid version.";
        return std::nullopt;
    }
    ReleaseInfo r;
    r.version = tag->get<std::string>();
    if (r.version[0] == 'v') r.version.erase(0, 1);
    // The Windows installer of exactly this version, downloaded from github.com only.
    const std::string wanted = "WSMac-Setup-" + r.version + ".exe";
    const auto assets = j.find("assets");
    if (assets == j.end() || !assets->is_array()) return r;
    const auto text = [](const json& a, const char* key) {
        const auto v = a.find(key);
        return v != a.end() && v->is_string() ? v->get<std::string>() : std::string();
    };
    for (const auto& a : *assets) {
        if (!a.is_object() || text(a, "name") != wanted) continue;
        const std::string url = text(a, "browser_download_url");
        if (url.rfind(wsm::product::kReleaseDownloadPrefix, 0) != 0) continue;   // WSMac's own release assets only
        r.installer_url = url;
        if (const auto size = a.find("size"); size != a.end() && size->is_number_unsigned()) r.installer_size = size->get<uint64_t>();
        const std::string digest = text(a, "digest");
        if (digest.size() == 7 + 64 && digest.rfind("sha256:", 0) == 0 &&
            digest.find_first_not_of("0123456789abcdefABCDEF", 7) == std::string::npos) {
            r.installer_sha256 = digest.substr(7);
            for (char& c : r.installer_sha256) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        break;
    }
    return r;
}

bool update_can_install(const ReleaseInfo& release) {
    return release.installer_url.rfind(wsm::product::kReleaseDownloadPrefix, 0) == 0 && release.installer_sha256.size() == 64;
}

fs::path make_private_update_dir(std::string& error) {
    unsigned char random[16] = {};
    if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        error = "WSMac couldn't create a folder for the update.";
        return {};
    }
    wchar_t name[40] = {};
    for (int i = 0; i < 16; ++i) swprintf(name + i * 2, 3, L"%02x", random[i]);
    wchar_t tmp[MAX_PATH + 1] = {};
    const DWORD n = GetTempPathW(MAX_PATH + 1, tmp);
    const fs::path dir = fs::path(std::wstring(tmp, n)) / (std::wstring(L"WSMac-Update-") + name);
    // A new folder (never an existing one someone prepared), then this account only.
    if (!n || !CreateDirectoryW(dir.c_str(), nullptr) || !restrict_to_current_account(dir, true)) {
        std::error_code ec;
        fs::remove(dir, ec);
        error = "WSMac couldn't create a private folder for the update.";
        return {};
    }
    return dir;
}

bool sha256_handle(void* file, std::string& hex) {
    HANDLE h = static_cast<HANDLE>(file);
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    bool ok = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::vector<unsigned char> buf(1 << 20);
    for (DWORD got = 0; ok;) {
        if (!ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) { ok = false; break; }
        if (got == 0) break;
        ok = BCryptHashData(hash, buf.data(), got, 0) == 0;
    }
    unsigned char digest[32] = {};
    ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return false;
    char text[65] = {};
    for (int i = 0; i < 32; ++i) snprintf(text + i * 2, 3, "%02x", digest[i]);
    hex = text;
    return true;
}

bool verify_installer_signature(void* file, const std::wstring& publisher, std::wstring* signer, std::string& error) {
    HANDLE h = static_cast<HANDLE>(file);
    std::wstring path(32768, L'\0');
    path.resize(GetFinalPathNameByHandleW(h, path.data(), static_cast<DWORD>(path.size()), 0));
    WINTRUST_FILE_INFO info{};
    info.cbStruct = sizeof(info);
    info.pcwszFilePath = path.c_str();
    info.hFile = h;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &info;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;   // never goes to the network
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG rc = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    std::wstring name;
    if (rc == ERROR_SUCCESS) {
        CRYPT_PROVIDER_DATA* provider = WTHelperProvDataFromStateData(data.hWVTStateData);
        CRYPT_PROVIDER_SGNR* sgnr = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
        if (sgnr && sgnr->csCertChain > 0 && sgnr->pasCertChain && sgnr->pasCertChain[0].pCert) {
            wchar_t text[512] = {};
            CertGetNameStringW(sgnr->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, text, 512);
            name = text;
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    if (signer) *signer = name;
    if (publisher.empty()) { error = "WSMac's update publisher is not set in this build, so no update can be installed."; return false; }
    if (rc != ERROR_SUCCESS || name.empty()) { error = "The downloaded update isn't validly signed."; return false; }
    if (name != publisher) { error = "The downloaded update isn't signed by WSMac's publisher."; return false; }
    return true;
}

void Updater::tick(bool runtime_stopped) {
    UpdateState s = state();
    if (s.checking || s.installing) return;
    if (unix_now() - s.checked_at > 24 * 3600) { check_async(); return; }
    if (s.available && s.automatic && runtime_stopped) {
        std::string error;
        install(error);
    }
}

bool Updater::install(std::string& error) {
    if (!wsm::product::kUpdaterEnabled) { error = kUpdatesDisabled; return false; }
    UpdateState s;
    {
        // Check and claim together: two requests never both install.
        std::lock_guard<std::mutex> l(mu_);
        if (!st_.available) { error = "WSMac is up to date."; return false; }
        if (st_.installing) { error = "The update is already being installed."; return false; }
        st_.installing = true;
        st_.error.clear();
        s = st_;
    }
    std::wstring exe(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (n < exe.size()) { exe.resize(n); break; }
        exe.resize(exe.size() * 2);
    }
    const fs::path bin = fs::path(exe).parent_path();
    const std::wstring manager = (bin / wsm::product::kManagerExe).wstring();
    std::wstring cmd;
    if (s.winget) {
        cmd = L"\"" + system_cmd() + L"\" /c winget upgrade --id " + widen(kWingetId) +
              L" -e --silent --accept-package-agreements --accept-source-agreements --disable-interactivity"
              L" --override \"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1\" & start \"\" \"" + manager + L"\"";
    } else {
        std::string dl_error;
        std::error_code ec;
        ReleaseInfo release{s.latest, s.installer_url, s.installer_sha256, s.installer_size};
        const fs::path dir = update_can_install(release) ? make_private_update_dir(dl_error) : fs::path();
        if (dir.empty() && dl_error.empty()) dl_error = "The update has no published checksum or comes from an unexpected address.";
        const fs::path setup = dir.empty() ? fs::path() : dir / (L"WSMac-Setup-" + widen(s.latest) + L".exe");
        bool ok = !dir.empty() && https_get(widen(s.installer_url), nullptr, setup.wstring(), 1ull << 31, dl_error);
        // From here on the file is used only through this handle, which nobody may write or
        // replace while it is open: hashed, signature-checked and launched as the same file.
        HANDLE file = ok ? CreateFileW(setup.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) : INVALID_HANDLE_VALUE;
        if (ok && file == INVALID_HANDLE_VALUE) { ok = false; dl_error = "The downloaded update couldn't be opened."; }
        LARGE_INTEGER size{};
        if (ok && s.installer_size && (!GetFileSizeEx(file, &size) || static_cast<uint64_t>(size.QuadPart) != s.installer_size)) {
            ok = false; dl_error = "The downloaded update is incomplete.";
        }
        std::string hex;
        if (ok && (!sha256_handle(file, hex) || hex != s.installer_sha256)) { ok = false; dl_error = "The downloaded update didn't match its published checksum."; }
        if (ok && !verify_installer_signature(file, wsm::product::kUpdatePublisher, nullptr, dl_error)) ok = false;
        if (ok) {
            if (installer_lock_) CloseHandle(static_cast<HANDLE>(installer_lock_));
            installer_lock_ = file;
        } else if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
        if (!ok) {
            if (!dir.empty()) fs::remove_all(dir, ec);
            std::lock_guard<std::mutex> l(mu_);
            st_.installing = false; st_.error = dl_error; error = dl_error;
            return false;
        }
        const fs::path app = bin.parent_path();
        cmd = L"\"" + system_cmd() + L"\" /c \"\"" + setup.wstring() + L"\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1 /DIR=\"" +
              app.wstring() + L"\" & start \"\" \"" + manager + L"\"\"";
    }
    if (!launch_detached(cmd)) {
        std::lock_guard<std::mutex> l(mu_);
        st_.installing = false; st_.error = "The update couldn't be started."; error = st_.error;
        return false;
    }
    return true;
}

} // namespace wsm::runtime
