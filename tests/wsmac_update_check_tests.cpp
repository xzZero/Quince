// Auto-update (0.3.0) Task 1: version order and the release pick from GitHub's release JSON.
#include "wsm/update_check.hpp"

#include <nlohmann/json.hpp>

#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using nlohmann::json;
using wsm::runtime::asset_url;
using wsm::runtime::compare_versions;
using wsm::runtime::pick_update;

namespace {

json release(const std::string& ver, bool prerelease = false, bool draft = false, bool with_asc = true) {
    json assets = json::array({{{"name", "Quince-" + ver + "-x86_64.AppImage"}}, {{"name", "SHA256SUMS-" + ver + ".txt"}}});
    if (with_asc) assets.push_back({{"name", "SHA256SUMS-" + ver + ".txt.asc"}});
    return {{"tag_name", "v" + ver}, {"prerelease", prerelease}, {"draft", draft}, {"assets", assets}};
}

int compare_orders_prereleases() {
    CHECK(compare_versions("0.2.0-beta.3", "0.2.0") < 0);
    CHECK(compare_versions("0.2.0", "0.2.1") < 0);
    CHECK(compare_versions("0.2.0", "0.2.0") == 0);
    CHECK(compare_versions("x", "0.1.0") < 0);
    CHECK(compare_versions("0.1.0", "x") > 0);
    CHECK(compare_versions("0.2.0-beta.3", "0.2.0-beta.10") < 0);   // numeric identifiers compare as numbers
    CHECK(compare_versions("0.2.0-beta.3", "0.2.0-rc.1") < 0);
    CHECK(compare_versions("0.10.0", "0.9.9") > 0);
    CHECK(compare_versions("1.2", "1.2.0") < 0);          // not three numbers: malformed, lowest
    CHECK(compare_versions("1.2.0junk", "0.0.1") < 0);
    return 0;
}

int pick_skips_draft_and_older() {
    const json rel = json::array({release("0.4.0", false, true), release("0.2.0"), release("0.1.0"), release("0.3.0")});
    const auto u = pick_update(rel, "0.2.0", false);
    CHECK(u && u->version == "0.3.0");                 // the draft 0.4.0 is skipped
    CHECK(!pick_update(rel, "0.3.0", false));          // same version: not available
    CHECK(!pick_update(rel, "0.5.0", false));          // a pulled release leaves only older ones: never offered
    CHECK(!pick_update(json::array(), "0.2.0", false));
    CHECK(!pick_update(json::object(), "0.2.0", false));   // not an array: nothing
    CHECK(!pick_update(json::array({{{"tag_name", 7}}, "x", release("../x")}), "0.1.0", false));   // junk skipped
    return 0;
}

int pick_prerelease_only_when_asked() {
    const json rel = json::array({release("0.3.0-beta.1", true), release("0.2.1")});
    CHECK(pick_update(rel, "0.2.0", false)->version == "0.2.1");
    CHECK(pick_update(rel, "0.2.0", true)->version == "0.3.0-beta.1");
    CHECK(!pick_update(json::array({release("0.3.0-beta.1", true)}), "0.2.0", false));
    // A pre-release version published without GitHub's pre-release flag stays off the stable channel.
    CHECK(pick_update(json::array({release("0.4.0-rc.1", false), release("0.3.1")}), "0.2.0", false)->version == "0.3.1");
    CHECK(!pick_update(json::array({release("0.4.0-rc.1", false)}), "0.2.0", false));
    CHECK(pick_update(json::array({release("0.4.0-rc.1", false)}), "0.2.0", true)->version == "0.4.0-rc.1");
    return 0;
}

int pick_signed_flag() {
    CHECK(pick_update(json::array({release("0.3.0")}), "0.2.0", false)->is_signed);
    CHECK(!pick_update(json::array({release("0.3.0", false, false, false)}), "0.2.0", false)->is_signed);
    // Only the exact name counts.
    json r = release("0.3.0", false, false, false);
    r["assets"].push_back({{"name", "SHA256SUMS-0.2.0.txt.asc"}});
    r["assets"].push_back({{"name", "x/SHA256SUMS-0.3.0.txt.asc"}});
    CHECK(!pick_update(json::array({r}), "0.2.0", false)->is_signed);
    return 0;
}

int pick_ignores_foreign_urls() {
    json r = release("0.3.0");
    r["html_url"] = "https://evil.example/releases/v0.3.0";
    for (auto& a : r["assets"]) a["browser_download_url"] = "https://evil.example/" + a["name"].get<std::string>();
    const auto u = pick_update(json::array({r}), "0.2.0", false);
    CHECK(u && u->page_url == "https://github.com/xzZero/Quince/releases/tag/v0.3.0");
    CHECK(asset_url(u->version, "SHA256SUMS-0.3.0.txt") ==
          "https://github.com/xzZero/Quince/releases/download/v0.3.0/SHA256SUMS-0.3.0.txt");
    return 0;
}

} // namespace

int main() {
    int failed = 0;
    for (auto t : {compare_orders_prereleases, pick_skips_draft_and_older, pick_prerelease_only_when_asked, pick_signed_flag,
                   pick_ignores_foreign_urls})
        failed += t();
    if (failed == 0) std::cout << "wsmac_update_check_tests: all passed\n";
    return failed ? 1 : 0;
}
