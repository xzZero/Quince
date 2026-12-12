#pragma once
// Bounded logs (TD-42): provision.log and runtime.log used to grow forever (reims-ctl create
// prints download progress for hours).
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

#include "wsm/secret_file.hpp"

namespace wsm::runtime {

inline std::mutex& log_file_mutex() {
    static std::mutex m;   // one per process: every log write goes through append_log
    return m;
}

// Appends text to file, creating its folder. When the append would take the file past
// max_bytes, the file first becomes <file>.1 (replacing an older .1), so a log takes at most
// about twice max_bytes.
inline void append_log(const std::filesystem::path& file, std::string_view text, uint64_t max_bytes = 5 * 1024 * 1024) {
    std::lock_guard<std::mutex> lock(log_file_mutex());
    std::error_code ec;
    // An existing dir that is not ours (or a failure) is not fatal: logging must never throw.
    if (file.has_parent_path()) wsm::core::ensure_private_dir(file.parent_path());
    if (const auto size = std::filesystem::file_size(file, ec); !ec && size > 0 && size + text.size() > max_bytes) {
        std::filesystem::rename(file, std::filesystem::path(file) += ".1", ec);
    }
    // O_NOFOLLOW: a symlink planted at the log path is not followed. 0600 applies to new files only.
    const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    for (size_t done = 0; done < text.size();) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    ::close(fd);
}

// A log line with every /<32 or 64 hex>/ URL segment (API, share and interop tokens), every
// [name_]token=<...> query or fragment value (token=, api_token=, access_token=...) and every
// "Bearer <...>" value, and every password/passwd/secret key's value (key=x, "key": "x", key: x)
// replaced by <redacted>.
std::string redact_log_line(const std::string& line);

} // namespace wsm::runtime
