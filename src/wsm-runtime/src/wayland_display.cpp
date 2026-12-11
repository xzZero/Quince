#include "wsm/wayland_display.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <sstream>

namespace wsm::desktop {

namespace {
bool usable(const std::string& name, const std::filesystem::path& dir) {
    if (name.empty() || name.size() > 64) return false;
    for (unsigned char c : name)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-')) return false;
    if (name == "." || name == "..") return false;
    struct stat st{};
    if (::lstat((dir / name).c_str(), &st) != 0) return false;   // lstat: a symlink is not a socket
    return S_ISSOCK(st.st_mode) && st.st_uid == ::geteuid();
}
} // namespace

std::string resolve_wayland_display(const char* own_env, const std::function<std::string()>& manager_env,
                                    const std::filesystem::path& runtime_dir) {
    std::string name = own_env ? own_env : "";
    if (name.empty() && manager_env) {
        std::istringstream in(manager_env());
        const std::string key = "WAYLAND_DISPLAY=";
        for (std::string line; std::getline(in, line);)
            if (line.compare(0, key.size(), key) == 0) { name = line.substr(key.size()); break; }
    }
    return usable(name, runtime_dir) ? name : "";
}

} // namespace wsm::desktop
