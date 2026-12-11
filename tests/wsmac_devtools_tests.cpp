// P4 D1's developer tools stdin and result parsing (moved from wsmac_guest_setup_tests by P1 G1;
// built by P2 I25 with devtools.hpp; MacPorts from WSMac 0.2.0, L-405).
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
    // No consent, no "yes"; a quote never reaches the guest. One pkg per macOS major (L-405).
    const wsm::runtime::PortPin pin{"2", "T1", {{{"14", "https://x/14.pkg", "a14"}, {"15", "https://x/15.pkg", "a15"},
                                                 {"26", "https://x/26.pkg", "a26"}}}};
    const std::string yes = wsm::runtime::devtools_stdin("SCRIPT\n", pin, {{"https_proxy", "http://10.0.2.2:3128"}}, true);
    CHECK(yes.rfind("WSMAC_ACCEPT_LICENSE='yes'\nWSMAC_PORT_TEAM_ID='T1'\n"
                    "WSMAC_PORT_PKG_URL_14='https://x/14.pkg'\nWSMAC_PORT_PKG_SHA256_14='a14'\n"
                    "WSMAC_PORT_PKG_URL_15='https://x/15.pkg'\nWSMAC_PORT_PKG_SHA256_15='a15'\n"
                    "WSMAC_PORT_PKG_URL_26='https://x/26.pkg'\nWSMAC_PORT_PKG_SHA256_26='a26'\n"
                    "export https_proxy='http://10.0.2.2:3128'\nSCRIPT\n", 0) == 0);
    bool bad_major = false;   // the major becomes part of a variable name in the guest's sh
    try { wsm::runtime::devtools_stdin("S", {"2", "T1", {{{"1x", "u", "s"}, {"15", "u", "s"}, {"26", "u", "s"}}}}, {}, true); }
    catch (const std::invalid_argument&) { bad_major = true; }
    CHECK(bad_major);
    CHECK(wsm::runtime::devtools_stdin("S", pin, {}, false).find("WSMAC_ACCEPT_LICENSE") == std::string::npos);
    bool threw = false;
    try { wsm::runtime::devtools_stdin("S", pin, {{"http_proxy", "a'b"}}, true); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { wsm::runtime::devtools_stdin("S", pin, {{"bad name", "x"}}, true); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    const auto good = wsm::runtime::devtools_result(0, {"STAGE x", "DEVTOOLS clt=26.1.0 port=2.12.7"});
    CHECK(good.ok && good.clt == "26.1.0" && good.port == "2.12.7" && good.error.empty());
    const auto bad = wsm::runtime::devtools_result(4, {"STAGE x", "ERROR MacPorts' installer has the wrong SHA-256 (ab)."});
    CHECK(!bad.ok && bad.error == "MacPorts' installer has the wrong SHA-256 (ab).");
    CHECK(wsm::runtime::devtools_result(255, {}).error == "The developer tools install stopped (exit 255).");
    CHECK(!wsm::runtime::devtools_result(0, {"STAGE only"}).ok);
    // Security review I1: only the last ERROR and DEVTOOLS lines are kept, however much the guest prints.
    std::vector<std::string> kept;
    for (int i = 0; i < 10000; ++i) wsm::runtime::keep_devtools_line(kept, "noise " + std::to_string(i));
    for (int i = 0; i < 1000; ++i) wsm::runtime::keep_devtools_line(kept, "ERROR e" + std::to_string(i));
    wsm::runtime::keep_devtools_line(kept, "DEVTOOLS clt=26.1.0 port=2.12.7");
    wsm::runtime::keep_devtools_line(kept, "STAGE late");
    CHECK(kept.size() == 2);
    const auto capped = wsm::runtime::devtools_result(4, kept);
    CHECK(!capped.ok && capped.error == "e999" && capped.clt == "26.1.0");
    // The pin (0.2.0): MacPorts 2.12.7, one pkg per macOS major, signer team QTA3A3B7F3 (Joshua Root).
    const auto& mp = wsm::runtime::kPortPin;
    CHECK(std::string(mp.version) == "2.12.7" && std::string(mp.team_id) == "QTA3A3B7F3");
    const char* const names[] = {"14-Sonoma", "15-Sequoia", "26-Tahoe"};
    for (size_t i = 0; i < mp.pkgs.size(); ++i) {
        const std::string major = mp.pkgs[i].macos_major, url = mp.pkgs[i].url, sha = mp.pkgs[i].sha256;
        CHECK(major == std::string(names[i]).substr(0, 2));
        CHECK(url == std::string("https://github.com/macports/macports-base/releases/download/v2.12.7/MacPorts-2.12.7-") + names[i] + ".pkg");
        CHECK(sha.size() == 64 && sha.find_first_not_of("0123456789abcdef") == std::string::npos);
    }
    // One pin exactly (FW I-2): a changed hash is a reviewed change, never an accident.
    CHECK(std::string(mp.pkgs[2].sha256) == "588f14ccd3c6199559a070a80e6cddd6871721a08cc434775bf54378fd667910");
    // L-405: the job limit is 3 hours (the CLT alone took 69 min on a SATA HDD).
    static_assert(wsm::runtime::kDevtoolsTimeoutMs == 3ul * 60 * 60 * 1000);
    std::cout << "wsmac_devtools_tests passed\n";
    return 0;
}
