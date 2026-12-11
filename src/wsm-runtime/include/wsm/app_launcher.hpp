#pragma once
// quince-launch (P3 L4): what GNOME's .desktop Exec runs. Opens or installs a Mac app through
// quinced's API and reports through org.freedesktop.Notifications (gdbus, never a shell).
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace wsm::runtime {

struct LaunchArgs {
    enum Mode { Open, Install, Background } mode = Open;
    std::string bundle;                // Open: a valid_desktop_bundle_id; Install: the file
    std::vector<std::string> files;    // Open: absolute host paths, at most 32
};

// quince-launch <bundle-id> [path-or-file-URI ...] | --install <file> | --background
// File URIs go through parse_uri_list; any other URI is an error. Relative paths become absolute
// against the cwd. The id is checked again here (a leading '-' is never an option).
std::variant<LaunchArgs, std::string> parse_launch_args(int argc, char** argv);

// {"id","files","activation_token"?}; the token is the value of the named environment variable.
nlohmann::json launch_body(const LaunchArgs&, const char* activation_token_env);

// GVariant text for one string: '...' with \ and ' escaped, control characters dropped, <= 1024 bytes.
std::string gvariant_quote(std::string_view);

std::vector<std::string> notify_argv(std::string_view summary, std::string_view body, uint32_t replaces_id);

struct LauncherDeps {
    uint16_t port;
    std::filesystem::path exe_dir;
    std::function<std::string(const std::filesystem::path&, uint16_t)> ensure;   // "" = quinced serves port
    std::function<std::string()> token;                                          // "" = none
    // Runs a notify_argv; the id the notification got (0 = unknown).
    std::function<uint32_t(const std::vector<std::string>&)> notify;
    std::chrono::milliseconds slow{2000}, poll{1000};
    int install_polls = 3600;
};

// The real dependencies for this install.
LauncherDeps default_launcher_deps();
// 0 done, 1 failed, 2 refused (bad install file). Reads and then unsets XDG_ACTIVATION_TOKEN.
int run_launcher(const LaunchArgs&, const LauncherDeps&);

} // namespace wsm::runtime
