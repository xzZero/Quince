// resolve_wayland_display: validation of the name and of the socket (spec 9, lazy connect).
#include <wsm/wayland_display.hpp>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using wsm::desktop::resolve_wayland_display;

static int failures = 0;
#define CHECK_EQ(a, b) do { auto x_ = (a); auto y_ = (b); if (!(x_ == y_)) { std::fprintf(stderr, "FAIL line %d: %s == '%s', want '%s'\n", __LINE__, #a, std::string(x_).c_str(), std::string(y_).c_str()); ++failures; } } while (0)

static void make_socket(const fs::path& p) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", p.c_str());
    if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { std::perror("bind"); std::exit(2); }
    ::close(fd);   // the socket file stays
}

int main() {
    const char* t = std::getenv("TMPDIR");
    fs::path rt = fs::path(t ? t : ".") / ("wl-display-test-" + std::to_string(::getpid()));
    fs::remove_all(rt);
    fs::create_directories(rt);
    make_socket(rt / "wayland-0");
    std::ofstream(rt / "plain") << "x";
    fs::create_symlink(rt / "wayland-0", rt / "link");
    const std::string long_name(65, 'a');
    make_socket(rt / long_name);
    auto fail = [] { std::fprintf(stderr, "manager_env must not be asked\n"); ++failures; return std::string(); };
    auto none = [] { return std::string(); };

    CHECK_EQ(resolve_wayland_display("wayland-0", fail, rt), "wayland-0");
    // resolve_display_none
    CHECK_EQ(resolve_wayland_display(nullptr, [] { return std::string("LANG=C\nHOME=/x\n"); }, rt), "");
    CHECK_EQ(resolve_wayland_display(nullptr, [] { return std::string("LANG=C\nWAYLAND_DISPLAY=wayland-0\n"); }, rt), "wayland-0");
    CHECK_EQ(resolve_wayland_display("", [] { return std::string("WAYLAND_DISPLAY=wayland-0\n"); }, rt), "wayland-0");
    for (const std::string bad : {std::string("../x"), std::string("/abs"), long_name, std::string("plain"), std::string("link"), std::string("missing")})
        CHECK_EQ(resolve_wayland_display(bad.c_str(), none, rt), "");
    if (failures == 0) std::puts("ok");
    fs::remove_all(rt);
    return failures ? 1 : 0;
}
