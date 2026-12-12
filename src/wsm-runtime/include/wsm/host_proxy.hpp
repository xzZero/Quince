#pragma once
// The Windows host's proxy for the guest (P4 E2's design, pulled into the settings work). Pure
// parsing of WinINet/WinHTTP's proxy strings, a loopback proxy rewritten to 10.0.2.2 (the host as
// QEMU's user network shows it to the guest), and the environment for wsmac sessions. Header-only
// except read_host_proxy, so .wsmacconfig validation can use the parser without linking WinHTTP.
#include <algorithm>
#include <cctype>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace wsm::runtime {

struct HostProxy {
    std::string http;                  // "host:port" for http:// URLs; "" = none
    std::string https;                 // "host:port" for https:// URLs; "" = none
    std::vector<std::string> bypass;   // host patterns, without <local>
    std::string pac_url;               // automatic configuration script; "" = none
    std::vector<std::string> warnings; // entries that were dropped, and why
    bool empty() const { return http.empty() && https.empty() && pac_url.empty(); }
};

namespace host_proxy_detail {

inline std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::vector<std::string> split_any(const std::string& s, const char* seps) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        const size_t j = s.find_first_of(seps, i);
        const std::string item = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!item.empty()) out.push_back(item);
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return out;
}

inline bool is_loopback(const std::string& host) {
    const std::string h = lower(host);
    return h == "127.0.0.1" || h == "localhost" || h == "[::1]";
}

// "host:port" with a DNS name, IPv4 or bracketed IPv6 host and a port 1-65535; loopback hosts
// become 10.0.2.2. Empty when it is not one.
inline std::string normalize_host_port(std::string hp) {
    if (const auto scheme = hp.find("://"); scheme != std::string::npos) hp = hp.substr(scheme + 3);
    while (!hp.empty() && hp.back() == '/') hp.pop_back();
    const auto colon = hp.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == hp.size() || hp.size() - colon - 1 > 5) return {};
    const std::string host = hp.substr(0, colon), port = hp.substr(colon + 1);
    if (!std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) return {};
    const long p = std::stol(port);
    if (p < 1 || p > 65535) return {};
    const bool v6 = host.size() > 2 && host.front() == '[' && host.back() == ']' &&
                    std::all_of(host.begin() + 1, host.end() - 1, [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) || c == ':'; });
    const bool name = std::all_of(host.begin(), host.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-'; });
    if (!v6 && !name) return {};
    return (is_loopback(host) ? std::string("10.0.2.2") : host) + ":" + std::to_string(p);
}

// http(s)://host[:port]/path with no space, quote or control character; a loopback host becomes
// 10.0.2.2. Empty when it is not one.
inline std::string normalize_pac(const std::string& url) {
    const std::string l = lower(url);
    const size_t start = l.rfind("http://", 0) == 0 ? 7 : l.rfind("https://", 0) == 0 ? 8 : 0;
    if (!start) return {};
    if (std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= 32 || c == 127 || c == '"' || c == '\'' || c == '\\' || c == '`'; }))
        return {};
    const size_t end = std::min(url.find('/', start), url.size());
    std::string authority = url.substr(start, end - start);
    const auto colon = authority.rfind(':');
    const bool has_port = colon != std::string::npos && authority.find(']', colon) == std::string::npos;
    const std::string host = has_port ? authority.substr(0, colon) : authority;
    if (host.empty()) return {};
    if (is_loopback(host)) authority = "10.0.2.2" + (has_port ? authority.substr(colon) : std::string());
    return url.substr(0, start) + authority + url.substr(end);
}

inline bool is_bypass_item(const std::string& s) {
    return !s.empty() && s.size() <= 253 && std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '*' || c == '-' || c == '_' || c == ':' ||
               c == '[' || c == ']' || c == '/';
    });
}

} // namespace host_proxy_detail

