#pragma once
// The guest's private key stays in its instance's guest dir, owned by this user, mode 0600.
#include "wsm/secret_file.hpp"
#include "wsm/vm_paths.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <string>

namespace wsm::runtime {
// Owner check, then 0600 (file) or 0700 (directory). Symlinks are refused, never followed.
inline bool restrict_to_current_account(const std::filesystem::path& path, bool directory = false) {
    if (directory) return wsm::core::ensure_private_dir(path);
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    const bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && ::fchmod(fd, 0600) == 0;
    ::close(fd);
    return ok;
}

// <guest_dir>/id_ed25519 after restricting it; empty when it is missing or cannot be restricted.
inline std::string ssh_private_key_path(const VmPaths& vm) {
    const auto key = vm.guest_dir() / "id_ed25519";
    return restrict_to_current_account(key) ? key.string() : std::string{};
}
inline std::string ssh_private_key_path(const std::string& root) { return ssh_private_key_path(active_vm(root)); }
}
