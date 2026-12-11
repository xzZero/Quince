#pragma once
#include "wsm/vm_paths.hpp"
#include <cstdint>
#include <filesystem>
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
    std::vector<std::string> mime_types;   // P3 L3: sorted, from CFBundleDocumentTypes; MimeType= of the launcher
};

// A bundle id the guest reported, safe to put in a file name: 1 to 255 characters of
// [A-Za-z0-9.-] (reverse DNS) and no "..". Anything else never becomes a path.
inline bool valid_bundle_id(std::string_view id) {
    if (id.empty() || id.size() > 255 || id.find("..") != std::string_view::npos) return false;
    for (char c : id)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    return true;
}

// A bundle id that may become an app id, a .desktop name or an Exec argument (P3): within
// NAME_MAX with "quince." and ".desktop" around it.
// A leading - would be an option of quince-launch in Exec; a leading . would hide the file.
inline bool valid_desktop_bundle_id(std::string_view id) {
    return valid_bundle_id(id) && id.size() <= 200 && id[0] != '-' && id[0] != '.';
}

// <root>/runtime/apps/icons/<id><ext>; empty when id is not a valid_bundle_id.
inline std::string app_icon_file(const std::string& root, const std::string& id, const char* ext) {
    return valid_bundle_id(id) ? (std::filesystem::path(root) / "runtime/apps/icons" / (id + ext)).string() : std::string();
}

std::string arch_to_string(BinaryArch a);

// L-319: the instance's app list, <config_dir>/apps.json. The kVmName instance keeps P0's
// runtime/config/apps.json. That file, the alpha's single list, moves to the default instance
// once, when the kVmName instance no longer exists and the default instance has no list yet.
std::string instance_apps_file(const VmPaths& vm);

class AppRegistry {
public:
    // quinced passes instance_apps_file(active instance). The file is written 0600 (secret_file.hpp).
    explicit AppRegistry(std::string storage_file);

    bool load();
    bool save() const;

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
