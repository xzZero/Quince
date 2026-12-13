// Guest helper deployment (P2 C2): the stdin the host sends to "sh -s", run_guest_setup and
// run_guest_script against the fake ssh, and the real guest setup script under sh with
// WSMAC_TEST_ROOT (stubs only: no sudo, no guest).
#include "wsm/guest_setup.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdlib>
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
const Shares kFirst = {{"Quince-share", "/home/u/Quince-share", RW}, {"data", "/home/u/data", RW}, {"proj b", "/home/u/Code/proj b", RW}, {".dot", "/srv/.dot", RW}};
const Shares kSecond = {{"Quince-share", "/home/u/Quince-share", RW}};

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
    // Passwordless sudo: on by default, off when asked.
    CHECK(in.find("WSMAC_PASSWORDLESS_SUDO='true'\n") != std::string::npos);
    CHECK(guest_setup_stdin(*files, kSecond, true, kToken, 17521, "v", {}, false, false).find("WSMAC_PASSWORDLESS_SUDO='false'\n") != std::string::npos);
    CHECK(in.rfind("WSMAC_SHARES='Quince-share\t/home/u/Quince-share\ndata\t/home/u/data\nproj b\t/home/u/Code/proj b\n.dot\t/srv/.dot\n'\n", 0) == 0);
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
    for (const char* bad : {"", ".", "..", "a/b", "a\tb", "a\nb"}) CHECK(rejected(*files, {{bad, "/srv/c", RW}}, kToken));
    CHECK(rejected(*files, {{"C", "/srv/a\nb", RW}}, kToken));   // a root that would break the table's lines
    CHECK(!wsm::runtime::load_guest_setup_files(""));   // no asset dir: no helpers
    CHECK(rejected(*files, kSecond, "x"));
    CHECK(rejected(*files, kSecond, kToken.substr(0, 31) + "'"));
    auto broken = *files;
    broken.wsmacpath += "\nWSMAC_PAYLOAD_END\n";   // would end the heredoc early
    CHECK(rejected(broken, kSecond, kToken));
    broken = *files;
    broken.sim += "\nWSMAC_PAYLOAD_END\n";
    CHECK(rejected(broken, kSecond, kToken));

    {   // A guest line is cut at kMaxGuestLine bytes; the rest of it is dropped, CR removed.
        const std::string chunk(4096, 'x');
        std::vector<std::string> got;
        wsm::runtime::GuestLines split([&](const std::string& l) { got.push_back(l); });
        split.feed("a\r\nb");
        split.feed("c\n");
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
    }

    // run_guest_setup: ssh -T <options> -- wsm@127.0.0.1 "/bin/sh -s", the text on stdin only.
    const fs::path base = fs::temp_directory_path() / ("wsmac-guest-setup-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const fs::path log = base / "fake-ssh.log";
    const fs::path kh = base / "known_hosts";
    { std::ofstream(kh) << "quince-guest ssh-ed25519 AAAA\n"; }   // pinned: no squat check
    setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
    setenv("WSMAC_FAKE_SSH_RC", "0", 1);
    const wsm::runtime::GuestSsh g{WSMAC_FAKE_SSH, base / "id", kh, 2322, {}};
    CHECK(wsm::runtime::run_guest_setup(g, in) == 0);
    const std::string seen = slurp(log);
    CHECK(seen.find("arg:-T\n") != std::string::npos && seen.find("arg:BatchMode=yes\n") != std::string::npos);
    CHECK(seen.find("arg:--\narg:wsm@127.0.0.1\narg:/bin/sh -s\n--stdin--\n" + in + "--end--\n") != std::string::npos);   // byte-exact
    CHECK(seen.find(kToken) > seen.find("--stdin--"));   // the fake logs argv first: the token is never in it
    setenv("WSMAC_FAKE_SSH_RC", "3", 1);
    CHECK(wsm::runtime::run_guest_setup(g, in) == 3);
    {   // run_guest_script: the same call, with each output line handed over without its CR.
        fs::remove(log, ec);
        setenv("WSMAC_FAKE_SSH_STDOUT", "STAGE a\r\nDEVTOOLS clt=1 port=2", 1);
        std::vector<std::string> lines;
        CHECK(wsm::runtime::run_guest_script(g, "SCRIPT\n", 10000, [&](const std::string& l) { lines.push_back(l); }) == 3);
        CHECK((lines == std::vector<std::string>{"STAGE a", "DEVTOOLS clt=1 port=2"}));
        CHECK(slurp(log).find("arg:/bin/sh -s\n--stdin--\nSCRIPT\n--end--\n") != std::string::npos);
        // stderr lines reach on_line too.
        unsetenv("WSMAC_FAKE_SSH_STDOUT");
        setenv("WSMAC_FAKE_SSH_STDERR", "warn\n", 1);
        lines.clear();
        CHECK(wsm::runtime::run_guest_script(g, "S\n", 10000, [&](const std::string& l) { lines.push_back(l); }) == 3);
        CHECK((lines == std::vector<std::string>{"warn"}));
        unsetenv("WSMAC_FAKE_SSH_STDERR");
    }
    {   // A guest that never ends: -1 once timeout_ms has passed, well within 6 s.
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "60000", 1);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(wsm::runtime::run_guest_setup(g, in, 300) == -1);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(6));
        // L-405: run_guest_script's timeout is kGuestScriptTimedOut (258), which no ssh exit code can be.
        CHECK(wsm::runtime::run_guest_script(g, "SCRIPT\n", 300, [](const std::string&) {}) == wsm::runtime::kGuestScriptTimedOut);
        static_assert(wsm::runtime::kGuestScriptTimedOut == 258);
        unsetenv("WSMAC_FAKE_SSH_SLEEP_MS");
    }
    unsetenv("WSMAC_FAKE_SSH_LOG");

    // The script itself, twice (Quince-share data, then Quince-share without the shims on PATH), under sh (dash here).
    std::ofstream(base / "first", std::ios::binary) << in;
    std::ofstream(base / "second", std::ios::binary) << guest_setup_stdin(*files, kSecond, false, kToken, 17521, "v-test");
    // Paths from the build and the test's own temp dir: no quote in them.
    const std::string cmd = std::string("'") + QUINCE_TEST_BASH + "' '" + WSMAC_SETUP_TESTS + "' '" + (base / "first").string() +
                            "' '" + (base / "second").string() + "'";
    const int rc = std::system(cmd.c_str());
    fs::remove_all(base, ec);
    CHECK(rc == 0);
    std::cout << "wsmac_guest_setup_tests passed\n";
    return 0;
}
