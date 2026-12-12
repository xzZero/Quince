// resolve_wayland_display: validation of the name and of the socket (spec 9, lazy connect).
#include <wsm/wayland_display.hpp>

#include <fcntl.h>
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

// Binds by a relative name from inside the directory: a long runtime dir would overflow sun_path (108 bytes)
// and bind() would silently create a differently named socket.
static void make_socket(const fs::path& dir, const std::string& name) {
    int cwd = ::open(".", O_RDONLY | O_DIRECTORY);
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", name.c_str());
    if (cwd < 0 || fd < 0 || name.size() >= sizeof a.sun_path || ::chdir(dir.c_str()) != 0 ||
        ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::fchdir(cwd) != 0) { std::perror("bind"); std::exit(2); }
    ::close(fd);   // the socket file stays
    ::close(cwd);
    if (!fs::is_socket(dir / name)) { std::fprintf(stderr, "setup: %s is not a socket\n", name.c_str()); std::exit(2); }
}

int main() {
    const char* t = std::getenv("TMPDIR");
    fs::path rt = fs::path(t ? t : ".") / ("wl-" + std::to_string(::getpid()));
    fs::remove_all(rt);
    fs::create_directories(rt);
    make_socket(rt, "wayland-0");
    std::ofstream(rt / "plain") << "x";
    fs::create_symlink(rt / "wayland-0", rt / "link");
    const std::string long_name(65, 'a');
    make_socket(rt, long_name);
    const std::string max_name(64, 'b');
    make_socket(rt, max_name);
    auto fail = [] { std::fprintf(stderr, "manager_env must not be asked\n"); ++failures; return std::string(); };
    auto none = [] { return std::string(); };

    CHECK_EQ(resolve_wayland_display("wayland-0", fail, rt), "wayland-0");
    CHECK_EQ(resolve_wayland_display(max_name.c_str(), fail, rt), max_name);   // 64 chars is the longest valid name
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
