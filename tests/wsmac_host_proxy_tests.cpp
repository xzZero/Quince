// The host proxy for the guest (P4 E2's design): WinINet strings parsed, loopback rewritten to
// 10.0.2.2, the session environment, and the .wsmacconfig mode.
#include "wsm/host_proxy.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::parse_host_proxy;
using Env = std::vector<std::pair<std::string, std::string>>;

namespace {
std::string get(const Env& env, const std::string& name) {
    for (const auto& [k, v] : env) if (k == name) return v;
    return "<unset>";
}
} // namespace

int main() {
    // proxy_env_vectors
    const auto loop = parse_host_proxy("127.0.0.1:3128", "", "");
    CHECK(loop.http == "10.0.2.2:3128" && loop.https == "10.0.2.2:3128" && loop.warnings.empty());
    const auto env = wsm::runtime::proxy_env(loop);
    CHECK(get(env, "http_proxy") == "http://10.0.2.2:3128" && get(env, "HTTP_PROXY") == "http://10.0.2.2:3128");
    CHECK(get(env, "https_proxy") == "http://10.0.2.2:3128" && get(env, "HTTPS_PROXY") == "http://10.0.2.2:3128");
    // 10.0.2.2 always: the host as the guest sees it (WebDAV share URL with its token, A2-7 M1).
    CHECK(get(env, "no_proxy") == "localhost,127.0.0.1,10.0.2.2" && get(env, "NO_PROXY") == "localhost,127.0.0.1,10.0.2.2");

    const auto per_scheme = parse_host_proxy("http=localhost:8080;https=proxy.corp:443;ftp=f:21", "", "");
    CHECK(per_scheme.http == "10.0.2.2:8080" && per_scheme.https == "proxy.corp:443");
    CHECK(parse_host_proxy("[::1]:8888", "", "").http == "10.0.2.2:8888");
    CHECK(parse_host_proxy("LocalHost:1", "", "").http == "10.0.2.2:1");
    CHECK(parse_host_proxy("http://proxy.corp:3128/", "", "").http == "proxy.corp:3128");
    CHECK(parse_host_proxy("[fd00::1]:3128", "", "").https == "[fd00::1]:3128");

    const auto bypass = parse_host_proxy("p:1", "*.corp;<local>;*.corp, 10.*", "");
    CHECK(bypass.bypass == std::vector<std::string>({"*.corp", "10.*"}));
    CHECK(get(wsm::runtime::proxy_env(bypass), "no_proxy") == "localhost,127.0.0.1,10.0.2.2,*.corp,10.*");

    const auto pac = parse_host_proxy("", "", "http://127.0.0.1:9000/p.pac");
    CHECK(pac.pac_url == "http://10.0.2.2:9000/p.pac" && !pac.empty());
    CHECK(wsm::runtime::proxy_env(pac).empty());   // a PAC file cannot be an environment variable
    CHECK(parse_host_proxy("", "", "https://LOCALHOST/x.pac").pac_url == "https://10.0.2.2/x.pac");
    CHECK(parse_host_proxy("", "", "https://pac.corp/x.pac").pac_url == "https://pac.corp/x.pac");

    // Empty host settings: nothing at all.
    const auto none = parse_host_proxy("", "", "");
    CHECK(none.empty() && none.warnings.empty() && wsm::runtime::proxy_env(none).empty());

    // Bad entries are dropped with a warning; quotes or spaces never pass into a value.
    for (const char* bad : {"proxy.corp", "p:0", "p:70000", "p:x", "a'b:1", "a$(x):1", ":80"}) {
        const auto r = parse_host_proxy(bad, "", "");
        CHECK(r.http.empty() && r.https.empty() && !r.warnings.empty());
    }
    CHECK(!parse_host_proxy("", "a'b", "").warnings.empty() && parse_host_proxy("", "a'b", "").bypass.empty());
    CHECK(parse_host_proxy("", "", "file:///c/p.pac").pac_url.empty());
    CHECK(parse_host_proxy("", "", "http://a/b c").pac_url.empty());

    // The .wsmacconfig mode: auto follows the host, manual the file, off nothing.
    const auto host = [] { return parse_host_proxy("127.0.0.1:3128", "", ""); };
    CHECK(wsm::runtime::effective_proxy("auto", "m:1", "", host).http == "10.0.2.2:3128");
    CHECK(wsm::runtime::effective_proxy("manual", "m:1", "*.x", host).http == "m:1");
    CHECK(wsm::runtime::effective_proxy("manual", "m:1", "*.x", host).bypass == std::vector<std::string>({"*.x"}));
    CHECK(wsm::runtime::effective_proxy("off", "m:1", "", host).empty());
    CHECK(wsm::runtime::effective_proxy("auto", "", "", nullptr).empty());

    // L-315 WPAD: "Automatically detect settings" alone gives the detected script as the PAC URL.
    // A set proxy or script wins, and then the (possibly slow) detection never runs.
    using wsm::runtime::choose_host_proxy;
    int detects = 0;
    const auto wpad = [&] { ++detects; return std::string("http://wpad.corp/wpad.dat"); };
    const auto found = choose_host_proxy({true, "", "*.corp", ""}, wpad);
    CHECK(found.pac_url == "http://wpad.corp/wpad.dat" && found.bypass == std::vector<std::string>({"*.corp"}) && detects == 1);
    CHECK(choose_host_proxy({true, "p:8080", "", ""}, wpad).http == "p:8080" && detects == 1);
    CHECK(choose_host_proxy({true, "", "", "http://pac.corp/x.pac"}, wpad).pac_url == "http://pac.corp/x.pac" && detects == 1);
    CHECK(choose_host_proxy({false, "", "", ""}, wpad).empty() && detects == 1);
    CHECK(choose_host_proxy({true, "", "", ""}, [] { return std::string(); }).empty());   // no WPAD on this network
    CHECK(choose_host_proxy({true, "", "", ""}, [] { return std::string("http://127.0.0.1/w.dat"); }).pac_url ==
          "http://10.0.2.2/w.dat");

    // P1 G1: read_host_proxy reads quinced's environment; lower case wins, a loopback proxy is 10.0.2.2.
    for (const char* v : {"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "no_proxy", "NO_PROXY"}) unsetenv(v);
    CHECK(wsm::runtime::read_host_proxy().empty());
    setenv("HTTP_PROXY", "http://proxy.corp:8080/", 1);
    setenv("https_proxy", "http://127.0.0.1:3128", 1);
    setenv("HTTPS_PROXY", "http://ignored:1", 1);
    setenv("no_proxy", "localhost,.corp.example", 1);
    const auto env_proxy = wsm::runtime::read_host_proxy();
    CHECK(env_proxy.http == "proxy.corp:8080" && env_proxy.https == "10.0.2.2:3128");
    CHECK((env_proxy.bypass == std::vector<std::string>{"localhost", ".corp.example"}) && env_proxy.pac_url.empty());
    for (const char* v : {"HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "no_proxy"}) unsetenv(v);

    std::cout << "wsmac_host_proxy_tests passed\n";
    return 0;
}
