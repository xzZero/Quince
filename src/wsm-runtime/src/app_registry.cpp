#include "wsm/app_registry.hpp"
#include "wsm/product.hpp"
#include "wsm/secret_file.hpp"

#include <fcntl.h>
#include <unistd.h>

#include "wsm/doc_types.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace wsm::runtime {

namespace {

// rename(2), or across file systems (EXDEV) a copy that is fsynced before the source goes.
bool move_file(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (::rename(from.c_str(), to.c_str()) == 0) return true;
    if (errno != EXDEV) return false;
    std::error_code ec;
    if (!std::filesystem::copy_file(from, to, std::filesystem::copy_options::none, ec)) return false;
    const int fd = ::open(to.c_str(), O_RDONLY | O_CLOEXEC);
    const bool synced = fd >= 0 && ::fsync(fd) == 0;
    if (fd >= 0) ::close(fd);
    if (!synced) { std::filesystem::remove(to, ec); return false; }
    return std::filesystem::remove(from, ec);
}

} // namespace

std::string arch_to_string(BinaryArch a) {
    switch (a) {
        case BinaryArch::X86_64:    return "x86_64";
        case BinaryArch::Arm64:     return "arm64";
        case BinaryArch::Universal: return "universal (x86_64+arm64)";
        default:                    return "unknown";
    }
}

std::string instance_apps_file(const VmPaths& vm) {
    namespace fs = std::filesystem;
    const fs::path file = vm.config_dir() / "apps.json";
    const fs::path global = vm.root / "runtime" / "config" / "apps.json";
    const VmPaths def{vm.root, wsm::product::kVmName};
    std::error_code ec;
    if (!vm.is_default() && default_instance(vm.root) == vm.name && !fs::exists(file, ec) && fs::exists(global, ec) &&
        !fs::exists(def.vm_toml(), ec)) {
        fs::create_directories(vm.config_dir(), ec);
        // A failed move leaves the list where it was; this instance's library then starts empty
        // and the app scan fills it from macOS.
        if (!move_file(global, file))
            std::cerr << "[apps] could not move " << global.string() << " to " << file.string() << " (" << std::strerror(errno) << ")\n";
    }
    return file.string();
}

AppRegistry::AppRegistry(std::string storage_file) : storage_file_(std::move(storage_file)) {}

// apps.json (TD-19): an array of objects with the fields to_json() writes. A file that is not
// valid JSON loads as an empty registry and gives false; it never throws.
bool AppRegistry::load() {
    apps_.clear();
    std::ifstream f(storage_file_, std::ios::binary);
    if (!f) return true;
    const auto doc = nlohmann::json::parse(f, nullptr, false);
    if (doc.is_discarded() || !doc.is_array()) {
        // Keep what was there before anything is saved over it; without a backup, never save.
        f.close();
        std::error_code ec;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const std::string backup = storage_file_ + ".corrupt-" + std::to_string(ms);
        keep_file_ = !std::filesystem::copy_file(storage_file_, backup, std::filesystem::copy_options::none, ec);
        if (!keep_file_) std::filesystem::permissions(backup, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, ec);
        return false;
    }
    keep_file_ = false;
    const auto text = [](const nlohmann::json& o, const char* key) {
        const auto v = o.find(key);
        return v != o.end() && v->is_string() ? v->get<std::string>() : std::string();
    };
    for (const auto& o : doc) {
        if (!o.is_object()) continue;
        AppBundleInfo cur{};
        cur.id = text(o, "id");
        if (cur.id.empty()) continue;
        cur.name = text(o, "name");
        cur.version = text(o, "version");
        cur.min_macos = text(o, "min_macos");
        cur.bundle_path = text(o, "bundle_path");
        cur.executable_path = text(o, "executable_path");
        cur.icon_path = text(o, "icon_path");
        const std::string arch = text(o, "arch");
        if (arch == "x86_64") cur.arch = BinaryArch::X86_64;
        else if (arch == "arm64") cur.arch = BinaryArch::Arm64;
        else if (arch.find("universal") != std::string::npos) cur.arch = BinaryArch::Universal;
        const auto translate = o.find("requires_arm64_translation");
        cur.requires_arm64_translation = translate != o.end() && translate->is_boolean() ? translate->get<bool>() : cur.arch == BinaryArch::Arm64;
        if (const auto mt = o.find("mime_types"); mt != o.end() && mt->is_array())   // untrusted file: keep only valid types
            for (const auto& s : *mt)
                if (s.is_string() && cur.mime_types.size() < kDocTypesMaxCount && valid_mime_type(s.get<std::string>())) cur.mime_types.push_back(s.get<std::string>());
        apps_.push_back(cur);
    }
    return true;
}

// Through the secret writer: a 0600 temp file renamed over apps.json, so a crash never leaves
// half a file and a symlink planted at the path is replaced, never followed.
bool AppRegistry::save() const {
    if (keep_file_) return false;   // a broken apps.json that could not be backed up
    return wsm::core::write_secret_file(storage_file_, to_json());
}

bool AppRegistry::remove_app(const std::string& id) {
    auto prev = apps_.size();
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == id; }),
                apps_.end());
    if (apps_.size() == prev) return false;
    return save();
}

std::vector<AppBundleInfo> AppRegistry::list() const { return apps_; }

bool AppRegistry::find(const std::string& id, AppBundleInfo& out) const {
    for (const auto& a : apps_) {
        if (a.id == id) { out = a; return true; }
    }
    return false;
}

std::string AppRegistry::to_json() const {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& a : apps_)
        list.push_back({{"id", a.id}, {"name", a.name}, {"version", a.version}, {"min_macos", a.min_macos},
                        {"bundle_path", a.bundle_path}, {"executable_path", a.executable_path}, {"icon_path", a.icon_path},
                        {"arch", arch_to_string(a.arch)}, {"requires_arm64_translation", a.requires_arm64_translation},
                        {"mime_types", a.mime_types}});
    // Invalid UTF-8 from an odd Info.plist is replaced, never thrown.
    return list.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

} // namespace wsm::runtime

namespace wsm::runtime {

void AppRegistry::upsert(const AppBundleInfo& info) {
    for (auto& a : apps_) {
        if (a.id == info.id) { a = info; return; }
    }
    apps_.push_back(info);
}

} // namespace wsm::runtime
