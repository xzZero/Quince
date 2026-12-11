// P4 K1: keychain import and unlock. The stdin the host builds (passwords never in an argv, the
// file as base64), run_guest_script against the fake ssh.exe, and the real wsmac-keychain.sh under
// Git Bash with a stub "security" (tests/wsmac-keychain-tests.sh).
#include "wsm/guest_setup.hpp"
#include "wsm/keychain.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::string raw(std::istreambuf_iterator<char>(in), {}), text;
    for (char c : raw) if (c != '\r') text += c;
    return text;
}

bool throws(const std::function<void()>& f) {
    try { f(); } catch (const std::invalid_argument&) { return true; }
    return false;
}

} // namespace

int main() {
    CHECK(keychain_item_kind("a.p12") == KeychainItem::Identity && keychain_item_kind("C:\\x\\B.PFX") == KeychainItem::Identity);
    CHECK(keychain_item_kind("dev.mobileprovision") == KeychainItem::Profile && keychain_item_kind("m.ProvisionProfile") == KeychainItem::Profile);
    CHECK(!keychain_item_kind("a.cer") && !keychain_item_kind("p12"));
    CHECK(base64_encode("") == "" && base64_encode("f") == "Zg==" && base64_encode("fo") == "Zm8=" && base64_encode("foobar") == "Zm9vYmFy");

    const std::string script = slurp(WSMAC_KEYCHAIN_SCRIPT);
    CHECK(script.find("security -i") != std::string::npos);
    const std::string p12(3000, '\x01');
    const std::string in = keychain_stdin(script, KeychainItem::Identity, p12, "p12-secret", "kc-secret");
    CHECK(in.rfind("WSMAC_KC_MODE=identity\nWSMAC_KC_PASSWORD='kc-secret'\nWSMAC_P12_PASSWORD='p12-secret'\nwsmac_kc_file() {\n", 0) == 0);
    const std::string profile = keychain_stdin(script, KeychainItem::Profile, "x", "unused", "kc");
    CHECK(profile.substr(0, profile.size() - script.size()).find("WSMAC_P12_PASSWORD") == std::string::npos);
    CHECK(keychain_unlock_stdin(script, "kc'q").rfind("WSMAC_KC_MODE=unlock\nWSMAC_KC_PASSWORD='kc'\\''q'\n", 0) == 0);
    for (const char* bad : {"a\"b", "a\\b", "a\nb", "a\x01" "b"}) {
        CHECK(throws([&] { keychain_stdin(script, KeychainItem::Identity, "x", bad, "kc"); }));
        CHECK(throws([&] { keychain_stdin(script, KeychainItem::Identity, "x", "p", bad); }));
        CHECK(throws([&] { keychain_unlock_stdin(script, bad); }));
    }
    CHECK(throws([&] { keychain_stdin(script, KeychainItem::Profile, std::string(kKeychainFileMax + 1, 'x'), "", "kc"); }));
    CHECK(!throws([&] { keychain_stdin(script, KeychainItem::Profile, std::string(kKeychainFileMax, 'x'), "", "kc"); }));

    // keychain_stdin_only: through ssh, both passwords are on stdin and in no argument.
    const fs::path log = fs::temp_directory_path() / ("wsmac-keychain-" + std::to_string(GetCurrentProcessId()) + ".log");
    std::error_code ec;
    fs::remove(log, ec);
    _putenv_s("WSMAC_FAKE_SSH_LOG", log.string().c_str());
    _putenv_s("WSMAC_FAKE_SSH_RC", "0");
    const GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id", L"C:\\kh", 2322};
    CHECK(run_guest_script(g, in, 10000, [](const std::string&) {}) == 0);
    const std::string seen = slurp(log);
    const auto stdin_at = seen.find("--stdin--");
    CHECK(stdin_at != std::string::npos && seen.find("kc-secret") > stdin_at && seen.find("p12-secret") > stdin_at);
    fs::remove(log, ec);

#ifdef WSMAC_TEST_BASH
    // The script under Git Bash with a stub security: argv, stdin of security -i, temp files.
    const fs::path dir = fs::temp_directory_path() / ("wsmac-keychain-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(dir);
    std::ofstream(dir / "identity", std::ios::binary) << keychain_stdin(script, KeychainItem::Identity, "P12-BYTES", "p12-secret", "kc-secret");
    std::ofstream(dir / "profile", std::ios::binary) << keychain_stdin(script, KeychainItem::Profile, "PROFILE-BYTES", "", "kc-secret");
    std::ofstream(dir / "unlock", std::ios::binary) << keychain_unlock_stdin(script, "kc-secret");
    const std::wstring cmd = L"\"\"" + std::wstring(WSMAC_TEST_BASH) + L"\" \"" + std::wstring(WSMAC_KEYCHAIN_TESTS) + L"\" \"" +
                             dir.generic_wstring() + L"\"\"";
    const int rc = _wsystem(cmd.c_str());
    fs::remove_all(dir, ec);
    CHECK(rc == 0);
#else
    std::cout << "bash not configured: the script run is skipped\n";
#endif
    std::cout << "wsmac_keychain_tests passed\n";
    return 0;
}
