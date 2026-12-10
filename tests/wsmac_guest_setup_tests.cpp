// Guest helper deployment (P2 C2): the stdin the host sends to "sh -s", run_guest_setup against the
// fake ssh.exe, and the real guest setup script under Git Bash sh with WSMAC_TEST_ROOT (stubs only:
// no sudo, no guest).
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
    const std::string in = guest_setup_stdin(*files, kFirst, true, kToken, 17521, "v-test", proxy);
    CHECK(in.rfind("WSMAC_SHARES='" + wsm::runtime::share_table(kFirst) + "'\n", 0) == 0);
    // The host proxy (loopback as 10.0.2.2); with none, every proxy variable is empty.
    CHECK(in.find("WSMAC_PROXY_HTTP='10.0.2.2:3128'\nWSMAC_PROXY_HTTPS='10.0.2.2:3128'\nWSMAC_PROXY_BYPASS='*.corp,10.*'\n"
                  "WSMAC_PROXY_PAC=''\n") != std::string::npos);
    CHECK(guest_setup_stdin(*files, kSecond, true, kToken, 17521, "v").find(
              "WSMAC_PROXY_HTTP=''\nWSMAC_PROXY_HTTPS=''\nWSMAC_PROXY_BYPASS=''\nWSMAC_PROXY_PAC=''\n") != std::string::npos);
    CHECK(in.find("WSMAC_TOKEN='" + kToken + "'\n") != std::string::npos);
    CHECK(in.find("WSMAC_API_PORT='17521'\n") != std::string::npos && in.find("WSMAC_APPEND_PATH='true'\n") != std::string::npos);
    CHECK(in.find("wsmac_payload_interop() {") != std::string::npos);
    CHECK(in.find(files->setup) != std::string::npos && in.find(files->setup) > in.find("wsmac_payload_plist() {"));
    CHECK(guest_setup_stdin(*files, {}, false, kToken, 17521, "v").rfind("WSMAC_SHARES=''\nWSMAC_APPEND_PATH='false'\n", 0) == 0);

    // Bad input never reaches the guest: share names are one plain path segment.
    for (const char* bad : {"", ".", "..", "a/b", "a\tb", "a\nb"}) CHECK(rejected(*files, {{bad, L"C:\\", RW}}, kToken));
    CHECK(rejected(*files, kSecond, "x"));
    CHECK(rejected(*files, kSecond, kToken.substr(0, 31) + "'"));
    auto broken = *files;
    broken.wsmacpath += "\nWSMAC_PAYLOAD_END\n";   // would end the heredoc early
    CHECK(rejected(broken, kSecond, kToken));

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
