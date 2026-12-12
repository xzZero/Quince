#pragma once
// The runtime's unix sockets for WSMac's own use (TD-13, TD-20): VNC frames and two QMP
// connections. They live in a short per-user $XDG_RUNTIME_DIR directory, so the path fits
// AF_UNIX's 108 bytes for any data root, and VNC is no longer a TCP port other local programs
// can reach.
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/qemu_extra_args.hpp"
#include "wsm/secret_file.hpp"

#include <cstdio>
#include <filesystem>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

namespace wsm::runtime {

// $XDG_RUNTIME_DIR/quince/<first 8 hex of root_id(root)>, one private dir per data root (same
// hash as daemon_lock_name), so parallel daemons never share sockets. "" (never a /tmp fallback)
// unless XDG_RUNTIME_DIR is absolute, ours and not group/other-writable, and each level below it
// is a real 0700 directory of ours (loose modes are tightened by ensure_private_dir).
inline std::string runtime_socket_dir(const std::string& root) {
    const char* x = std::getenv("XDG_RUNTIME_DIR");
    if (!x || !std::filesystem::path(x).is_absolute()) return {};
    struct stat st{};
    if (::stat(x, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 022)) return {};
    char id[17];
    std::snprintf(id, sizeof id, "%016llx", static_cast<unsigned long long>(wsm::core::root_id(root)));
    const auto level1 = std::filesystem::path(x) / "quince";
    const auto level2 = level1 / std::string(id, 8);
    if (!wsm::core::ensure_private_dir(level1) || !wsm::core::ensure_private_dir(level2)) return {};
    return level2.string();
}

// AF_UNIX's sun_path holds 108 bytes including the terminating NUL; path is UTF-8.
inline bool unix_socket_path_fits(const std::string& path) { return path.size() <= 107; }

// "" when vnc.sock, in.sock and cap.sock in socket_dir (runtime_socket_dir) fit AF_UNIX;
// otherwise what to tell the user.
inline std::string runtime_socket_problem(const std::string& socket_dir) {
    if (socket_dir.empty()) return "No private user runtime directory (XDG_RUNTIME_DIR). Start Quince from a logged-in session.";
    for (const char* name : {"/vnc.sock", "/in.sock", "/cap.sock"})
        if (!unix_socket_path_fits(socket_dir + name))
            return "The runtime socket folder path is too long for the runtime's sockets (" + socket_dir +
                   "). Use a shorter XDG_RUNTIME_DIR.";
    return {};
}

// WSMac's QEMU options for the runtime: frames pushed over VNC, zero writes stored as nothing,
// a 32 MiB qcow2 L2 cache, and two QMP sockets of its own (input and frame capture).
// disk_direct: [runtime] diskCache = direct (P5 K1): O_DIRECT for the whole backing chain, aio stays
// threads (the reims build has neither linux-aio nor io_uring).
inline std::string wsmac_qemu_extra_args(const std::string& socket_dir, bool disk_direct = false) {
    const std::string d = qemu_option_path(socket_dir);
    return "-vnc " + qemu_extra_arg("unix:" + d + "/vnc.sock,display=gfx") +
           " -set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M" +
           (disk_direct ? " -set drive.disk.cache.direct=on" : "") +
           " -qmp " + qemu_extra_arg("unix:" + d + "/in.sock,server=on,wait=off") +
           " -qmp " + qemu_extra_arg("unix:" + d + "/cap.sock,server=on,wait=off");
}

} // namespace wsm::runtime
