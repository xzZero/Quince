#pragma once
#include <fcntl.h>
#include <pwd.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "wsm/product.hpp"

namespace wsm::core {

// Stable FNV-1a 64 identity of a data root, so per-install files outside the root (the SSH key
// copy, the socket directory, the dev lock name) never collide between installs.
inline uint64_t root_id(const std::string& root) {
    std::filesystem::path p = std::filesystem::path(root).lexically_normal();
    // "X/." normalises to "X/": drop the trailing separator so both name one root (not "/").
    if (!p.has_filename() && p.has_relative_path()) p = p.parent_path();
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : p.string()) { h ^= c; h *= 1099511628211ull; }
    return h;
}

// $HOME when absolute, else the passwd entry's home, else empty.
inline std::filesystem::path home_dir() {
    if (const char* h = std::getenv("HOME"); h && std::filesystem::path(h).is_absolute()) return h;
    long size = sysconf(_SC_GETPW_R_SIZE_MAX);
    std::vector<char> buf(size > 0 ? static_cast<size_t>(size) : 16384);
    passwd pw{};
    passwd* found = nullptr;
    if (getpwuid_r(getuid(), &pw, buf.data(), buf.size(), &found) == 0 && found && found->pw_dir &&
        std::filesystem::path(found->pw_dir).is_absolute())
        return found->pw_dir;
    return {};
}

// $var when absolute (the XDG spec ignores relative values), else home_dir()/home_fallback;
// empty when both are unusable.
inline std::filesystem::path xdg_dir(const char* var, const char* home_fallback) {
    if (const char* v = std::getenv(var); v && std::filesystem::path(v).is_absolute()) return v;
    const auto home = home_dir();
    return home.empty() ? std::filesystem::path() : home / home_fallback;
}

inline std::filesystem::path root_txt_path() {
    const auto cfg = xdg_dir("XDG_CONFIG_HOME", ".config");
    return cfg.empty() ? cfg : cfg / wsm::product::kDataDirName / "root.txt";
}

// The data root, absolute paths only (a relative candidate is skipped with one stderr line):
//   1. $QUINCE_ROOT when non-empty
//   2. the first line of $XDG_CONFIG_HOME/quince/root.txt (the user-chosen storage folder)
//   3. $XDG_DATA_HOME/quince (default ~/.local/share/quince)
// "" when none gives one. WSMac's exe-relative step is dropped: a dev build would make the repo
// the data root.
inline std::string resolve_wsm_root() {
    namespace fs = std::filesystem;
    auto usable = [](const std::string& v, const char* from) {
        if (fs::path(v).is_absolute()) return true;
        std::cerr << "quince: ignoring relative data root '" << v << "' from " << from << "\n";
        return false;
    };
    if (const char* env = std::getenv(wsm::product::kRootEnvVar); env && *env && usable(env, wsm::product::kRootEnvVar))
        return env;
    if (const fs::path cfg = root_txt_path(); !cfg.empty()) {
        std::ifstream f(cfg);
        std::string line;
        if (f && std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && usable(line, cfg.c_str())) return line;
        }
    }
    const fs::path data = xdg_dir("XDG_DATA_HOME", ".local/share");
    return data.empty() ? std::string() : (data / wsm::product::kDataDirName).string();
}

// Writes root.txt (temp file, fsync, rename); refuses a relative path or one with a line break
// (root.txt holds one line).
inline bool save_wsm_root(const std::string& new_root) {
    namespace fs = std::filesystem;
    if (!fs::path(new_root).is_absolute() || new_root.find_first_of("\r\n") != std::string::npos) return false;
    const fs::path cfg = root_txt_path();
    if (cfg.empty()) return false;
    std::error_code ec;
    fs::create_directories(cfg.parent_path(), ec);
    const fs::path tmp = cfg.string() + ".tmp-" + std::to_string(getpid());
    const std::string text = new_root + "\n";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return false;
    bool ok = true;
    for (size_t off = 0; ok && off < text.size();) {
        const ssize_t n = write(fd, text.data() + off, text.size() - off);
        if (n > 0) off += static_cast<size_t>(n);
        else if (n < 0 && errno == EINTR) continue;
        else ok = false;
    }
    ok = ok && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (ok) fs::rename(tmp, cfg, ec);
    if (!ok || ec) { fs::remove(tmp, ec); return false; }
    return true;
}

inline std::filesystem::path exe_dir() {
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
}

// <exe_dir>/../share/quince (guest/, manager/, icons/) when it holds guest/agent, else empty.
// Never searches parents or the working directory: dev builds stage it at <build>/share/quince.
inline std::filesystem::path asset_dir() {
    const auto dir = exe_dir();
    if (dir.empty()) return {};
    const auto assets = dir.parent_path() / "share" / wsm::product::kDataDirName;
    std::error_code ec;
    return std::filesystem::is_directory(assets / "guest" / "agent", ec) ? assets : std::filesystem::path();
}

