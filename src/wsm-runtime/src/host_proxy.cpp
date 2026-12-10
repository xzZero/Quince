#include "wsm/host_proxy.hpp"

#include <windows.h>
#include <winhttp.h>

namespace wsm::runtime {
namespace {

std::string utf8(const wchar_t* w) {
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

void free_wide(LPWSTR p) { if (p) GlobalFree(p); }

} // namespace

HostProxy read_host_proxy() {
    // shortcut: "Automatically detect settings" (WPAD, fAutoDetect) is not followed; only a set
    // proxy or a set script URL is. Revisit if users report WPAD-only networks.
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        HostProxy hp = parse_host_proxy(utf8(ie.lpszProxy), utf8(ie.lpszProxyBypass), utf8(ie.lpszAutoConfigUrl));
        free_wide(ie.lpszProxy);
        free_wide(ie.lpszProxyBypass);
        free_wide(ie.lpszAutoConfigUrl);
        if (!hp.empty()) return hp;
    }
    WINHTTP_PROXY_INFO info{};
    if (WinHttpGetDefaultProxyConfiguration(&info)) {
        HostProxy hp;
        if (info.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY)
            hp = parse_host_proxy(utf8(info.lpszProxy), utf8(info.lpszProxyBypass), "");
        free_wide(info.lpszProxy);
        free_wide(info.lpszProxyBypass);
        return hp;
    }
    return {};
}

} // namespace wsm::runtime
