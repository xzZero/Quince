// desktop_probe_command() run by bash with stub macOS commands: the login window counts as a
// logout (LOGIN, which restarts macOS) only when the runtime user had a console session since this
// boot. A slow first automatic login is still BOOTING (the 120 s restart fired there, bug found
// 2026-12-09 on sonoma-t).
#include "wsm/runtime_desktop.hpp"

#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace {

std::string g_bash;

// Runs the probe with `console` as the /dev/console owner and `last` as last(1)'s output.
std::string probe(const std::string& console, const std::string& last) {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("wsmac-probe-" + std::to_string(::getpid()) + ".sh");
    std::ofstream(file, std::ios::binary)
        << "stat() { echo '" << console << "'; }\n"
        << "pgrep() { case \"$*\" in *loginwindow*) echo 99 ;; *) return 1 ;; esac; }\n"
        << "ps() { echo ' 02:30'; }\n"
        << "launchctl() { :; }\n"
        << "last() { printf '%s\\n' '" << last << "'; }\n"
        << wsm::runtime::desktop_probe_command() << "\n";
    // Both paths come from the test itself (no quote in them); popen runs /bin/sh -c.
    const std::string cmd = "'" + g_bash + "' '" + file.string() + "'";
    std::string out;
    if (FILE* p = ::popen(cmd.c_str(), "r")) {
        char buf[256];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, p)) > 0;) out.append(buf, n);
        ::pclose(p);
    }
    std::error_code ec;
    fs::remove(file, ec);
    return out;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_desktop_probe_tests <bash>\n"; return 2; }
    g_bash = argv[1];
    const std::string boot = "reboot time                                Wed Dec  9 09:57";
    // Automatic login still pending: no session of the runtime user since the boot.
    CHECK(probe("root", "shutdown time                              Wed Dec  9 09:55\n" + std::string(boot)) == "BOOTING\n");
    CHECK(probe("root", boot + "\nwsm        console                         Wed Dec  9 09:32 - shutdown  (00:23)") == "BOOTING\n");
    // A logout: the session of this boot ended.
    CHECK(probe("root", "wsm        console                         Wed Dec  9 10:05 - 10:30  (00:25)\n" + boot) == "LOGIN  02:30\n");
    CHECK(probe("wsm", boot) == "BOOTING\n");   // signed in, Dock and Finder not up (the stubs)
    std::cout << "wsmac_desktop_probe_tests: ok\n";
    return 0;
}
