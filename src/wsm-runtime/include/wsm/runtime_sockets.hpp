#pragma once
// The runtime's unix sockets for WSMac's own use (TD-13, TD-20): VNC frames and two QMP
// connections. They live in a short per-user directory, so the path fits AF_UNIX's 108 bytes
// for any data root, and VNC is no longer a TCP port other local programs can reach.
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/qemu_extra_args.hpp"

#include <cstdio>
#include <filesystem>
#include <string>

namespace wsm::runtime {

// shortcut: always empty (fails closed) until E4 ports it to a checked $XDG_RUNTIME_DIR/quince/<8 hex>;
// K1 removed the %LOCALAPPDATA% lookup it used; a caller built before E4 gets "".
inline std::string runtime_socket_dir(const std::string& /*root*/) { return {}; }

// AF_UNIX's sun_path holds 108 bytes including the terminating NUL; path is UTF-8.
inline bool unix_socket_path_fits(const std::string& path) { return path.size() <= 107; }

// "" when vnc.sock, in.sock and cap.sock in socket_dir (runtime_socket_dir) fit AF_UNIX;
// otherwise what to tell the user.
inline std::string runtime_socket_problem(const std::string& socket_dir) {
    // E4: replaces this with its checked-dir message once runtime_socket_dir is ported.
    if (socket_dir.empty()) return "Quince couldn't determine its runtime socket folder ($XDG_RUNTIME_DIR).";
    for (const char* name : {"\\vnc.sock", "\\in.sock", "\\cap.sock"})
        if (!unix_socket_path_fits(socket_dir + name))
            return "Your Windows profile folder path is too long for the runtime's sockets (" + socket_dir +
                   "). Use a Windows account with a shorter user folder path.";
    return {};
}

// WSMac's QEMU options for the runtime: frames pushed over VNC, zero writes stored as nothing,
// a 32 MiB qcow2 L2 cache, and two QMP sockets of its own (input and frame capture).
inline std::string wsmac_qemu_extra_args(const std::string& socket_dir) {
    const std::string d = qemu_option_path(socket_dir);
    return "-vnc " + qemu_extra_arg("unix:" + d + "/vnc.sock,display=gfx") +
           " -set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M" +
           " -qmp " + qemu_extra_arg("unix:" + d + "/in.sock,server=on,wait=off") +
           " -qmp " + qemu_extra_arg("unix:" + d + "/cap.sock,server=on,wait=off");
}

} // namespace wsm::runtime
