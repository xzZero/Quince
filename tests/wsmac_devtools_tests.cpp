// P4 D1's developer tools stdin and result parsing (moved from wsmac_guest_setup_tests by P1 G1;
// built by P2 I25 with devtools.hpp).
#include "wsm/devtools.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    // No consent, no "yes"; a quote never reaches the guest.
    const wsm::runtime::BrewPin pin{"1", "https://x/H.pkg", "abc", "T1"};
    const std::string yes = wsm::runtime::devtools_stdin("SCRIPT\n", pin, {{"https_proxy", "http://10.0.2.2:3128"}}, true);
    CHECK(yes.rfind("WSMAC_ACCEPT_LICENSE='yes'\nWSMAC_BREW_PKG_URL='https://x/H.pkg'\nWSMAC_BREW_PKG_SHA256='abc'\n"
                    "WSMAC_BREW_TEAM_ID='T1'\nexport https_proxy='http://10.0.2.2:3128'\nSCRIPT\n", 0) == 0);
    CHECK(wsm::runtime::devtools_stdin("S", pin, {}, false).find("WSMAC_ACCEPT_LICENSE") == std::string::npos);
    bool threw = false;
    try { wsm::runtime::devtools_stdin("S", pin, {{"http_proxy", "a'b"}}, true); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { wsm::runtime::devtools_stdin("S", pin, {{"bad name", "x"}}, true); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    const auto good = wsm::runtime::devtools_result(0, {"STAGE x", "DEVTOOLS clt=26.1.0 brew=7.0.20"});
    CHECK(good.ok && good.clt == "26.1.0" && good.brew == "7.0.20" && good.error.empty());
    const auto bad = wsm::runtime::devtools_result(4, {"STAGE x", "ERROR Homebrew's installer has the wrong SHA-256 (ab)."});
    CHECK(!bad.ok && bad.error == "Homebrew's installer has the wrong SHA-256 (ab).");
    CHECK(wsm::runtime::devtools_result(255, {}).error == "The developer tools install stopped (exit 255).");
    CHECK(!wsm::runtime::devtools_result(0, {"STAGE only"}).ok);
    // Security review I1: only the last ERROR and DEVTOOLS lines are kept, however much the guest prints.
    std::vector<std::string> kept;
    for (int i = 0; i < 10000; ++i) wsm::runtime::keep_devtools_line(kept, "noise " + std::to_string(i));
    for (int i = 0; i < 1000; ++i) wsm::runtime::keep_devtools_line(kept, "ERROR e" + std::to_string(i));
    wsm::runtime::keep_devtools_line(kept, "DEVTOOLS clt=26.1.0 brew=7.0.20");
    wsm::runtime::keep_devtools_line(kept, "STAGE late");
    CHECK(kept.size() == 2);
    const auto capped = wsm::runtime::devtools_result(4, kept);
    CHECK(!capped.ok && capped.error == "e999" && capped.clt == "26.1.0");
    CHECK(std::string(wsm::runtime::kBrewPin.team_id).size() == 10 && std::string(wsm::runtime::kBrewPin.sha256).size() == 64);
    std::cout << "wsmac_devtools_tests passed\n";
    return 0;
}
