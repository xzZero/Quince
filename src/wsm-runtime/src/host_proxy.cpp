#include "wsm/host_proxy.hpp"

#include "wsm/child_processes.hpp"

#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>

namespace wsm::runtime {

namespace {

// "http://user:pw@host:3128/" -> "host:3128": the scheme, credentials and path go, so a credential can
// never reach a warning or the UI.
std::string strip_userinfo(std::string v) {
    if (const auto s = v.find("://"); s != std::string::npos) v = v.substr(s + 3);
    if (const auto slash = v.find('/'); slash != std::string::npos) v.resize(slash);
    if (const auto at = v.rfind('@'); at != std::string::npos) v = v.substr(at + 1);
    return v;
}

// 'text' -> text; "" when not a single-quoted GVariant string.
std::string unquote(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.size() < 2 || s.front() != '\'' || s.back() != '\'') return {};
    s = s.substr(1, s.size() - 2);
    return s.find('\'') == std::string::npos ? s : std::string();
}

// ['a', '*.b'] -> a;*.b ; an item that is not a plain host pattern is dropped with a warning.
std::string list_items(const std::string& s, std::vector<std::string>& warnings) {
    int dropped = 0;
    std::string out;
    const auto open = s.find('['), close = s.rfind(']');
    if (open == std::string::npos || close == std::string::npos || close < open) return out;
    for (const auto& item : host_proxy_detail::split_any(s.substr(open + 1, close - open - 1), ",")) {
        const auto b = item.find_first_not_of(" \t");
        const std::string v = b == std::string::npos ? std::string() : unquote(item.substr(b));
        if (v.empty()) continue;
        if (!host_proxy_detail::is_bypass_item(v)) { ++dropped; continue; }   // a space or ";" would split it
        out += (out.empty() ? "" : ";") + v;
    }
    if (dropped) warnings.push_back(std::to_string(dropped) + " of GNOME's no-proxy entries are not host patterns; ignored");
    return out;
}

// The default runner: /usr/bin/gsettings, no shell, 2 s; stdout, or "" when it failed or timed out.
std::string run_gsettings_default(const std::vector<std::string>& args) {
    std::vector<std::string> argv = {"/usr/bin/gsettings"};
    argv.insert(argv.end(), args.begin(), args.end());
    int fd = -1;
    SpawnOptions o;
    o.stdout_read = &fd;
    const pid_t pid = spawn_owned(argv, o);
    if (pid < 0) return {};
    const auto rc = wait_owned(pid, std::chrono::seconds(2));   // the output is a few bytes: it fits the pipe
    if (!rc) kill_owned(pid, std::chrono::milliseconds(200));
    std::string out;
    char buf[4096];
    for (ssize_t n; out.size() < (64u << 10) && (n = ::read(fd, buf, sizeof buf)) != 0;) {   // capped: untrusted output
        if (n < 0) { if (errno == EINTR) continue; break; }
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return rc && *rc == 0 ? out : std::string();
}

} // namespace

HostProxy read_host_proxy(const GsettingsRunner& run) {
    const auto env = [](const char* lower, const char* upper) {
        for (const char* name : {lower, upper})
            if (const char* v = std::getenv(name); v && *v) return std::string(v);
        return std::string();
    };
    // lower case wins, as curl does; a URL value is reduced to host:port first.
    const std::string https = env("https_proxy", "HTTPS_PROXY"), http = env("http_proxy", "HTTP_PROXY");
    if (!http.empty() || !https.empty()) {
        // Each value is checked alone: "p:1 evil:2" or "a:1;b:2" must not become further entries. Never echoed (credentials).
        std::string proxy;
        std::vector<std::string> bad;
        for (const auto& [scheme, v] : {std::pair<const char*, std::string>{"http", http}, {"https", https}}) {
            if (v.empty()) continue;
            const std::string hp = strip_userinfo(v);
            if (host_proxy_detail::normalize_host_port(hp).empty()) { bad.push_back(std::string("The ") + scheme + "_proxy variable is not host:port; ignored"); continue; }
            proxy += (proxy.empty() ? "" : ";") + std::string(scheme) + "=" + hp;
        }
        HostProxy hp = parse_host_proxy(proxy, env("no_proxy", "NO_PROXY"), "");
        hp.warnings.insert(hp.warnings.begin(), bad.begin(), bad.end());
        return hp;
    }
    if (!run) return {};
    const auto get = [&](const char* schema, const char* key) {
        try { return run({"get", schema, key}); } catch (...) { return std::string(); }
    };
    const std::string mode = unquote(get("org.gnome.system.proxy", "mode"));
    if (mode == "auto") {
        HostProxy hp;
        hp.warnings.push_back("Your system uses an automatic proxy script, which Quince doesn't read. Set the proxy by hand in Settings > Network.");
        return hp;
    }
    if (mode != "manual") return {};
    std::string proxy;
    std::vector<std::string> warnings;
    for (const char* scheme : {"http", "https"}) {
        const std::string schema = std::string("org.gnome.system.proxy.") + scheme;
        const std::string host = unquote(get(schema.c_str(), "host"));
        std::string port = get(schema.c_str(), "port");
        while (!port.empty() && std::isspace(static_cast<unsigned char>(port.back()))) port.pop_back();
        if (host.empty()) continue;
        // Validated alone first: a host with a space or ";" must not split into further entries.
        const std::string hostport = strip_userinfo(host) + ":" + port;
        if (host_proxy_detail::normalize_host_port(hostport).empty()) { warnings.push_back("GNOME's " + std::string(scheme) + " proxy is not host:port; ignored"); continue; }
        proxy += (proxy.empty() ? "" : ";") + std::string(scheme) + "=" + hostport;
    }
    HostProxy hp = parse_host_proxy(proxy, list_items(get("org.gnome.system.proxy", "ignore-hosts"), warnings), "");
    hp.warnings.insert(hp.warnings.begin(), warnings.begin(), warnings.end());
    return hp;
}

static GsettingsRunner& default_runner() { static GsettingsRunner r; return r; }

void set_default_gsettings_runner(GsettingsRunner run) { default_runner() = std::move(run); }

HostProxy read_host_proxy() { return read_host_proxy(default_runner() ? default_runner() : GsettingsRunner(run_gsettings_default)); }

} // namespace wsm::runtime