// Where a file written for later (an ssh ProxyCommand, a .desktop Exec=, a unit) names <tool>.
// Without APPIMAGE: <exe_dir>/<tool>. In an AppImage the mount path changes every run, so only
// $HOME/.local/bin/<tool> counts, and only when it is the same file as `install`'s destination
// ($XDG_DATA_HOME/quince/app/Quince.AppImage) or as $APPIMAGE: a downloaded image run beside an
// installed one still pins the installed links. Empty otherwise: the caller says "run `<AppImage> install` first".
inline std::filesystem::path stable_tool_path(std::string_view tool) {
    const char* image = std::getenv("APPIMAGE");
    if (!image || !*image) {
        const auto dir = exe_dir();
        return dir.empty() ? std::filesystem::path() : dir / tool;
    }
    const char* home = std::getenv("HOME");
    if (!home || !std::filesystem::path(home).is_absolute()) return {};
    const auto link = std::filesystem::path(home) / ".local/bin" / tool;
    std::error_code ec;
    if (std::filesystem::equivalent(link, image, ec) && !ec) return link;
    const auto data = xdg_dir("XDG_DATA_HOME", ".local/share");
    return !data.empty() && std::filesystem::equivalent(link, data / wsm::product::kDataDirName / "app/Quince.AppImage", ec) && !ec
               ? link : std::filesystem::path();
}

// <exe_dir>/../lib/quince/<sub>/<name>: the AppImage's file when it is an executable file, else empty.
inline std::filesystem::path bundled_file(std::string_view sub, std::string_view name) {
    const auto dir = exe_dir();
    if (dir.empty()) return {};
    const auto f = dir.parent_path() / "lib" / wsm::product::kDataDirName / sub / name;
    std::error_code ec;
    return std::filesystem::is_regular_file(f, ec) && access(f.c_str(), X_OK) == 0 ? f : std::filesystem::path();
}

// reims-ctl, reims-util or qemu-img: the AppImage's bundled copy when it is an executable file, else the
// root's dev path. Empty for any other name. The bundled copy is <exe_dir>/../lib/quince/bin/<name>, the
// wrapper that gives a tool the bundled libraries (P8 A1), or else <exe_dir>/../lib/quince/runtime/bin/<name>.
inline std::filesystem::path tool_path(std::string_view name, const std::filesystem::path& root) {
    std::filesystem::path dev;
    if (name == "reims-ctl" || name == "reims-util") dev = root / "cache/cargo/bin" / name;
    else if (name == "qemu-img") dev = root / "runtime/reims-ctl/qemu/current/bin/qemu-img";
    else return {};
    for (const char* sub : {"bin", "runtime/bin"})
        if (auto f = bundled_file(sub, name); !f.empty()) return f;
    return dev;
}

// reims-ctl's qmp_socket_in (3731afd, crates/reims-ctl/src/vm.rs:1021-1043) with its runtime dirs
// (paths.rs:106-121). Quince only computes the path; reims-ctl makes the socket.
inline std::filesystem::path qmp_socket_path(const std::filesystem::path& vm_dir, std::string_view vm_name) {
    // Only an instance-like name ([a-z0-9-], 1-63): it becomes a file name under the runtime dir.
    if (vm_name.empty() || vm_name.size() > 63) return {};
    for (char c : vm_name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return {};
    namespace fs = std::filesystem;
    constexpr size_t kSocketPathMax = 103;
    const fs::path own = vm_dir / "qmp.sock";
    if (own.native().size() < 100) return own;
    const std::string uid = std::to_string(getuid());
    fs::path runtime;
    if (const char* x = std::getenv("XDG_RUNTIME_DIR"); x && fs::path(x).is_absolute()) runtime = fs::path(x) / "reims-ctl";
    else if (const char* t = std::getenv("TMPDIR")) runtime = fs::path(t) / ("reims-ctl-" + uid);
    else runtime = fs::path("/tmp") / ("reims-ctl-" + uid);
    const fs::path named = runtime / (std::string(vm_name) + ".qmp");
    if (named.native().size() <= kSocketPathMax) return named;
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char c : vm_name) { h ^= c; h *= 0x100000001b3ull; }
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
    const fs::path hashed = runtime / (std::string(hex) + ".qmp");
    if (hashed.native().size() <= kSocketPathMax) return hashed;
    return fs::path("/tmp") / ("reims-ctl-" + uid) / (std::string(hex) + ".qmp");
}

// Dev/test overrides (ruling 17): only with an absolute QUINCE_ROOT, which the installed unit
// never sets, so parallel T2 lanes get their own ports and lock.
inline bool dev_root_set() {
    const char* r = std::getenv(wsm::product::kRootEnvVar);
    return r && std::filesystem::path(r).is_absolute();
}

// kApiPort, or QUINCE_DEV_API_PORT (1024..65534, so webdav_port() fits) under dev_root_set().
inline uint16_t api_port() {
    const char* v = std::getenv("QUINCE_DEV_API_PORT");
    if (!dev_root_set() || !v) return wsm::product::kApiPort;
    unsigned port = 0;
    const char* end = v + std::char_traits<char>::length(v);
    const auto [p, ec] = std::from_chars(v, end, port);
    if (ec != std::errc() || p != end || port < 1024 || port > 65534) return wsm::product::kApiPort;
    return static_cast<uint16_t>(port);
}

inline uint16_t webdav_port() {
    const uint16_t api = api_port();
    return api == wsm::product::kApiPort ? wsm::product::kWebDavPort : static_cast<uint16_t>(api + 1);
}

// kDaemonLock, or quinced-<first 8 hex of root_id(QUINCE_ROOT)>.lock under dev_root_set().
inline std::string daemon_lock_name() {
    if (!dev_root_set()) return wsm::product::kDaemonLock;
    char id[17];
    std::snprintf(id, sizeof id, "%016llx", static_cast<unsigned long long>(root_id(std::getenv(wsm::product::kRootEnvVar))));
    return "quinced-" + std::string(id, 8) + ".lock";
}

} // namespace wsm::core
