#pragma once
// P4 M4.1: the Xcode Command Line Tools and Homebrew in the guest (wsmac-devtools.sh). The host
// pins Homebrew's signed installer here and sends the pin with the script on stdin.
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace wsm::runtime {

struct BrewPin {
    const char* version;
    const char* url;
    const char* sha256;
    const char* team_id;   // the Developer ID Installer team the guest's pkgutil must show
};

// Homebrew 7.0.20 (2026-12-07). The SHA-256 matches the digest GitHub shows for the asset and a
// download hashed on the host. The team ID is the leaf certificate's in the pkg's signature
// ("Developer ID Installer: Patrick Linnane (927JGANW46)"), read on the host; the guest's
// pkgutil --check-signature also checks the chain (T2).
inline constexpr BrewPin kBrewPin{
    "7.0.20",
    "https://github.com/Homebrew/brew/releases/download/7.0.20/Homebrew.pkg",
    "2da4a1ab742b699ae0fc7e4861736dce835cf119702965c67281bd114f31cf53",
    "927JGANW46",
};

namespace devtools_detail {
inline std::string quoted(const std::string& name, const std::string& value) {
    if (value.find_first_of("'\n\r") != std::string::npos) throw std::invalid_argument(name + " holds a quote or a line break");
    return "'" + value + "'";
}
} // namespace devtools_detail

// The stdin for "/bin/sh -s": the pin, the consent and extra_env (exported: the proxy variables
// for curl), then the script. Without accept_license the script refuses with exit 2. Throws
// std::invalid_argument for a value with a single quote or a line break, or a bad variable name.
inline std::string devtools_stdin(const std::string& script, const BrewPin& pin,
                                  const std::vector<std::pair<std::string, std::string>>& extra_env, bool accept_license) {
    using devtools_detail::quoted;
    std::string out;
    if (accept_license) out += "WSMAC_ACCEPT_LICENSE='yes'\n";
    out += "WSMAC_BREW_PKG_URL=" + quoted("url", pin.url) + "\nWSMAC_BREW_PKG_SHA256=" + quoted("sha256", pin.sha256) +
           "\nWSMAC_BREW_TEAM_ID=" + quoted("team_id", pin.team_id) + "\n";
    for (const auto& [name, value] : extra_env) {
        const bool ok_name = !name.empty() && !(name[0] >= '0' && name[0] <= '9') &&
                             name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
        if (!ok_name) throw std::invalid_argument("bad variable name");
        out += "export " + name + "=" + quoted(name, value) + "\n";
    }
    return out + script;
}

// What the script's output says. ok needs exit 0 and the "DEVTOOLS clt=<v> brew=<v>" line; error
// is the last "ERROR " text, else a line with the exit code.
struct DevtoolsResult {
    bool ok = false;
    std::string clt, brew, line, error;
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
        r.brew = field("brew");
    }
    r.ok = rc == 0 && !r.line.empty();
    if (!r.ok && r.error.empty())
        r.error = "The developer tools install stopped (exit " + std::to_string(rc) + ").";
    if (r.ok) r.error.clear();
    return r;
}

} // namespace wsm::runtime