// proxy: WinINet's form, "host:port" (every scheme) or "http=a:1;https=b:2" (other schemes are
// ignored), separated by ';' or white space. bypass: ';', ',' or white space separated; <local>
// is dropped. pac: the automatic configuration URL.
inline HostProxy parse_host_proxy(const std::string& proxy, const std::string& bypass, const std::string& pac) {
    using namespace host_proxy_detail;
    HostProxy hp;
    for (const auto& entry : split_any(proxy, "; \t\r\n")) {
        const auto eq = entry.find('=');
        const std::string scheme = eq == std::string::npos ? std::string() : lower(entry.substr(0, eq));
        const std::string value = normalize_host_port(eq == std::string::npos ? entry : entry.substr(eq + 1));
        if (value.empty()) { hp.warnings.push_back("'" + entry + "' is not host:port; ignored"); continue; }
        if (scheme.empty()) { hp.http = hp.https = value; }
        else if (scheme == "http") hp.http = value;
        else if (scheme == "https") hp.https = value;
        // ftp=, socks=: no guest use
    }
    for (const auto& item : split_any(bypass, ";, \t\r\n")) {
        if (lower(item) == "<local>") continue;
        if (!is_bypass_item(item)) { hp.warnings.push_back("'" + item + "' is not a host pattern; ignored"); continue; }
        if (std::find(hp.bypass.begin(), hp.bypass.end(), item) == hp.bypass.end()) hp.bypass.push_back(item);
    }
    if (!pac.empty()) {
        hp.pac_url = normalize_pac(pac);
        if (hp.pac_url.empty()) hp.warnings.push_back("'" + pac + "' is not an http(s) URL; ignored");
    }
    return hp;
}

// no_proxy for the guest: loopback and the host (10.0.2.2: share URLs and interop carry tokens,
// A2-7 M1) always, then the bypass list.
inline std::string no_proxy_list(const HostProxy& hp) {
    std::string out = "localhost,127.0.0.1,10.0.2.2";
    for (const auto& b : hp.bypass) out += "," + b;
    return out;
}

// The environment for a wsmac session; empty when there is no http or https proxy (a PAC file
// alone cannot be expressed in these variables).
inline std::vector<std::pair<std::string, std::string>> proxy_env(const HostProxy& hp) {
    std::vector<std::pair<std::string, std::string>> env;
    if (hp.http.empty() && hp.https.empty()) return env;
    if (!hp.http.empty()) { env.emplace_back("http_proxy", "http://" + hp.http); env.emplace_back("HTTP_PROXY", "http://" + hp.http); }
    if (!hp.https.empty()) { env.emplace_back("https_proxy", "http://" + hp.https); env.emplace_back("HTTPS_PROXY", "http://" + hp.https); }
    env.emplace_back("no_proxy", no_proxy_list(hp));
    env.emplace_back("NO_PROXY", no_proxy_list(hp));
    return env;
}

// [proxy] mode: "auto" follows the host (read_host), "manual" uses server and bypass from
// .wsmacconfig, anything else ("off") gives no proxy.
inline HostProxy effective_proxy(const std::string& mode, const std::string& server, const std::string& bypass,
                                 const std::function<HostProxy()>& read_host) {
    if (mode == "auto") return read_host ? read_host() : HostProxy{};
    if (mode == "manual") return parse_host_proxy(server, bypass, "");
    return {};
}

// The current user's WinINet settings as Windows stores them.
struct HostProxySettings {
    bool auto_detect = false;   // "Automatically detect settings" (WPAD)
    std::string proxy, bypass, pac;
};

// A set proxy or script wins. Only with neither set and auto_detect on is detect_pac (WPAD, which
// can take seconds on some networks) asked; the script URL it finds becomes pac_url (L-315).
// Windows itself tries WPAD first when several are set; WSMac skips the lookup then.
inline HostProxy choose_host_proxy(const HostProxySettings& s, const std::function<std::string()>& detect_pac) {
    HostProxy hp = parse_host_proxy(s.proxy, s.bypass, s.pac);
    if (!hp.empty() || !s.auto_detect || !detect_pac) return hp;
    const std::string wpad = detect_pac();
    return wpad.empty() ? hp : parse_host_proxy("", s.bypass, wpad);
}

// The host's proxy (L-101): quinced's *_proxy / *_PROXY and no_proxy environment first, then GNOME's
// org.gnome.system.proxy (gsettings). `run` is gsettings with these arguments and returns its stdout, "" on
// any failure (2 s each); the no-argument form runs /usr/bin/gsettings. mode 'auto' (a PAC script) is not
// evaluated (L-309): no proxy plus a warning. Never throws. URL credentials are dropped, never logged.
using GsettingsRunner = std::function<std::string(const std::vector<std::string>&)>;
HostProxy read_host_proxy(const GsettingsRunner& run);
HostProxy read_host_proxy();
// Replaces the no-argument form's runner for the whole process (tests: never the real dconf). Set it before
// any thread reads the proxy; empty restores /usr/bin/gsettings.
void set_default_gsettings_runner(GsettingsRunner run);

} // namespace wsm::runtime
