// Socket directory in a checked $XDG_RUNTIME_DIR/quince and VNC on a unix socket (TD-13, TD-20).
#include "wsm/runtime_sockets.hpp"

#include <sys/stat.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

static int mode_of(const std::string& p) { struct stat st{}; return ::stat(p.c_str(), &st) ? -1 : int(st.st_mode & 07777); }

static int run(const fs::path& tmp) {
    constexpr auto npos = std::string::npos;
    CHECK(unix_socket_path_fits(std::string(107, 'a')) && !unix_socket_path_fits(std::string(108, 'a')));
    std::string wide = "/";
    for (int i = 0; i < 53; ++i) wide += "\xC3\xAB";   // 54 characters, 107 UTF-8 bytes
    wide += "xx";                                       // 109 bytes
    CHECK(!unix_socket_path_fits(wide));                // bytes, not characters
    const auto rt0 = tmp / "rt0";   // test-owned: never chmod the caller's real runtime dir
    fs::create_directories(rt0);
    ::chmod(rt0.c_str(), 0700);
    setenv("XDG_RUNTIME_DIR", rt0.c_str(), 1);
    const auto d = runtime_socket_dir("/home/u/.local/share/quince");
    CHECK(!d.empty());
    CHECK(d == runtime_socket_dir("/home/u/.local/share/quince/.") && d != runtime_socket_dir("/home/u/other"));
    CHECK(d.rfind(rt0.string() + "/quince/", 0) == 0 && mode_of(d) == 0700);
    setenv("QUINCE_ROOT", "/home/u/.local/share/quince", 1);
    CHECK(wsm::core::daemon_lock_name() == "quinced-" + d.substr(d.size() - 8) + ".lock");
    unsetenv("QUINCE_ROOT");
    CHECK(unix_socket_path_fits(d + "/vnc.sock"));
    const auto a = wsmac_qemu_extra_args(d);
    CHECK(a.find("-vnc 'unix:") != npos && a.find("/vnc.sock,display=gfx'") != npos);
    CHECK(a.find("127.0.0.1:") == npos && a.find("/cap.sock,server=on,wait=off") != npos);
    CHECK(a.find("/in.sock,server=on,wait=off") != npos && a.find('\\') == npos);
    // P5 K1: no cache option unless asked (QEMU default: writeback); direct comes after the L2 cache line.
    CHECK(a.find("cache.direct") == npos);
    const auto direct = wsmac_qemu_extra_args(d, true);
    CHECK(direct.find(" -set drive.disk.cache.direct=on") != npos && direct.find("aio") == npos);
    CHECK(direct.find("cache.direct=on") > direct.find("l2-cache-size=32M"));
    CHECK(runtime_socket_problem(d).empty());
    CHECK(runtime_socket_problem("").find("XDG_RUNTIME_DIR") != npos);
    CHECK(runtime_socket_problem("/" + std::string(98, 'p')).find("too long") != npos);   // 99 + 9 = 108 bytes
    CHECK(runtime_socket_problem("/" + std::string(97, 'p')).empty());   // 98 + 9 = 107
    // Symlinked level refused.
    const auto rt1 = tmp / "rt1";
    setenv("XDG_RUNTIME_DIR", rt1.c_str(), 1); fs::create_directories(rt1);
    ::chmod(rt1.c_str(), 0700); fs::create_directory_symlink(tmp / "elsewhere", rt1 / "quince");
    CHECK(runtime_socket_dir("/r").empty());
    // World-writable runtime dir refused.
    const auto rt2 = tmp / "rt2";
    setenv("XDG_RUNTIME_DIR", rt2.c_str(), 1); fs::create_directories(rt2); ::chmod(rt2.c_str(), 0777);
    CHECK(runtime_socket_dir("/r").empty());
    // Loose level tightened.
    ::chmod(rt2.c_str(), 0700);
    const auto d2 = runtime_socket_dir("/r");
    CHECK(!d2.empty());
    ::chmod(d2.c_str(), 0777);
    CHECK(runtime_socket_dir("/r") == d2 && mode_of(d2) == 0700);
    // Relative or missing XDG_RUNTIME_DIR: no /tmp fallback.
    setenv("XDG_RUNTIME_DIR", "rel", 1); CHECK(runtime_socket_dir("/r").empty());
    unsetenv("XDG_RUNTIME_DIR"); CHECK(runtime_socket_dir("/r").empty());
    return 0;
}

int main() {
    const auto tmp = fs::temp_directory_path() / ("quince-sock-tests-" + std::to_string(::getpid()));
    fs::create_directories(tmp);
    const int rc = run(tmp);   // a failed CHECK returns early: the folder is still removed
    std::error_code ec;
    fs::remove_all(tmp, ec);
    if (rc == 0) std::cout << "wsmac_runtime_sockets_tests passed\n";
    return rc;
}
