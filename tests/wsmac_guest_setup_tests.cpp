// Guest helper deployment (P2 C2): the stdin the host sends to "sh -s", run_guest_setup against the
// fake ssh.exe, and the real guest setup script under Git Bash sh with WSMAC_TEST_ROOT (stubs only:
// no sudo, no guest).
#include "wsm/devtools.hpp"
#include "wsm/guest_paths.hpp"
#include "wsm/guest_setup.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using wsm::runtime::guest_setup_stdin;

namespace {

const std::string kToken = "0123456789abcdef0123456789abcdef";
using Shares = std::vector<wsm::runtime::Share>;
const auto RW = wsm::runtime::DriveAccess::ReadWrite;
const Shares kFirst = {{"C", L"C:\\", RW}, {"D", L"D:\\", RW}, {"proj b", L"H:\\Code\\proj b", RW}, {".dot", L"E:\\.dot", RW}};
const Shares kSecond = {{"C", L"C:\\", RW}};

bool rejected(const wsm::runtime::GuestSetupFiles& f, const Shares& shares, const std::string& token) {
    try { guest_setup_stdin(f, shares, true, token, 17521, "v"); } catch (const std::invalid_argument&) { return true; }
    return false;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

} // namespace

int main() {
    const auto files = wsm::runtime::load_guest_setup_files(fs::path(WSMAC_AGENT_DIR));
    CHECK(files.has_value());
    CHECK(files->setup.find("wsmac-guest-setup") != std::string::npos && files->plist.find("com.wsmac.boot") != std::string::npos);

    // Variables first (the share table as wsmacpath reads it), then the payloads, then the script.
    const auto proxy = wsm::runtime::parse_host_proxy("127.0.0.1:3128", "*.corp;<local>;10.*", "");
    const std::string in = guest_setup_stdin(*files, kFirst, true, kToken, 17521, "v-test", proxy, true);
    // P4 E3: Git credential sharing on (the first run) and off by default (the second).
    CHECK(in.find("WSMAC_GIT_CREDENTIALS='true'\n") != std::string::npos && in.find("wsmac_payload_git_credential() {") != std::string::npos);
    CHECK(guest_setup_stdin(*files, kSecond, true, kToken, 17521, "v").find("WSMAC_GIT_CREDENTIALS='false'\n") != std::string::npos);
    CHECK(in.rfind("WSMAC_SHARES='" + wsm::runtime::share_table(kFirst) + "'\n", 0) == 0);
    // The host proxy (loopback as 10.0.2.2); with none, every proxy variable is empty.
    // The bypass list always starts with 10.0.2.2, so the share URL and its token skip the proxy (A2-7 M1).
    CHECK(in.find("WSMAC_PROXY_HTTP='10.0.2.2:3128'\nWSMAC_PROXY_HTTPS='10.0.2.2:3128'\nWSMAC_PROXY_BYPASS='10.0.2.2,*.corp,10.*'\n"
                  "WSMAC_PROXY_PAC=''\n") != std::string::npos);
    CHECK(guest_setup_stdin(*files, kSecond, true, kToken, 17521, "v").find(
              "WSMAC_PROXY_HTTP=''\nWSMAC_PROXY_HTTPS=''\nWSMAC_PROXY_BYPASS=''\nWSMAC_PROXY_PAC=''\n") != std::string::npos);
    CHECK(in.find("WSMAC_TOKEN='" + kToken + "'\n") != std::string::npos);
    CHECK(in.find("WSMAC_API_PORT='17521'\n") != std::string::npos && in.find("WSMAC_APPEND_PATH='true'\n") != std::string::npos);
    CHECK(in.find("wsmac_payload_interop() {") != std::string::npos);
    // P7-A: the iOS Simulator helper rides along as /usr/local/wsmac/bin/wsmac-sim.
    CHECK(in.find("wsmac_payload_sim() {\ncat <<'WSMAC_PAYLOAD_END'\n#!/bin/sh\n# wsmac-sim (P7)") != std::string::npos);
    CHECK(in.find(files->setup) != std::string::npos && in.find(files->setup) > in.find("wsmac_payload_plist() {"));
    CHECK(guest_setup_stdin(*files, {}, false, kToken, 17521, "v").rfind("WSMAC_SHARES=''\nWSMAC_APPEND_PATH='false'\n", 0) == 0);

    // Bad input never reaches the guest: share names are one plain path segment.
    for (const char* bad : {"", ".", "..", "a/b", "a\tb", "a\nb"}) CHECK(rejected(*files, {{bad, L"C:\\", RW}}, kToken));
    CHECK(rejected(*files, kSecond, "x"));
    CHECK(rejected(*files, kSecond, kToken.substr(0, 31) + "'"));
    auto broken = *files;
    broken.wsmacpath += "\nWSMAC_PAYLOAD_END\n";   // would end the heredoc early
    CHECK(rejected(broken, kSecond, kToken));
    broken = *files;
    broken.sim += "\nWSMAC_PAYLOAD_END\n";
    CHECK(rejected(broken, kSecond, kToken));

    {   // P4 D1: the developer tools stdin. No consent, no "yes"; a quote never reaches the guest.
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
        // ...and a guest line is cut at kMaxGuestLine bytes; the rest of it is dropped, CR removed.
        std::vector<std::string> got;
        wsm::runtime::GuestLines split([&](const std::string& l) { got.push_back(l); });
        split.feed("a\r\nb");
        split.feed("c\n");
        const std::string chunk(4096, 'x');
        for (int i = 0; i < 64; ++i) split.feed(chunk);   // 256 KiB, no newline
        split.feed("\nlast\r");
        split.finish();
        CHECK(got.size() == 4 && got[0] == "a" && got[1] == "bc" && got[3] == "last");
        CHECK(got[2].size() == wsm::runtime::kMaxGuestLine && got[2].find_first_not_of('x') == std::string::npos);
        got.clear();
        split.feed("\r");
        split.finish();
        CHECK(got.empty());   // a lone CR at the end is no line
        // Security review DI1: whole guest output the window streamer keeps stops at kMaxGuestOutput.
        std::string kept_out;
        for (int i = 0; i < 1024; ++i) CHECK(wsm::runtime::append_guest_output(kept_out, chunk));   // 4 MiB fits
        CHECK(kept_out.size() == wsm::runtime::kMaxGuestOutput);
        CHECK(!wsm::runtime::append_guest_output(kept_out, "y") && kept_out.size() == wsm::runtime::kMaxGuestOutput);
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
    }

    // run_guest_setup: ssh -T <options> -- wsm@127.0.0.1 "/bin/sh -s", the text on stdin only.
    const fs::path log = fs::temp_directory_path() / ("wsmac-guest-setup-" + std::to_string(GetCurrentProcessId()) + ".log");
    std::error_code ec;
    fs::remove(log, ec);
    _putenv_s("WSMAC_FAKE_SSH_LOG", log.string().c_str());
    _putenv_s("WSMAC_FAKE_SSH_RC", "0");
    const wsm::runtime::GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id", L"C:\\kh", 2322};
    CHECK(wsm::runtime::run_guest_setup(g, in) == 0);
    const std::string seen = slurp(log);
    CHECK(seen.find("arg:-T\n") != std::string::npos && seen.find("arg:BatchMode=yes\n") != std::string::npos);
    CHECK(seen.find("arg:--\narg:wsm@127.0.0.1\narg:/bin/sh -s\n--stdin--\n" + in + "--end--\n") != std::string::npos);
    CHECK(seen.find(kToken) > seen.find("--stdin--"));   // the fake logs argv first: the token is never in it
    _putenv_s("WSMAC_FAKE_SSH_RC", "3");
    CHECK(wsm::runtime::run_guest_setup(g, in) == 3);
    {   // run_guest_script: the same call, with each stdout line handed over without its CR.
        fs::remove(log, ec);
        _putenv_s("WSMAC_FAKE_SSH_STDOUT", "STAGE a\nDEVTOOLS clt=1 port=2");
        std::vector<std::string> lines;
        CHECK(wsm::runtime::run_guest_script(g, "SCRIPT\n", 10000, [&](const std::string& l) { lines.push_back(l); }) == 3);
        CHECK((lines == std::vector<std::string>{"STAGE a", "DEVTOOLS clt=1 port=2"}));
        CHECK(slurp(log).find("arg:/bin/sh -s\n--stdin--\nSCRIPT\n--end--\n") != std::string::npos);
        _putenv_s("WSMAC_FAKE_SSH_STDOUT", "");
        // L-405: the watchdog's kill gives kGuestScriptTimedOut, which no ssh exit code can be.
        _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "5000");
        CHECK(wsm::runtime::run_guest_script(g, "SCRIPT\n", 300, [](const std::string&) {}) == wsm::runtime::kGuestScriptTimedOut);
        _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "");
        static_assert(wsm::runtime::kGuestScriptTimedOut > 255);
    }
    fs::remove(log, ec);

#ifdef WSMAC_TEST_BASH
    // The script itself, twice (C D, then C without the shims on PATH), under Git Bash sh.
    const fs::path dir = fs::temp_directory_path() / ("wsmac-guest-setup-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    std::ofstream(dir / "first", std::ios::binary) << in;
    std::ofstream(dir / "second", std::ios::binary) << guest_setup_stdin(*files, kSecond, false, kToken, 17521, "v-test");
    const std::wstring cmd = L"\"\"" + std::wstring(WSMAC_TEST_BASH) + L"\" \"" + std::wstring(WSMAC_SETUP_TESTS) + L"\" \"" +
                             (dir / "first").generic_wstring() + L"\" \"" + (dir / "second").generic_wstring() + L"\"\"";
    const int rc = _wsystem(cmd.c_str());
    fs::remove_all(dir, ec);
    CHECK(rc == 0);
#else
    std::cout << "bash not configured: the script run is skipped\n";
#endif
    std::cout << "wsmac_guest_setup_tests passed\n";
    return 0;
}
