#pragma once
#include <filesystem>
#include <functional>
#include <string>

namespace wsm::desktop {

// The Wayland socket name to use, or "" when there is none (spec 9: connect lazily).
// own_env: getenv("WAYLAND_DISPLAY"); manager_env: the text of `systemctl --user show-environment`
// (only asked for when own_env is empty). Valid: [A-Za-z0-9._-]{1,64}, and runtime_dir/name is a
// socket owned by this uid (lstat, no symlink).
std::string resolve_wayland_display(const char* own_env, const std::function<std::string()>& manager_env,
                                    const std::filesystem::path& runtime_dir);

} // namespace wsm::desktop
