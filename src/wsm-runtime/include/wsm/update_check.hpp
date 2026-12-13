#pragma once
// Auto-update (0.3.0): version order and the pick of a newer release from GitHub's release list
// (GET https://api.github.com/repos/xzZero/Quince/releases). Pure: quinced fetches, the AppRun `update`
// verb installs. Every URL is built from the version; nothing in the release JSON names a host.
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace wsm::runtime {

// Semver order with pre-releases (0.2.0-beta.3 < 0.2.0 < 0.2.1). A malformed version (anything but
// MAJOR.MINOR.PATCH[-pre] with pre in [0-9A-Za-z.-]) is lower than every valid one; two malformed are equal.
int compare_versions(std::string_view a, std::string_view b);

// True for a version compare_versions accepts: also the rule that keeps it safe inside a URL and a path.
bool is_valid_version(std::string_view v);

struct UpdateInfo {
    std::string version;
    bool is_signed = false;   // the release has an asset named exactly SHA256SUMS-<ver>.txt.asc
    std::string page_url;     // https://github.com/xzZero/Quince/releases/tag/v<ver>
};

// The highest non-draft release above current; nullopt when none. Without prerelease, a release GitHub flags as a
// pre-release and a version with a pre-release part (-rc.1, -beta.2) are both skipped.
std::optional<UpdateInfo> pick_update(const nlohmann::json& releases, std::string_view current, bool prerelease);

// https://github.com/xzZero/Quince/releases/download/v<version>/<file>
std::string asset_url(std::string_view version, std::string_view file);

} // namespace wsm::runtime
