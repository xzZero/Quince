// DPAPI secret files and the per-install API token (TD-01).
#include "wsm/api_token.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/runtime_password.hpp"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace wsm::runtime {   // test seams in runtime_password.cpp, as in wsm_app_sync_tests
bool change_runtime_password_with_runner(const std::string&, const std::string&, std::string&,
                                         int (*)(const std::string&, const std::string&));
bool reconcile_runtime_password_with_runner(const std::string&, std::string&,
                                            int (*)(const std::string&, const std::string&));
}

static std::string slurp(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static int run(const std::filesystem::path& root) {
    auto p = root / "runtime/config/guest/secret";
    CHECK(wsm::core::write_secret_file(p, "hunter2-\xC3\xBC"));
    std::string raw = slurp(p);
    CHECK(raw.rfind("WSMACDPAPI1\n", 0) == 0 && raw.find("hunter2") == std::string::npos);
    bool legacy = true;
    CHECK(*wsm::core::read_secret_file(p, &legacy) == "hunter2-\xC3\xBC" && !legacy);
    CHECK(wsm::core::unprotect_secret(*wsm::core::protect_secret("x")) == "x");
    CHECK(!wsm::core::unprotect_secret("no magic"));
    { std::ofstream(p, std::ios::trunc) << "plain\r\n"; }
    CHECK(*wsm::core::read_secret_file(p, &legacy) == "plain" && legacy);
    { std::ofstream(p, std::ios::trunc | std::ios::binary) << "WSMACDPAPI1\ngarbage"; }
    CHECK(!wsm::core::read_secret_file(p));
    CHECK(!wsm::core::read_secret_file(root / "missing"));
    CHECK(!wsm::core::read_api_token(root.string()));                      // Review Focus 4: missing, never created
    CHECK(!std::filesystem::exists(wsm::core::api_token_path(root.string())));
    auto t1 = wsm::core::load_or_create_api_token(root.string());
    CHECK(t1 && t1->size() == 64 && t1->find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(*wsm::core::load_or_create_api_token(root.string()) == *t1);     // stable
    CHECK(*wsm::core::read_api_token(root.string()) == *t1);
    { std::ofstream(wsm::core::api_token_path(root.string()), std::ios::trunc) << std::string(64, 'a'); }  // P0-era plaintext
    CHECK(*wsm::core::load_or_create_api_token(root.string()) == std::string(64, 'a'));
    CHECK(slurp(wsm::core::api_token_path(root.string())).rfind("WSMACDPAPI1\n", 0) == 0);   // migrated
    { std::ofstream(wsm::core::api_token_path(root.string()), std::ios::trunc) << "short"; }
    CHECK(!wsm::core::read_api_token(root.string()));                      // invalid
    auto t2 = wsm::core::load_or_create_api_token(root.string());
    CHECK(t2 && t2->size() == 64 && *t2 != std::string(64, 'a'));         // replaced

    // E2 (TD-10): the runtime password at rest.
    const std::string r = root.string();
    const auto guest = root / "runtime" / "config" / "guest";
    std::filesystem::create_directories(guest);
    { std::ofstream(guest / "password", std::ios::binary) << "original123"; }   // P0-era plaintext
    std::string pw, err;
    CHECK(wsm::runtime::read_runtime_password(r, pw, err) && pw == "original123");
    CHECK(slurp(guest / "password").rfind("WSMACDPAPI1\n", 0) == 0);           // migrated
    CHECK(slurp(guest / "password").find("original123") == std::string::npos);
    CHECK(wsm::runtime::read_runtime_password(r, pw, err) && pw == "original123");
    const auto macos_ok = [](const std::string&, const std::string&) { return 0; };
    CHECK(wsm::runtime::change_runtime_password_with_runner(r, "new password 123", err, macos_ok));
    CHECK(slurp(guest / "password").find("new password 123") == std::string::npos);
    CHECK(wsm::runtime::read_runtime_password(r, pw, err) && pw == "new password 123");
    { std::ofstream(guest / "password.pending", std::ios::binary) << "pending pass 1"; }   // legacy pending
    CHECK(wsm::runtime::reconcile_runtime_password_with_runner(r, err, macos_ok));
    CHECK(!std::filesystem::exists(guest / "password.pending"));
    CHECK(slurp(guest / "password").find("pending pass 1") == std::string::npos);
    CHECK(wsm::runtime::read_runtime_password(r, pw, err) && pw == "pending pass 1");

    // Review item 12: writers in one process never share a temporary file.
    const auto shared = root / "runtime" / "config" / "concurrent";
    std::atomic<int> failures{0};
    std::vector<std::thread> writers;
    for (int t = 0; t < 8; ++t)
        writers.emplace_back([&, t] {
            for (int i = 0; i < 25; ++i)
                if (!wsm::core::write_secret_file(shared, "value-" + std::to_string(t))) ++failures;
        });
    for (auto& w : writers) w.join();
    CHECK(failures == 0);
    CHECK(wsm::core::read_secret_file(shared)->rfind("value-", 0) == 0);
    int leftovers = 0;
    for (const auto& e : std::filesystem::directory_iterator(shared.parent_path()))
        if (e.path().filename().wstring().find(L"concurrent.tmp") != std::wstring::npos) ++leftovers;
    CHECK(leftovers == 0);
    return 0;
}

int main() {
    const auto root = std::filesystem::temp_directory_path() / ("wsmac-secret-tests-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::remove_all(root);
    const int rc = run(root);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    if (rc == 0) std::cout << "wsmac_secret_tests passed\n";
    return rc;
}
