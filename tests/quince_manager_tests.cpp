// P3 M1: quince-manager's display-free logic (quince-manager-logic): the quince:// proxy checks,
// navigation, the page bridge, the L-326 quit marker and the quit wait. No GTK, no compositor.
#include "manager_logic.hpp"
#include "wsm/single_instance.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace {
std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}
}

int main() {
    using namespace wsm::manager;
    namespace fs = std::filesystem;

    // quince://app/<rest> -> /<rest>
    CHECK(api_path_for("quince://app/") == "/");
    CHECK(api_path_for("quince://app/api/apps?x=1") == "/api/apps?x=1");
    CHECK(api_path_for("quince://app/#settings") == "/");
    CHECK(!api_path_for("quince://evil/x"));
    CHECK(!api_path_for("quince://app//evil.example/x"));
    CHECK(!api_path_for("quince://app/api/x%0d%0aHost:%20evil"));
    CHECK(!api_path_for("quince://app/api/x%0D%0AHost: evil"));
    CHECK(!api_path_for("quince://app/api/x\r\nHost: evil"));
    CHECK(!api_path_for(std::string_view("quince://app/a\0b", 16)));
    CHECK(!api_path_for("quince://app"));
    CHECK(!api_path_for("http://127.0.0.1:17520/"));

    // proxy_request_error
    CHECK(proxy_request_error({"PUT", "/api/x"}) == "405");
    CHECK(proxy_request_error({"GET", "//evil.example/x"}) == "400");
    CHECK(proxy_request_error({"GET", "api/apps"}) == "400");
    CHECK(proxy_request_error({"GET", "/" + std::string(2048, 'a')}) == "400");
    CHECK(proxy_request_error({"POST", "/api/apps/install", "application/json", (16u << 20) + 1}) == "413");
    CHECK(proxy_request_error({"POST", "/api/apps/install", "application/json", 16u << 20}) == "");
    CHECK(proxy_request_error({"POST", "/api/apps/install", "text/plain"}) == "415");
    CHECK(proxy_request_error({"POST", "/api/apps/install", "application/json; charset=utf-8"}) == "");
    CHECK(proxy_request_error({"GET", "/api/apps"}) == "");
    CHECK(proxy_request_error({"GET", "/"}) == "");
    CHECK(proxy_request_error({"GET", "/setup"}) == "");
    CHECK(proxy_request_error({"GET", "/ui/app.js"}) == "");
    // Only quinced's page and API routes; quit goes through the bridge so the Manager waits (L-326).
    CHECK(proxy_request_error({"GET", "/etc/passwd"}) == "404");
    CHECK(proxy_request_error({"POST", "/api/quit", "application/json"}) == "404");
    CHECK(proxy_request_error({"GET", "/ui/../api/x"}) == "400");

    // navigation
    CHECK(navigation("quince://app/#settings", false) == Nav::Load);
    CHECK(navigation("https://github.com", true) == Nav::External);
    CHECK(navigation("http://example.com", true) == Nav::External);
    CHECK(navigation("https://x", false) == Nav::Deny);
    CHECK(navigation("file:///etc/passwd", true) == Nav::Deny);
    CHECK(navigation("quince://evil/", true) == Nav::Deny);

    // bridge
    auto b = parse_bridge("runtime-password:set:a:b");
    CHECK(b.kind == BridgeMsg::PasswordSet && b.arg == "a:b");
    CHECK(parse_bridge("runtime-password:get").kind == BridgeMsg::PasswordGet);
    CHECK(parse_bridge("runtime-password:capabilities").kind == BridgeMsg::Capabilities);
    b = parse_bridge("theme:dark");
    CHECK(b.kind == BridgeMsg::Theme && b.arg == "dark");
    CHECK(parse_bridge("theme:system").kind == BridgeMsg::Theme);
    CHECK(parse_bridge("theme:purple").kind == BridgeMsg::Ignore);
    CHECK(parse_bridge("x").kind == BridgeMsg::Ignore);
    CHECK(parse_bridge("quit").kind == BridgeMsg::Quit);
    CHECK(parse_bridge("quit ").kind == BridgeMsg::Ignore);

    // quit marker
    const char* t = std::getenv("TMPDIR");
    CHECK(t && fs::path(t).is_absolute());
    const fs::path d = fs::path(t) / ("qm-" + std::to_string(::getpid()));
    fs::remove_all(d);
    fs::create_directories(d);
    fs::permissions(d, fs::perms::owner_all, fs::perm_options::replace);
    const auto exe_of = [](const std::string& exe) { return [exe](pid_t p) { return p == 4242 ? exe : std::string(); }; };
    CHECK(!quinced_quitting(d, exe_of("/opt/q/bin/quinced")));   // no marker
    CHECK(quit_marker_path(d) == d / "quinced.quitting");
    CHECK(write_quit_marker(d, 4242));
    CHECK(slurp(quit_marker_path(d)) == "4242");
    struct stat st{};
    CHECK(::stat(quit_marker_path(d).c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(quinced_quitting(d, exe_of("/opt/q/bin/quinced")));
    CHECK(quinced_quitting(d, exe_of("/opt/q/bin/quinced (deleted)")));
    CHECK(!quinced_quitting(d, exe_of("/usr/bin/bash")));
    CHECK(!quinced_quitting(d, exe_of("/usr/bin/quinced-helper")));
    CHECK(!quinced_quitting(d, exe_of("")));                      // dead pid
    CHECK(!quinced_quitting("", exe_of("/opt/q/bin/quinced")));
    CHECK(!write_quit_marker("", 4242));
    fs::remove(quit_marker_path(d));
    CHECK(!quinced_quitting(d, exe_of("/opt/q/bin/quinced")));
    { std::ofstream(quit_marker_path(d)) << "42x"; }
    CHECK(!quinced_quitting(d, [](pid_t) { return std::string("/opt/q/bin/quinced"); }));   // not a pid
    fs::remove(quit_marker_path(d));
    // A symlink planted at the marker path: refused, its target unchanged.
    const fs::path target = d / "target";
    { std::ofstream(target) << "keep"; }
    fs::create_symlink(target, quit_marker_path(d));
    CHECK(!write_quit_marker(d, 4242));
    CHECK(slurp(target) == "keep");
    CHECK(fs::is_symlink(quit_marker_path(d)));
    fs::remove_all(d);

    // the Manager's wait after its own quit
    CHECK(quit_next(false, false, 1000, 240000) == QuitNext::Wait);
    CHECK(quit_next(true, false, 5000, 240000) == QuitNext::Exit);
    CHECK(quit_next(true, true, 5000, 240000) == QuitNext::Restart);
    CHECK(quit_next(false, true, 240000, 240000) == QuitNext::GiveUp);
    CHECK(quit_next(true, true, 240000, 240000) == QuitNext::Restart);

    // A start while quinced quits waits (beta.1's vectors stay in wsmac_lifecycle_tests).
    CHECK(wsm::core::manager_start_action(true, true, 1000, 90000) == wsm::core::ManagerStart::Wait);

    // A drop hands the page one validated path; the host never posts the install itself.
    CHECK(drop_path_ok("/home/u/Apps/Foo.dmg") && drop_path_ok("/a b/ü.pkg"));
    CHECK(!drop_path_ok("") && !drop_path_ok("rel/x.dmg") && !drop_path_ok("/a\nb") && !drop_path_ok(std::string("/a\0b", 4)) && !drop_path_ok("/a\x7f"));
    CHECK(!drop_path_ok("/" + std::string(4096, 'x')));

    std::cout << "quince_manager_tests: ok\n";
    return 0;
}
