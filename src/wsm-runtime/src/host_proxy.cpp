#include "wsm/host_proxy.hpp"

#include <cstdlib>

namespace wsm::runtime {

// quinced's environment: https_proxy/HTTPS_PROXY, http_proxy/HTTP_PROXY (lower case wins, as curl
// does) and no_proxy/NO_PROXY. A URL value ("http://host:3128/") is accepted by parse_host_proxy.
// shortcut: GNOME's gsettings proxy is not read; [proxy] in quince.conf overrides. Upgrade if a
// user's proxy lives only in GNOME settings (L-101).
HostProxy read_host_proxy() {
    const auto env = [](const char* lower, const char* upper) {
        for (const char* name : {lower, upper})
            if (const char* v = std::getenv(name); v && *v) return std::string(v);
        return std::string();
    };
    const std::string https = env("https_proxy", "HTTPS_PROXY"), http = env("http_proxy", "HTTP_PROXY");
    std::string proxy;
    if (!http.empty()) proxy += "http=" + http;
    if (!https.empty()) proxy += (proxy.empty() ? "" : ";") + std::string("https=") + https;
    return parse_host_proxy(proxy, env("no_proxy", "NO_PROXY"), "");
}

} // namespace wsm::runtime
