// Updater (TD-21, TD-38, TD-19): release tags and the feed parsed from fixtures; GitHub is
// never contacted.
#include "wsm/updater.hpp"

#include <windows.h>
#include <aclapi.h>

#include <filesystem>
#include <fstream>

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace {
std::string feed(const std::string& tag, const std::string& asset_name, const std::string& digest) {
    return R"({"tag_name":")" + tag + R"(","assets":[{"url":"https://api.github.com/x","name":"notes.txt","size":3,
        "browser_download_url":"https://github.com/xzZero/WSMac/releases/download/v0.2.0/notes.txt"},
        {"name":")" + asset_name + R"(","size":12345,"digest":")" + digest + R"(",
        "browser_download_url":"https://github.com/xzZero/WSMac/releases/download/v0.2.0/)" + asset_name + R"("}]})";
}
} // namespace

int main() {
    using wsm::runtime::parse_release;
    using wsm::runtime::valid_release_tag;
    const std::string hex64(64, 'a');
    CHECK(valid_release_tag("v0.2.0") && valid_release_tag("10.20.300") && valid_release_tag("v123456.0.1"));
    CHECK(!valid_release_tag("1.2.3 & calc") && !valid_release_tag("v1.2") && !valid_release_tag("..\\x"));
    CHECK(!valid_release_tag("1.2.3.4") && !valid_release_tag("") && !valid_release_tag("v1.2.3-rc1"));
    CHECK(!valid_release_tag("1234567.0.0") && !valid_release_tag("V1.2.3") && !valid_release_tag("1..3"));

    std::string error;
    auto r = parse_release(feed("v0.2.0", "WSMac-Setup-0.2.0.exe", "sha256:" + hex64), error);
    CHECK(r && r->version == "0.2.0" && r->installer_size == 12345 && r->installer_sha256 == hex64);
    CHECK(r->installer_url == "https://github.com/xzZero/WSMac/releases/download/v0.2.0/WSMac-Setup-0.2.0.exe");
    for (const char* bad : {"1.2.3 & calc", "v1.2", "..\\\\x", "1.2.3.4"}) {
        error.clear();
        CHECK(!parse_release(feed(bad, "WSMac-Setup-0.2.0.exe", ""), error) && error == "The update feed returned an invalid version.");
    }
    r = parse_release(feed("v0.2.0", "WSM-Setup-0.2.0.exe", ""), error);
    CHECK(r && r->installer_url.empty());                                        // WSM's installer: ignored
    r = parse_release(feed("v0.2.0", "WSMac-Setup-0.1.9.exe", ""), error);
    CHECK(r && r->installer_url.empty());                                        // another version's installer
    r = parse_release(feed("v0.2.0", "WSMac-Setup-0.2.0.exe", "sha256:" + std::string(63, 'a')), error);
    CHECK(r && !r->installer_url.empty() && r->installer_sha256.empty());        // short digest ignored
    r = parse_release(feed("v0.2.0", "WSMac-Setup-0.2.0.exe", "sha256:" + std::string(64, 'g')), error);
    CHECK(r && r->installer_sha256.empty());                                     // not hex
    const std::string elsewhere = R"({"tag_name":"v0.2.0","assets":[{"name":"WSMac-Setup-0.2.0.exe","size":1,
        "browser_download_url":"https://evil.example/WSMac-Setup-0.2.0.exe"}]})";
    r = parse_release(elsewhere, error);
    CHECK(r && r->installer_url.empty());                                        // only github.com downloads
    error.clear();
    CHECK(!parse_release("{not json", error) && !error.empty());                // malformed: no throw
    CHECK(!parse_release(R"({"tag_name":7})", error));
    CHECK(!parse_release(R"([1,2])", error));
    r = parse_release(R"({"tag_name":"v0.2.0","assets":"none"})", error);
    CHECK(r && r->installer_url.empty());

    // Review item 3 (latent: the updater stays disabled).
    // Downloads only from WSMac's own release assets.
    const std::string other_repo = R"({"tag_name":"v0.2.0","assets":[{"name":"WSMac-Setup-0.2.0.exe","size":1,
        "browser_download_url":"https://github.com/someone/WSMac/releases/download/v0.2.0/WSMac-Setup-0.2.0.exe"}]})";
    r = parse_release(other_repo, error);
    CHECK(r && r->installer_url.empty());
    CHECK(wsm::runtime::update_can_install(*parse_release(feed("v0.2.0", "WSMac-Setup-0.2.0.exe", "sha256:" + hex64), error)));
    CHECK(!wsm::runtime::update_can_install(*parse_release(feed("v0.2.0", "WSMac-Setup-0.2.0.exe", ""), error)));   // digest required
    // A private download folder: this account only, no inherited permissions.
    const auto dir = wsm::runtime::make_private_update_dir(error);
    CHECK(!dir.empty() && std::filesystem::is_directory(dir));
    {
        PSECURITY_DESCRIPTOR sd = nullptr;
        PACL dacl = nullptr;
        CHECK(GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) == ERROR_SUCCESS);
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        CHECK(GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED));
        CHECK(dacl && dacl->AceCount == 1);
        LocalFree(sd);
    }
    CHECK(wsm::runtime::make_private_update_dir(error) != dir);                  // random each time
    // Authenticode, pinned to a publisher; an unset publisher fails closed.
    const auto unsigned_file = dir / "WSMac-Setup-0.2.0.exe";
    { std::ofstream(unsigned_file, std::ios::binary) << "MZ not really"; }
    HANDLE h = CreateFileW(unsigned_file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    std::wstring signer;
    error.clear();
    CHECK(!wsm::runtime::verify_installer_signature(h, L"", &signer, error) && error.find("publisher") != std::string::npos);
    CHECK(!wsm::runtime::verify_installer_signature(h, L"Anyone", &signer, error));    // not signed
    std::string hex;
    CHECK(wsm::runtime::sha256_handle(h, hex) && hex.size() == 64);
    HANDLE writer = CreateFileW(unsigned_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(writer == INVALID_HANDLE_VALUE);                                       // the open handle denies writers
    CloseHandle(h);
    const auto cmake = std::filesystem::path(L"H:\\Tools\\CMake\\bin\\cmake.exe");   // an Authenticode-signed file, if present
    HANDLE s = CreateFileW(cmake.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (s != INVALID_HANDLE_VALUE) {
        signer.clear();
        const bool any = wsm::runtime::verify_installer_signature(s, L"no such publisher", &signer, error);
        CHECK(!any && !signer.empty());                                           // signed, but not by the pinned publisher
        CHECK(wsm::runtime::verify_installer_signature(s, signer, nullptr, error));
        CloseHandle(s);
    } else {
        std::cout << "note: no signed sample file; the positive signature check was not exercised\n";
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::cout << "wsmac_updater_tests passed\n";
    return 0;
}
