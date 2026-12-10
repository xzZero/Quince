// Short per-user socket directory and VNC on a unix socket (TD-13, TD-20).
#include "wsm/runtime_sockets.hpp"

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

int main() {
    constexpr auto npos = std::string::npos;
    // Keep the socket directory out of the real profile: local_app_data() prefers the environment.
    const auto base = fs::temp_directory_path() / ("wsmac-sock-tests-" + std::to_string(GetCurrentProcessId()));
    SetEnvironmentVariableA("LOCALAPPDATA", base.string().c_str());
    CHECK(unix_socket_path_fits(std::string(107, 'a')) && !unix_socket_path_fits(std::string(108, 'a')));
    std::string wide = "C:\\";
    for (int i = 0; i < 53; ++i) wide += "\xC3\xAB";   // 56 characters, 109 UTF-8 bytes
    CHECK(!unix_socket_path_fits(wide));                // bytes, not characters
    const auto d = runtime_socket_dir("H:\\data\\WSMac");
    CHECK(!d.empty());
    CHECK(d == runtime_socket_dir("H:\\data\\WSMac\\.") && d != runtime_socket_dir("H:\\other"));
    CHECK(unix_socket_path_fits(d + "\\vnc.sock") && fs::is_directory(d));
    const auto a = wsmac_qemu_extra_args(d);
    CHECK(a.find("-vnc 'unix:") != npos && a.find("/vnc.sock,display=gfx'") != npos);
    CHECK(a.find("127.0.0.1:") == npos && a.find("/cap.sock,server=on,wait=off") != npos);
    CHECK(a.find("/in.sock,server=on,wait=off") != npos && a.find('\\') == npos);
    // Review item 8: WSMac's own sockets are checked too, with a clear message.
    CHECK(runtime_socket_problem(d).empty());
    CHECK(runtime_socket_problem("").find("local app data") != npos);
    const std::string deep = "C:\\" + std::string(96, 'p');   // + "\\cap.sock" = 108 bytes
    CHECK(runtime_socket_problem(deep).find("too long") != npos);
    CHECK(runtime_socket_problem("C:\\" + std::string(95, 'p')).empty());
    std::error_code ec;
    fs::remove_all(base, ec);
    std::cout << "wsmac_runtime_sockets_tests passed\n";
    return 0;
}
