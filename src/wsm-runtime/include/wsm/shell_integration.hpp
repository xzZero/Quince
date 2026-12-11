#pragma once
// P3 L1: .desktop launchers for the installed Mac apps, written only under $XDG_DATA_HOME.
#include "wsm/app_registry.hpp"

#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

std::string desktop_file_id(std::string_view bundle);   // "quince.<bundle>.desktop"

// Desktop Entry string value from guest text: invalid UTF-8 -> U+FFFD; C0, DEL and C1 -> ' '; trimmed;
// '\' -> "\\"; at most 128 bytes (cut at a UTF-8 boundary); "" -> fallback.
std::string desktop_string(std::string_view s, std::string_view fallback);

// "..." with " ` $ backslash-escaped, \ as \\\\ and % -> %% (Desktop Entry spec, Exec key).
std::string desktop_exec_quote(const std::string& path);

struct DesktopEntry { std::string bundle_id, name; std::vector<std::string> mime_types; std::string icon_path; };   // icon_path: absolute, else Icon= is the themed name
// "" when the bundle id is not a valid_desktop_bundle_id or the launcher path holds a control character.
std::string desktop_entry_text(const DesktopEntry&, const std::filesystem::path& launcher_exe);

struct LauncherPaths { std::filesystem::path apps_dir, icons_dir, launcher_exe, manager_exe; };   // $XDG_DATA_HOME/{applications,icons/hicolor}
LauncherPaths launcher_paths();   // real XDG dirs and the sibling binaries; tests build their own

using RunFn = std::function<int(const std::vector<std::string>&)>;

// Makes apps_dir hold exactly one quince.<id>.desktop per registered app (plus the Manager and
// quince-install entries) and removes our stale ones, calling remove_icons for each. A file without
// "X-Quince-Bundle=<id>" is never overwritten or removed. Writes go through a temp file in the same dir
// plus rename. Then update-desktop-database -q <apps_dir> through run (default: spawn, 10 s).
void sync_app_launchers(const LauncherPaths&, const std::vector<AppBundleInfo>& apps,
                        const std::function<void(const std::string& bundle_id)>& install_icons,
                        const std::function<void(const std::string& bundle_id)>& remove_icons = {},
                        const RunFn& run = {});

// The J13 hooks (WsmdContext::on_app_removed, AppInstaller::on_installed): the launchers follow the registry.
struct LauncherSync {
    LauncherPaths paths;
    std::function<std::vector<AppBundleInfo>()> list;   // the registry, under its lock
    std::function<void(const std::string&)> install_icons, remove_icons;   // L2
    RunFn run;
    std::function<void(const std::string& bundle_id)> launch;   // POST /api/apps/launch
    std::function<void()> prefetch;   // slow guest work (icons), run by sync() before it takes mu; hooks then only write
    mutable std::mutex mu;   // serializes sync: it runs from start-up, install jobs and HTTP threads
    void sync(const std::string& except = {}) const;
    void on_installed(const std::vector<std::string>& ids, bool open_after) const;   // sync, then open the first app
    void on_app_removed(const AppBundleInfo& gone) const { sync(gone.id); }   // the registry still lists it
};

// xdg-mime default for the two Apple types (true), or drops our lines from $XDG_CONFIG_HOME/mimeapps.list (false).
bool set_install_associations(bool on, const RunFn& run = {}, const std::filesystem::path& mimeapps = {});

} // namespace wsm::runtime
