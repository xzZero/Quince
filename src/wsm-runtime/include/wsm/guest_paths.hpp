#pragma once
// Linux host path <-> guest path through the shares (owner's policy of 2026-12-07). The canonical
// guest form is /Volumes/<share name>/... (C2 links). No file access, no symlink resolution: callers
// that act on the host (C3, D1) add a realpath check. Mirrors src/wsm-guest/agent/wsmacpath.sh
// (installed as quincepath); both are tested against tests/fixtures/wsmac_paths_vectors.tsv with the
// share table tests/fixtures/wsmac_shares.tsv.
#include "wsm/share_policy.hpp"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace wsm::runtime {
namespace guest_paths_detail {

// Splits on '/', drops empty segments, rejects "." and ".." segments and control characters, so a
// mapped path can never leave its share or change meaning. ':' and '\' are plain Linux name characters.
inline std::optional<std::vector<std::string>> segments(const std::string& rest) {
    std::vector<std::string> out;
    std::string part;
    const auto flush = [&]() -> bool {
        if (part.empty()) return true;
        if (part == "." || part == "..") return false;
        out.push_back(part);
        part.clear();
        return true;
    };
    for (const char ch : rest) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '/') { if (!flush()) return std::nullopt; continue; }
        if (c < 32 || c == 127) return std::nullopt;
        part += ch;
    }
    if (!flush()) return std::nullopt;
    return out;
}

} // namespace guest_paths_detail

// The message for a path outside every share (C1, C3; quincepath says the same; quince --path names
// itself as tool).
inline std::string not_shared_message(const std::string& path, const std::string& tool = "quincepath") {
    return tool + ": " + path + ": not in a shared folder";
}

// "name<TAB>host root" lines: the share table C2 installs as /usr/local/wsmac/shares for
// quincepath, and the tests' fixture. A share whose name or root would break a line is skipped
// (guest_setup_stdin then refuses the whole table).
inline std::string share_table(const std::vector<Share>& shares) {
    std::string out;
    for (const auto& s : shares)
        if (s.name.find_first_of("\t\n\r/") == std::string::npos && s.root.string().find_first_of("\n\r") == std::string::npos)
            out += s.name + "\t" + s.root.string() + "\n";
    return out;
}
inline std::vector<Share> parse_share_table(const std::string& text) {
    std::vector<Share> shares;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0 || tab + 1 == line.size()) continue;
        shares.push_back({line.substr(0, tab), std::filesystem::path(line.substr(tab + 1)), DriveAccess::ReadOnly});
    }
    return shares;
}

// An absolute host path inside a share -> /Volumes/<share name>/<rest>. nullopt: relative, ".",
// "..", control characters, or outside every share. The share match is P1's share_guest_path:
// by component, byte-exact, the deepest share root wins. Always the /Volumes form: quincepath -g
// gives /Users/wsm/Windows/<share>/<rest> instead when /Volumes/<share> is not C2's link (a real
// macOS volume of that name, L-215), which only the guest can see.
inline std::optional<std::string> host_to_guest(const std::vector<Share>& shares, const std::string& host_path) {
    if (host_path.empty() || host_path[0] != '/') return std::nullopt;
    const auto parts = guest_paths_detail::segments(host_path);
    if (!parts) return std::nullopt;
    std::string normal;
    for (const auto& part : *parts) normal += "/" + part;
    const std::string home = share_guest_path(shares, std::filesystem::path(normal.empty() ? "/" : normal));
    const std::string prefix = "$HOME/Windows/";
    if (home.compare(0, prefix.size(), prefix) != 0) return std::nullopt;
    return "/Volumes/" + home.substr(prefix.size());
}

// /Volumes/<name>/a, ~/Windows/<name>/a, /Users/wsm/Windows/<name>/a -> <share root>/a. The name
// must be a share's exact name (case too). Anything else -> nullopt. Share roots are used as given
// (trailing '/' trimmed): they are normal absolute paths (share_policy canonicalises them).
inline std::optional<std::string> guest_to_host(const std::vector<Share>& shares, const std::string& guest_path) {
    std::string rest;
    bool matched = false;
    for (const char* prefix : {"/Volumes/", "~/Windows/", "/Users/wsm/Windows/"}) {
        const std::string p(prefix);
        if (guest_path.compare(0, p.size(), p) == 0) { rest = guest_path.substr(p.size()); matched = true; break; }
    }
    if (!matched) return std::nullopt;
    const std::string name = rest.substr(0, rest.find('/'));
    const auto share = std::find_if(shares.begin(), shares.end(), [&](const Share& s) { return s.name == name; });
    if (name.empty() || share == shares.end()) return std::nullopt;
    const auto parts = guest_paths_detail::segments(rest.substr(name.size()));
    if (!parts) return std::nullopt;
    std::string host = share->root.string();
    if (host.empty()) return std::nullopt;
    while (host.size() > 1 && host.back() == '/') host.pop_back();
    for (const auto& part : *parts) host += (host.back() == '/' ? "" : "/") + part;
    return host;
}

} // namespace wsm::runtime
