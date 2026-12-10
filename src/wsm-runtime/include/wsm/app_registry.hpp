#pragma once
#include "wsm/paths.hpp"
#include "wsm/vm_paths.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

enum class BinaryArch {
    Unknown,
    X86_64,
    Arm64,
    Universal,
};

struct AppBundleInfo {
    std::string id;                // CFBundleIdentifier or derived slug
    std::string name;              // CFBundleDisplayName / CFBundleName
    std::string version;           // CFBundleShortVersionString
    std::string min_macos;         // LSMinimumSystemVersion
    std::string bundle_path;       // Path to .app or Mach-O binary
    std::string executable_path;   // Resolved Contents/MacOS/<exec>
    std::string icon_path;         // Resolved Contents/Resources/<icon>.icns
    BinaryArch arch = BinaryArch::Unknown;
    bool requires_arm64_translation = false;
};

// A bundle id the guest reported, safe to put in a Windows file name: 1 to 255 characters of
// [A-Za-z0-9.-] (reverse DNS) and no "..". Anything else never becomes a path.
inline bool valid_bundle_id(std::string_view id) {
    if (id.empty() || id.size() > 255 || id.find("..") != std::string_view::npos) return false;
    for (char c : id)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    return true;
}

// <root>\runtime\apps\icons\<id><ext>; empty when id is not a valid_bundle_id.
inline std::string app_icon_file(const std::string& root, const std::string& id, const char* ext) {
    return valid_bundle_id(id) ? root + "\\runtime\\apps\\icons\\" + id + ext : std::string();
}

// Parses Mach-O thin (MH_MAGIC_64) and fat (FAT_MAGIC / FAT_CIGAM) headers
BinaryArch inspect_macho_architecture(const std::string& file_path);
std::string arch_to_string(BinaryArch a);

// Inspects a macOS .app bundle (Info.plist + Mach-O binary) or standalone Mach-O executable
bool inspect_macos_app(const std::string& path, AppBundleInfo& out, std::string& err);

// L-319: the instance's app list, <config_dir>\apps.json. The kVmName instance keeps P0's
// runtime\config\apps.json. That file, the alpha's single list, moves to the default instance
// once, when the kVmName instance no longer exists and the default instance has no list yet.
std::string instance_apps_file(const VmPaths& vm);

class AppRegistry {
public:
    explicit AppRegistry(std::string storage_file = wsm::core::resolve_wsm_root() + "\\runtime\\config\\apps.json");

    bool load();
    bool save() const;

    bool register_app(const std::string& path, AppBundleInfo& out, std::string& err);
    bool remove_app(const std::string& id);
    void upsert(const AppBundleInfo& info);   // add or replace by id (call save() after)
    std::vector<AppBundleInfo> list() const;
    bool find(const std::string& id, AppBundleInfo& out) const;
    std::string to_json() const;

private:
    std::string storage_file_;
    std::vector<AppBundleInfo> apps_;
    bool keep_file_ = false;   // apps.json was unreadable and its backup failed: save() refuses
};

} // namespace wsm::runtime
