#include "wsmac/cli.hpp"

#include "wsm/guest_paths.hpp"

#include <filesystem>

namespace wsmac {

// realpath of an absolute host path inside a share (share roots also after realpath, so a share
// root that is a link still matches and a link out of a share never maps) -> its guest path.
std::optional<std::string> map_host_path(const std::string& host, const std::vector<wsm::runtime::Share>& shares) {
    if (host.empty() || host[0] != '/') return std::nullopt;
    std::error_code ec;
    const auto real = std::filesystem::canonical(host, ec);
    if (ec) return std::nullopt;
    std::vector<wsm::runtime::Share> real_shares = shares;
    for (auto& s : real_shares) {
        std::error_code rec;
        if (auto r = std::filesystem::canonical(s.root, rec); !rec) s.root = r;
    }
    return wsm::runtime::host_to_guest(real_shares, real.string());
}

std::string resolve_guest_cwd(const Options& o, const std::string& host_cwd, const std::vector<wsm::runtime::Share>& shares,
                              std::ostream& notice) {
    const std::string& dir = o.cd ? *o.cd : host_cwd;
    if (o.cd && (*o.cd == "~" || o.cd->compare(0, 2, "~/") == 0)) return *o.cd;   // the guest home (L-223)
    if (!dir.empty() && dir.front() == '/') {
        if (const auto guest = map_host_path(dir, shares)) return *guest;
        if (o.cd) return *o.cd;   // not a shared host folder: a guest path, used as is
    }
    // An empty host_cwd: the current folder was deleted, so it has no path to name.
    notice << "quince: " << (dir.empty() && !o.cd ? "the current folder" : dir) << " is not in a shared folder; starting in ~\n";
    return "~";
}

} // namespace wsmac
