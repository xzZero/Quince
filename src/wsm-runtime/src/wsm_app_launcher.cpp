// quince-launch: the target of every Mac app's .desktop Exec (WSMac's wsmaclaunch.exe on Linux).
// It makes sure quinced is running, asks it to open or install, and reports through
// org.freedesktop.Notifications (gdbus, run as an argv through trusted_binary, never a shell).
//
//   quince-launch <bundle-id> [path-or-file-URI ...]   open an installed Mac app (with files)
//   quince-launch --install <file>                     install a .dmg/.pkg/.zip/.app/...
//   quince-launch --background                         start quinced at sign-in (warms the runtime)
#include "wsm/app_launcher.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_token.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/interop.hpp"
#include "wsm/paths.hpp"
#include "wsm/uri_list.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace wsm::runtime {

namespace {
namespace fs = std::filesystem;

constexpr size_t kMaxFiles = 32;

std::string text_field(const nlohmann::json& j, const char* key) {
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

} // namespace

std::variant<LaunchArgs, std::string> parse_launch_args(int argc, char** argv) {
    std::vector<std::string> a;
    for (int i = 1; i < argc; ++i) a.emplace_back(argv[i]);
    const std::string usage = "This shortcut doesn't name an app. Remove it and add the app again in Quince.";
    if (a.empty()) return usage;
    LaunchArgs out;
    if (a[0] == "--background") {
        out.mode = LaunchArgs::Background;
        return out;
    }
    size_t at = 1;   // --install: index of the file
    if (a[0] == "--install") {
        out.mode = LaunchArgs::Install;
        if (a.size() > 1 && a[1] == "--") at = 2;
        if (a.size() != at + 1 || a[at].empty()) return "--install needs one file.";
        out.bundle = fs::absolute(a[at]).string();
        return out;
    }
    if (a[0] == "--") a.erase(a.begin());   // strict argv: -- ends the options
    if (a.empty() || !valid_desktop_bundle_id(a[0])) return usage;
    out.bundle = a[0];
    for (size_t i = 1; i < a.size(); ++i) {
        std::string path = a[i];
        if (path.rfind("file:", 0) == 0) {
            const auto got = parse_uri_list(path);
            if (got.size() != 1) return "Not a local file: " + path;
            path = got[0];
        } else if (path.find("://") != std::string::npos) {
            return "Not a local file: " + path;
        }
        if (path.empty() || path.find('\0') != std::string::npos) return "Not a local file.";
        out.files.push_back(fs::absolute(path).string());
        if (out.files.size() > kMaxFiles) return "At most 32 files can be opened at once.";
    }
    return out;
}

nlohmann::json launch_body(const LaunchArgs& a, const char* activation_token_env) {
    nlohmann::json j = {{"id", a.bundle}, {"files", a.files}};
    if (const char* t = activation_token_env ? std::getenv(activation_token_env) : nullptr; t && *t) j["activation_token"] = t;
    return j;
}

std::string gvariant_quote(std::string_view s) {
    std::string out = "'";
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        std::string piece;
        if (c < 0x20 || c == 0x7f) { ++i; continue; }
        if (c == '\'' || c == '\\') piece = std::string("\\") + static_cast<char>(c);
        else if (c < 0x80) piece = std::string(1, static_cast<char>(c));
        else {
            // shortcut: structure only (lead + continuation bytes), overlong forms are not rejected.
            len = c >= 0xf0 && c < 0xf8 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 && c < 0xe0 ? 2 : 0;
            bool good = len != 0 && i + len <= s.size() && c < 0xf8;
            for (size_t k = 1; good && k < len; ++k) good = (static_cast<unsigned char>(s[i + k]) & 0xc0) == 0x80;
            if (!good) { ++i; continue; }
            piece = std::string(s.substr(i, len));
        }
        if (out.size() + piece.size() + 1 > 1024) break;
        out += piece;
        i += len;
    }
    return out + "'";
}

std::vector<std::string> notify_argv(std::string_view summary, std::string_view body, uint32_t replaces_id) {
    return {"/usr/bin/gdbus", "call", "--session", "--dest", "org.freedesktop.Notifications", "--object-path",
            "/org/freedesktop/Notifications", "--method", "org.freedesktop.Notifications.Notify",
            "'Quince'", std::to_string(replaces_id), "'quince'", gvariant_quote(summary), gvariant_quote(body), "[]", "{}", "5000"};
}

