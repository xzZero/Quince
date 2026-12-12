#include "wsm/runtime_storage.hpp"
#include <system_error>
#include <fstream>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <algorithm>

namespace wsm::runtime {
namespace fs = std::filesystem;
bool make_storage_link(const fs::path& link, const fs::path& target) {
    std::error_code ec;
    if (fs::is_directory(link, ec) && !fs::is_symlink(link, ec)) fs::remove(link, ec);  // empty by the caller's check
    if (ec && ec != std::errc::no_such_file_or_directory) return false;   // a missing link is made below
    ec.clear();
    fs::create_directory_symlink(fs::absolute(target), link, ec);
    return !ec;
}
namespace {
bool empty_plain_directory(const fs::path& path) {
    std::error_code ec;
    return !fs::exists(fs::symlink_status(path, ec)) ||
        (!fs::is_symlink(path, ec) && fs::is_directory(path, ec) && fs::is_empty(path, ec));
}
std::string folded(const fs::path& path) { return fs::absolute(path).lexically_normal().string(); }
}

fs::path runtime_storage_path(const fs::path& root) {
    std::ifstream f(root / "runtime/config/storage-path.txt", std::ios::binary);
    std::string value; std::getline(f, value);
    return value.empty() ? root / "runtime/reims-ctl" : fs::path(value);
}

fs::path existing_ancestor(fs::path p) {
    std::error_code ec;
    while (!p.empty() && !fs::exists(p, ec) && p != p.root_path()) p = p.parent_path();
    return p;
}

bool select_runtime_storage(const fs::path& root, const fs::path& destination, std::string& error) {
    std::vector<fs::path> created_links;
    try {
        auto target = fs::absolute(destination).lexically_normal();
        if (target == target.root_path()) {
            error = "Choose a folder, rather than the root of the file system."; return false;
        }
        const fs::path sources[] = {root / "runtime/reims-ctl/vms", root / "runtime/reims-ctl/installers", root / "cache/tmp"};
        for (const auto& source : sources) {
            const auto source_name = folded(source), target_name = folded(target);
            if (target_name == source_name || target_name.rfind(source_name + "/", 0) == 0) {
                error = "Choose a folder outside Quince's current runtime and temporary folders."; return false;
            }
            if (!empty_plain_directory(source)) {
                error = "Choose the storage location before downloading or creating a runtime. Existing runtime files have been kept."; return false;
            }
        }
        fs::create_directories(target);
        if (!fs::is_empty(target)) { error = "Choose an empty folder for the new runtime."; return false; }
        uint64_t available = fs::space(target).available;
        // QUINCE_TEST_FREE_BYTES: tests only, replaces the measured free space.
        if (const char* fake = std::getenv("QUINCE_TEST_FREE_BYTES")) available = std::strtoull(fake, nullptr, 10);
        if (available < 59700000000ull) { error = "The selected drive needs about 59.7 GB of free space."; return false; }
        const char* names[] = {"vms", "installers", "tmp"};
        for (size_t i = 0; i < 3; ++i) {
            fs::create_directories(target / names[i]);
            fs::create_directories(sources[i]);
            if (!make_storage_link(sources[i], target / names[i])) throw std::runtime_error("link");
            created_links.push_back(sources[i]);
        }
        fs::create_directories(root / "runtime/config");
        std::ofstream out(root / "runtime/config/storage-path.txt", std::ios::binary);
        const auto utf8 = target.u8string();
        out.write(reinterpret_cast<const char*>(utf8.data()), static_cast<std::streamsize>(utf8.size()));
        out << '\n'; out.close();
        if (!out) throw std::runtime_error("config");
        return true;
    } catch (...) {
        // Remove only the symlink itself; never traverse or remove its destination.
        std::error_code ec;
        for (const auto& link : created_links) fs::remove(link, ec);
        error = "Quince could not use this folder. Choose a writable local folder on another disk. Existing runtime files have been kept.";
        return false;
    }
}
}
