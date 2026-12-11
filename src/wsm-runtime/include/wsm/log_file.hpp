#pragma once
// Bounded logs (TD-42): provision.log and runtime.log used to grow forever (reims-ctl create
// prints download progress for hours).
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>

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
    std::filesystem::create_directories(file.parent_path(), ec);
    if (const auto size = std::filesystem::file_size(file, ec); !ec && size > 0 && size + text.size() > max_bytes) {
        // shortcut: C3 adds the 0600 mode and ensure_private_dir; this is only the rename (C1 needed it to build).
        std::filesystem::rename(file, std::filesystem::path(file) += ".1", ec);
    }
    std::ofstream(file, std::ios::binary | std::ios::app).write(text.data(), static_cast<std::streamsize>(text.size()));
}

} // namespace wsm::runtime