namespace {

// gdbus, only when trusted_binary holds; its reply "(uint32 N,)" gives the notification id. 0: unknown.
uint32_t run_gdbus(const std::vector<std::string>& argv) {
    if (argv.empty() || !trusted_binary(argv[0], {})) return 0;
    int out = -1;
    SpawnOptions o;
    o.stdout_read = &out;
    o.die_with_parent = false;
    const pid_t pid = spawn_owned(argv, o);
    if (pid < 0) return 0;
    std::string text;
    char buf[256];
    for (ssize_t n; text.size() < 4096 && (n = ::read(out, buf, sizeof buf)) > 0;) text.append(buf, static_cast<size_t>(n));
    ::close(out);
    if (!wait_owned(pid, std::chrono::seconds(5))) kill_owned(pid, std::chrono::milliseconds(200));
    const size_t at = text.find("uint32 ");
    return at == std::string::npos ? 0 : static_cast<uint32_t>(std::strtoul(text.c_str() + at + 7, nullptr, 10));
}

std::string api_token() {
    const std::string root = wsm::core::resolve_wsm_root();
    const uint16_t port = wsm::core::api_port();
    for (int i = 0; i < 50; ++i) {
        // Under the AppImage each run has its own FUSE mount, so the unit's quinced is never our sibling
        // file: accept the quince user unit's main process as ensure_service does.
        if (auto token = wsm::core::read_api_token(root);
            token && (wsm::core::verify_api_listener(wsm::core::sibling_daemon_exe(), port) ||
                      wsm::api::listener_is_unit(wsm::core::tcp_listener_owners(port), wsm::api::unit_main_pid)))
            return *token;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return {};
}

// One notification that later calls replace.
struct Notifier {
    const LauncherDeps& d;
    uint32_t id = 0;
    void show(std::string_view summary, std::string_view body) {
        if (const uint32_t got = d.notify(notify_argv(summary, body, id))) id = got;
    }
};

std::string show_name(const std::string& file) {
    return fs::path(file).filename().string();
}

int install(const LaunchArgs& a, const LauncherDeps& d, const std::string& token, Notifier& n) {
    const fs::path file = a.bundle;
    struct stat st{};
    const bool app = file.extension() == ".app" || file.extension() == ".APP";
    if (!install_kind_of(file) || ::stat(file.c_str(), &st) != 0 || !(S_ISREG(st.st_mode) || (app && S_ISDIR(st.st_mode)))) {
        n.show("Can't install " + show_name(a.bundle), "Quince installs .dmg, .pkg, .zip, .tar, .xip and .app files.");
        return 2;
    }
    const auto r = wsm::api::request("POST", "/api/apps/install", token,
                                     nlohmann::json{{"path", a.bundle}, {"chosen_by_user", true}}.dump(), 60000, d.port);
    const auto j = nlohmann::json::parse(r.body, nullptr, false);
    if (r.status == 0 || !j.is_object()) { n.show("Quince didn't respond", "Quince's service didn't answer."); return 1; }
    if (!j.value("ok", false)) { n.show("Can't install " + show_name(a.bundle), text_field(j, "error")); return 1; }
    const std::string name = show_name(a.bundle);
    std::string last;
    for (int i = 0; i < d.install_polls; ++i) {
        std::this_thread::sleep_for(d.poll);
        const auto s = nlohmann::json::parse(wsm::api::request("GET", "/api/apps/install/status", token, {}, 10000, d.port).body, nullptr, false);
        if (!s.is_object()) continue;
        if (s.value("done", false)) {
            if (!s.value("ok", true)) { n.show("Can't install " + name, text_field(s, "error")); return 1; }
            n.show(name + " installed", "");
            return 0;
        }
        const std::string line = text_field(s, "stage") + " " + std::to_string(s.value("percent", 0)) + "%";
        if (line != last) { n.show("Installing " + name, line); last = line; }
    }
    n.show("Installing " + name, "Still working. Open Quince to follow it.");
    return 0;
}

} // namespace

int run_launcher(const LaunchArgs& a, const LauncherDeps& d) {
    Notifier n{d};
    // The activation token goes in the body, then leaves the environment (nothing else inherits it).
    const nlohmann::json body = a.mode == LaunchArgs::Open ? launch_body(a, "XDG_ACTIVATION_TOKEN") : nlohmann::json();
    ::unsetenv("XDG_ACTIVATION_TOKEN");
    if (const std::string why = d.ensure(d.exe_dir, d.port); !why.empty()) {
        if (a.mode != LaunchArgs::Background) n.show("Quince's service couldn't start", why);
        return 1;
    }
    if (a.mode == LaunchArgs::Background) return 0;
    const std::string token = d.token();
    if (token.empty()) { n.show("Quince's service didn't start", "Open Quince to see what's wrong."); return 1; }
    if (a.mode == LaunchArgs::Install) return install(a, d, token, n);

    // The launch job may boot macOS first (minutes); wait for it at most 15 minutes.
    const auto start = std::chrono::steady_clock::now();
    bool shown = false;
    const auto r = wsm::api::run_job("/api/apps/launch", body, token, 900000, d.port, [&](const nlohmann::json&) {
        if (!shown && std::chrono::steady_clock::now() - start >= d.slow) {
            shown = true;
            n.show("Starting macOS…", a.bundle + " opens when macOS is ready.");
        }
    });
    if (!r || !r->is_object()) { n.show("Quince didn't respond", "The macOS runtime didn't respond. Open Quince to see what's wrong."); return 1; }
    if (!r->value("ok", false)) {
        const std::string e = text_field(*r, "error");
        n.show("Couldn't open " + a.bundle, e.empty() ? "The app couldn't be opened." : e);
        return 1;
    }
    if (shown) n.show(a.bundle + " is open", "");
    return 0;
}

LauncherDeps default_launcher_deps() {
    LauncherDeps d;
    d.port = wsm::core::api_port();
    d.exe_dir = wsm::core::exe_dir();
    d.ensure = [](const fs::path& dir, uint16_t port) { return wsm::api::ensure_service(dir, port); };
    d.token = api_token;
    d.notify = run_gdbus;
    return d;
}

} // namespace wsm::runtime

#ifndef QUINCE_LAUNCH_NO_MAIN
int main(int argc, char** argv) {
    const auto parsed = wsm::runtime::parse_launch_args(argc, argv);
    const auto d = wsm::runtime::default_launcher_deps();
    if (const auto* why = std::get_if<std::string>(&parsed)) {
        std::cerr << "quince-launch: " << *why << "\n";
        wsm::runtime::Notifier{d}.show("Quince", *why);
        return 2;
    }
    return wsm::runtime::run_launcher(std::get<wsm::runtime::LaunchArgs>(parsed), d);
}
#endif
