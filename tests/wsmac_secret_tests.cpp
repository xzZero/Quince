// 0600 secret files and the per-install API token (TD-01, Review Focus 1).
#include "wsm/api_token.hpp"
#include "wsm/secret_file.hpp"

#include <sys/stat.h>
#include <unistd.h>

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

namespace fs = std::filesystem;
using namespace wsm::core;

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static unsigned mode_of(const fs::path& p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0xFFFFu;
}

static int run(const fs::path& root) {
    auto p = root / "runtime/config/guest/secret";
    CHECK(write_secret_file(p, "hunter2-\xC3\xBC"));
    CHECK(mode_of(p) == 0600 && mode_of(p.parent_path()) == 0700);
    CHECK(*read_secret_file(p) == "hunter2-\xC3\xBC");
    CHECK(!read_secret_file(root / "missing"));
    { std::ofstream(root / "crlf", std::ios::binary) << "plain\r\n"; }
    ::chmod((root / "crlf").c_str(), 0600);
    CHECK(*read_secret_file(root / "crlf") == "plain");

    ::umask(0);                                                                            // secret_mode_umask0
    CHECK(write_secret_file(root / "u0", "x") && mode_of(root / "u0") == 0600);
    CHECK(write_secret_file(root / "u0dir/a/s", "x") && mode_of(root / "u0dir") == 0700 && mode_of(root / "u0dir/a") == 0700);
    ::umask(0277);   // mkdir gives 0500: every new level is still fchmodded to 0700
    CHECK(ensure_private_dir(root / "u7/a/b") && mode_of(root / "u7") == 0700 && mode_of(root / "u7/a") == 0700 &&
          mode_of(root / "u7/a/b") == 0700);
    ::umask(022);

    { std::ofstream(root / "target") << "orig"; }                                          // secret_symlink_not_followed
    CHECK(::symlink((root / "target").c_str(), (root / "link").c_str()) == 0);
    CHECK(!read_secret_file(root / "link"));
    CHECK(write_secret_file(root / "link", "new") && slurp(root / "target") == "orig");    // link replaced, target untouched
    CHECK(!fs::is_symlink(root / "link") && *read_secret_file(root / "link") == "new");

    CHECK(!read_secret_file("/etc/hostname"));                                             // secret_other_uid_refused
    CHECK(!ensure_private_dir("/etc"));
    CHECK(!read_secret_file(root));                                                        // not a regular file

    CHECK(::chmod(p.c_str(), 0644) == 0);                                                  // secret_loose_policy: Tighten
    CHECK(read_secret_file(p) && mode_of(p) == 0600);
    CHECK(::chmod(p.c_str(), 0640) == 0);                                                  //   ... Regenerate
    CHECK(!read_secret_file(p, SecretPolicy::Regenerate) && mode_of(p) == 0640);

    CHECK(create_secret_file_exclusive(root / "x", "a"));
    CHECK(!create_secret_file_exclusive(root / "x", "b") && errno == EEXIST);
    CHECK(*read_secret_file(root / "x") == "a" && mode_of(root / "x") == 0600);

    fs::create_directories(root / "wide");                                                 // secret_dir_checked
    CHECK(::chmod((root / "wide").c_str(), 0777) == 0);
    CHECK(write_secret_file(root / "wide/s", "x") && mode_of(root / "wide") == 0700);

    std::string hex;
    CHECK(random_hex(32, hex) && hex.size() == 64 && is_valid_api_token(hex));
    std::string hex2;
    CHECK(random_hex(32, hex2) && hex2 != hex);

    // No temp file is left behind by any of the writes above.
    for (const auto& e : fs::recursive_directory_iterator(root))
        CHECK(e.path().filename().string().find(".tmp-") == std::string::npos);

    const std::string r = root.string();
    CHECK(!read_api_token(r));                                                             // missing: never created by a reader
    CHECK(!fs::exists(api_token_path(r)));
    { std::ofstream(api_token_path(r)) << ""; }                                            // crash left an empty file
    auto t1 = load_or_create_api_token(r);
    CHECK(t1 && t1->size() == 64 && is_valid_api_token(*t1));
    CHECK(*load_or_create_api_token(r) == *t1);
    CHECK(*read_api_token(r) == *t1 && mode_of(api_token_path(r)) == 0600);
    CHECK(mode_of(root / "runtime/config") == 0700);
    CHECK(::chmod(api_token_path(r).c_str(), 0644) == 0);                                  // loose token: regenerated
    CHECK(!read_api_token(r));
    auto t2 = load_or_create_api_token(r);
    CHECK(t2 && *t2 != *t1 && mode_of(api_token_path(r)) == 0600);
    { std::ofstream(api_token_path(r), std::ios::trunc) << "short"; }                      // invalid: replaced
    auto t3 = load_or_create_api_token(r);
    CHECK(t3 && *t3 != *t2 && *read_api_token(r) == *t3);
    fs::remove(api_token_path(r));                                                         // missing: created exclusively
    auto t4 = load_or_create_api_token(r);
    CHECK(t4 && *read_api_token(r) == *t4);

    // secret_no_partial_read: a reader never sees a partial file.
    const auto q = root / "partial";
    const std::string full(64, 'a');
    std::atomic<bool> done{false};
    std::atomic<int> bad{0};
    std::thread reader([&] {
        while (!done) {
            auto v = read_secret_file(q);
            if (v && *v != full) ++bad;
        }
    });
    for (int i = 0; i < 200; ++i) {
        if (!create_secret_file_exclusive(q, full)) ++bad;
        fs::remove(q);
    }
    done = true;
    reader.join();
    CHECK(bad == 0);

    // Writers in one process never share a temporary file.
    const auto shared = root / "runtime" / "config" / "concurrent";
    std::atomic<int> failures{0};
    std::vector<std::thread> writers;
    for (int t = 0; t < 8; ++t)
        writers.emplace_back([&, t] {
            for (int i = 0; i < 25; ++i)
                if (!write_secret_file(shared, "value-" + std::to_string(t))) ++failures;
        });
    for (auto& w : writers) w.join();
    CHECK(failures == 0);
    CHECK(read_secret_file(shared)->rfind("value-", 0) == 0);
    for (const auto& e : fs::directory_iterator(shared.parent_path()))
        CHECK(e.path().filename().string().find("concurrent.tmp") == std::string::npos);
    return 0;
}

int main() {
    // temp_directory_path() is $TMPDIR (CTest sets it); the real token is never touched.
    const auto root = fs::temp_directory_path() / ("quince-secret-tests-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const int rc = run(root);
    ::umask(022);
    fs::remove_all(root, ec);
    if (rc == 0) std::cout << "wsmac_secret_tests passed\n";
    return rc;
}
