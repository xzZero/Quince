// Log rotation (TD-42): provision.log and runtime.log stay bounded.
#include "wsm/log_file.hpp"

#include <sys/stat.h>
#include <unistd.h>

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

namespace fs = std::filesystem;

int main() {
    const fs::path base = fs::temp_directory_path() / ("wsmac-log-tests-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path file = base / "missing-dir" / "provision.log";   // parent made on demand
    const std::string line(30, 'x');
    for (int i = 0; i < 4; ++i) wsm::runtime::append_log(file, line, 100);
    CHECK(fs::file_size(file) == 30);                                  // rotated before the 4th append
    CHECK(fs::file_size(fs::path(file.string() + ".1")) == 90);
    struct stat st{};
    CHECK(::stat(file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);   // new logs are private
    CHECK(::stat(file.parent_path().c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    int rotated = 0;
    for (const auto& e : fs::directory_iterator(file.parent_path())) rotated += e.path().extension() == ".1";
    CHECK(rotated == 1);
    { std::ofstream(fs::path(file.string() + ".1"), std::ios::trunc) << "old"; }
    for (int i = 0; i < 3; ++i) wsm::runtime::append_log(file, line, 100);   // 60, 90, then rotate again
    CHECK(fs::file_size(file) == 30 && fs::file_size(fs::path(file.string() + ".1")) == 90);   // the old .1 is replaced
    wsm::runtime::append_log(file, std::string(150, 'y'), 100);               // longer than the limit: still kept whole
    CHECK(fs::file_size(file) == 150 && fs::file_size(fs::path(file.string() + ".1")) == 30);
    fs::remove_all(base, ec);
    std::cout << "wsmac_log_rotation_tests passed\n";
    return 0;
}
