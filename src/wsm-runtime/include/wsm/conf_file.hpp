#pragma once
// quince.conf as quinced edits it. Every read-modify-write (POST /api/settings/wsmacconfig, the
// ports routes) goes through update_conf_file, which holds one mutex, so two writers never lose
// each other's change. The write is a temp file next to the file and one rename.
#include "wsm/share_policy.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>

namespace wsm::runtime {

inline std::mutex& conf_mutex() {
    static std::mutex m;
    return m;
}

// The whole file ("" when missing); false when it exists but can't be read.
inline bool read_conf_file(const std::filesystem::path& path, std::string& text) {
    text.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return true;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// L3: a symlinked quince.conf keeps its link; the file it points to is replaced.
inline bool write_conf_file(const std::filesystem::path& path, const std::string& text) {
    auto write_to = path;
    std::error_code ec;
    if (std::filesystem::is_symlink(path, ec))
        if (const auto target = share_final_path(path)) write_to = std::filesystem::path(*target);
    const std::string tmp = write_to.string() + ".quince-tmp";
    std::filesystem::create_directories(write_to.parent_path(), ec);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.flush()) return false;
    }
    if (std::rename(tmp.c_str(), write_to.c_str()) != 0) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

enum class ConfResult { Saved, Refused, CannotRead, CannotWrite };

// Reads the file and calls edit(text) under conf_mutex(): true = save the edited text, false = refuse
// (nothing is written; the caller keeps its own reason).
inline ConfResult update_conf_file(const std::filesystem::path& path, const std::function<bool(std::string& text)>& edit) {
    std::lock_guard<std::mutex> lock(conf_mutex());
    std::string text;
    if (!read_conf_file(path, text)) return ConfResult::CannotRead;
    if (!edit(text)) return ConfResult::Refused;
    return write_conf_file(path, text) ? ConfResult::Saved : ConfResult::CannotWrite;
}

} // namespace wsm::runtime
