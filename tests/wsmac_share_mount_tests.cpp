// mount_share's guest commands (review H1): mounting never unmounts, and off unmounts once.
#include "wsm/window_streamer.hpp"

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    const std::string url = "http://10.0.2.2:17522/0123456789abcdef/";
    const auto on = wsm::runtime::share_mount_commands(true, url, "$HOME/Windows/WSMac-share/Desktop", "", "");
    CHECK(on.size() == 3 && on[0].find("mount_webdav") != std::string::npos && on[0].find(url) != std::string::npos);
    for (const auto& c : on) CHECK(c.find("umount") == std::string::npos && c.find("/Volumes") == std::string::npos);   // /Volumes: C2 setup only
    const auto off = wsm::runtime::share_mount_commands(false, url, "", "", "");
    CHECK(off.size() == 1 && off[0].find("umount ~/Windows") != std::string::npos && off[0].find("mount_webdav") == std::string::npos &&
          off[0].find("/Volumes") == std::string::npos);
    std::cout << "wsmac_share_mount_tests passed\n";
    return 0;
}
