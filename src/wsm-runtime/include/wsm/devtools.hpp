#pragma once
// P4 M4.1: the Xcode Command Line Tools and MacPorts in the guest (wsmac-devtools.sh). The host
// pins MacPorts' signed installers here and sends the pin with the script on stdin (L-405: from
// 0.2.0 MacPorts replaces Homebrew, which refuses Intel Macs).
#include <array>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace wsm::runtime {

struct PortPkg {
    const char* macos_major;   // digits only: the guest's sw_vers -productVersion before the first dot
    const char* url;
    const char* sha256;
};
struct PortPin {
    const char* version;
    const char* team_id;   // the Developer ID Installer team the guest's pkgutil must show
    std::array<PortPkg, 3> pkgs;
};

// MacPorts 2.12.7 (2026-10-13), one pkg per macOS major. Each SHA-256 matches the digest GitHub
// shows for the release asset, the SHA2-256 in MacPorts-2.12.7.chk.txt and a download hashed on
// the host. The team ID is the leaf certificate's in each pkg's signature ("Developer ID
// Installer: Joshua Root (QTA3A3B7F3)"), read on the host; the guest's pkgutil
// --check-signature also checks the chain (T2).
inline constexpr PortPin kPortPin{
    "2.12.7",
    "QTA3A3B7F3",
    {{
        {"14", "https://github.com/macports/macports-base/releases/download/v2.12.7/MacPorts-2.12.7-14-Sonoma.pkg",
         "6e6e8a96f051035b34bf5e4c48f889370056f6139f05029dbc20bedfd1b65c4a"},
        {"15", "https://github.com/macports/macports-base/releases/download/v2.12.7/MacPorts-2.12.7-15-Sequoia.pkg",
         "87b2e87ed7adc4aca947b42eb7ff991614cc0edfccb486237f2bbc75f28aae63"},
        {"26", "https://github.com/macports/macports-base/releases/download/v2.12.7/MacPorts-2.12.7-26-Tahoe.pkg",
         "588f14ccd3c6199559a070a80e6cddd6871721a08cc434775bf54378fd667910"},
    }},
};

namespace devtools_detail {
inline std::string quoted(const std::string& name, const std::string& value) {
    if (value.find_first_of("'\n\r") != std::string::npos) throw std::invalid_argument(name + " holds a quote or a line break");
    return "'" + value + "'";
}
} // namespace devtools_detail

// The stdin for "/bin/sh -s": the pin, the consent and extra_env (exported: the proxy variables
// for curl), then the script. Without accept_license the script refuses with exit 2. Throws
// std::invalid_argument for a value with a single quote or a line break, a bad variable name or a
// macOS major that is not digits only.
inline std::string devtools_stdin(const std::string& script, const PortPin& pin,
                                  const std::vector<std::pair<std::string, std::string>>& extra_env, bool accept_license) {
    using devtools_detail::quoted;
    std::string out;
    if (accept_license) out += "WSMAC_ACCEPT_LICENSE='yes'\n";
    out += "WSMAC_PORT_TEAM_ID=" + quoted("team_id", pin.team_id) + "\n";
    for (const auto& pkg : pin.pkgs) {
        const std::string major = pkg.macos_major;   // part of a variable name in the guest's sh
        if (major.empty() || major.find_first_not_of("0123456789") != std::string::npos) throw std::invalid_argument("bad macOS major");
        out += "WSMAC_PORT_PKG_URL_" + major + "=" + quoted("url", pkg.url) + "\nWSMAC_PORT_PKG_SHA256_" + major + "=" +
               quoted("sha256", pkg.sha256) + "\n";
    }
    for (const auto& [name, value] : extra_env) {
        const bool ok_name = !name.empty() && !(name[0] >= '0' && name[0] <= '9') &&
                             name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
        if (!ok_name) throw std::invalid_argument("bad variable name");
        out += "export " + name + "=" + quoted(name, value) + "\n";
    }
    return out + script;
}

// L-405: how long wsmacd lets the devtools script run. On a guest whose disk is on a SATA HDD the
// Command Line Tools took 69 min (6 min download, 63 min extraction); the old 1 hour cut them off.
inline constexpr unsigned long kDevtoolsTimeoutMs = 3 * 60 * 60 * 1000;

// What the script's output says. ok needs exit 0 and the "DEVTOOLS clt=<v> port=<v>" line; error
// is the last "ERROR " text, else a line with the exit code.
struct DevtoolsResult {
    bool ok = false;
    std::string clt, port, line, error;
};
// Security review I1: keeps only what devtools_result reads, the last ERROR and the last DEVTOOLS
// line, however much the guest prints in its hour.
inline void keep_devtools_line(std::vector<std::string>& lines, const std::string& line) {
    for (const char* prefix : {"ERROR ", "DEVTOOLS "}) {
        if (line.rfind(prefix, 0) != 0) continue;
        std::erase_if(lines, [prefix](const std::string& l) { return l.rfind(prefix, 0) == 0; });
        lines.push_back(line);
    }
}

inline DevtoolsResult devtools_result(int rc, const std::vector<std::string>& lines) {
    DevtoolsResult r;
    for (const auto& l : lines) {
        if (l.rfind("ERROR ", 0) == 0) r.error = l.substr(6);
        if (l.rfind("DEVTOOLS ", 0) != 0) continue;
        r.line = l;
        const auto field = [&l](const char* key) {
            const auto at = l.find(std::string(" ") + key + "=");
            if (at == std::string::npos) return std::string();
            const auto from = at + std::char_traits<char>::length(key) + 2;
            return l.substr(from, l.find(' ', from) - from);
        };
        r.clt = field("clt");
        r.port = field("port");
    }
    r.ok = rc == 0 && !r.line.empty();
    if (!r.ok && r.error.empty())
        r.error = "The developer tools install stopped (exit " + std::to_string(rc) + ").";
    if (r.ok) r.error.clear();
    return r;
}

} // namespace wsm::runtime
