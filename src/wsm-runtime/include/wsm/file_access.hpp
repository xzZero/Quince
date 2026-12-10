#pragma once
// File access for wsmac sessions (C0, L-09, L-314). macOS privacy protection blocks ssh sessions
// from the shared folders and the protected home folders until the user gives sshd Full Disk Access
// (System Settings > Privacy & Security > Full Disk Access, /usr/libexec/sshd-keygen-wrapper; some
// macOS versions also show "Allow full disk access for remote users" under Remote Login (i), but
// Sonoma 14.8.9 in the VM does not). WSMac never edits the privacy database and never clicks that
// switch: it opens the pane for the user and reads the result with a probe that lists the folders
// the switch covers.
#include "wsm/guest_app_path.hpp"

#include <string>
#include <vector>

namespace wsm::runtime {

// Over a new ssh connection (privacy grants are looked up per process), one line per folder:
// "WSMAC-FA ok", "WSMAC-FA denied" or "WSMAC-FA other". The shares (/Volumes/<name>) come first,
// then ~/Desktop, which exists on every install and is covered by the same switch.
inline std::string file_access_probe_command(const std::vector<std::string>& share_names) {
    std::string dirs;
    for (const auto& n : share_names) dirs += guest_shell_quote("/Volumes/" + n) + " ";
    return "for d in " + dirs + "\"$HOME/Desktop\"; do "
           "if e=$(ls \"$d\" 2>&1 >/dev/null); then echo 'WSMAC-FA ok'; "
           "else case \"$e\" in *'not permitted'*) echo 'WSMAC-FA denied';; *) echo 'WSMAC-FA other';; esac; fi; done";
}

// "off" when any folder was denied, "on" when none was and one could be listed, else "unknown"
// (no runtime, ssh failed, or no folder to try).
inline std::string file_access_state(int exit_code, const std::string& out) {
    if (exit_code != 0) return "unknown";
    if (out.find("WSMAC-FA denied") != std::string::npos) return "off";
    if (out.find("WSMAC-FA ok") != std::string::npos) return "on";
    return "unknown";
}

// Opens System Settings at Privacy & Security > Full Disk Access in the logged-in user's session.
// The x-apple.systempreferences: URL scheme is Apple's; com.apple.preference.security?Privacy_AllFiles
// is the long-standing pane id that System Settings (macOS 13 and later) still accepts, not a
// documented Apple API, so the fallback opens System Settings itself and the UI always gives the
// path in words.
inline std::string file_access_open_command() {
    const std::string open = "sudo -n /bin/launchctl asuser $(id -u) /usr/bin/sudo -n -u \"$(id -un)\" /usr/bin/open ";
    return open + "'x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles' || " + open + "-b com.apple.systempreferences";
}

// The steps the Manager and the CLI show, in words.
inline const char* file_access_steps(bool enable) {
    return enable ? "In macOS, open System Settings > Privacy & Security > Full Disk Access, select +, press "
                    "Cmd+Shift+G, enter /usr/libexec/sshd-keygen-wrapper, select Open, and turn on sshd-keygen-wrapper. "
                    "If your macOS shows \"Allow full disk access for remote users\" under General > Sharing > "
                    "Remote Login (i), turning that on does the same."
                  : "In macOS, in System Settings > Privacy & Security > Full Disk Access, turn off sshd-keygen-wrapper. "
                    "If your macOS shows \"Allow full disk access for remote users\" under General > Sharing > "
                    "Remote Login (i), turn that off too.";
}

} // namespace wsm::runtime
