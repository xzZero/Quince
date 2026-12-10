#pragma once
// Who is listening on the API port? A client checks it before sending the API token: a program
// that took 127.0.0.1:<port> before wsmacd would otherwise receive the token (review item 9).
#include "wsm/product.hpp"
#include "wsm/tcp_owner.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

#pragma comment(lib, "advapi32.lib")

namespace wsm::core {

// Same file on disk (volume serial and file index), whatever path spelling reached it.
inline bool same_executable_file(const std::filesystem::path& a, const std::filesystem::path& b) {
    HANDLE first = CreateFileW(a.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE second = CreateFileW(b.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    BY_HANDLE_FILE_INFORMATION x{}, y{};
    const bool same = first != INVALID_HANDLE_VALUE && second != INVALID_HANDLE_VALUE &&
        GetFileInformationByHandle(first, &x) && GetFileInformationByHandle(second, &y) &&
        x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
    if (first != INVALID_HANDLE_VALUE) CloseHandle(first);
    if (second != INVALID_HANDLE_VALUE) CloseHandle(second);
    return same;
}

inline bool process_runs_executable(DWORD pid, const std::filesystem::path& executable) {
    if (!pid) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t image[32768]{}; DWORD length = 32768, code = 0;
    const bool alive = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE && QueryFullProcessImageNameW(process, 0, image, &length);
    CloseHandle(process);
    return alive && same_executable_file(image, executable);
}

namespace detail {
// The user SID of a process token, as bytes; empty on failure.
inline std::vector<unsigned char> token_user(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buf(size);
    const bool ok = size && GetTokenInformation(token, TokenUser, buf.data(), size, &size);
    CloseHandle(token);
    if (!ok) return {};
    const PSID sid = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;
    const auto* bytes = static_cast<const unsigned char*>(sid);
    return std::vector<unsigned char>(bytes, bytes + GetLengthSid(sid));
}
} // namespace detail

// True when process pid runs the file daemon_exe under this process's user account.
inline bool process_is_api_server(DWORD pid, const std::filesystem::path& daemon_exe) {
    if (!process_runs_executable(pid, daemon_exe)) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    const auto theirs = detail::token_user(process);
    CloseHandle(process);
    const auto mine = detail::token_user(GetCurrentProcess());
    return !mine.empty() && theirs == mine;
}

// True when the process listening on 127.0.0.1:port runs the file daemon_exe under this
// process's user account.
inline bool verify_api_listener(const std::filesystem::path& daemon_exe, uint16_t port) {
    const auto pid = tcp_listener_owner(port);
    return pid && process_is_api_server(*pid, daemon_exe);
}

// wsmacd.exe next to the calling executable (WSMac installs its programs side by side).
inline std::filesystem::path sibling_daemon_exe() {
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    return std::filesystem::path(self).parent_path() / wsm::product::kDaemonExe;
}

// The program api::request sends the token to: this install's wsmacd. Tests point it at their
// own executable, which serves the API there.
inline std::filesystem::path& trusted_api_server() {
    static std::filesystem::path exe = sibling_daemon_exe();
    return exe;
}

} // namespace wsm::core
