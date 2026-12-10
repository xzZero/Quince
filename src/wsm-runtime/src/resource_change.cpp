#include "wsm/resource_change.hpp"

#include <fstream>
#include <sstream>
#include <vector>

namespace wsm::runtime {
namespace fs = std::filesystem;
using nlohmann::json;

std::string disk_grow_error(uint64_t current_bytes, uint64_t new_bytes, uint64_t max_bytes) {
    constexpr uint64_t gib = 1ull << 30;
    if (new_bytes == 0 || new_bytes % gib != 0) return "Choose the disk size in whole GB.";
    if (new_bytes <= current_bytes)
        return "WSMac can't make the disk smaller. Use Free up space to give space back to Windows.";
    if (new_bytes > max_bytes)
        return "The largest disk allowed is " + std::to_string(max_bytes / gib) + " GB (resources.maxDiskSize in .wsmacconfig).";
    return {};
}

std::optional<uint64_t> parse_df_used(const std::string& df_output) {
    std::istringstream in(df_output);
    std::string line, last;
    while (std::getline(in, line))
        if (!line.empty() && line != "\r") last = line;
    std::istringstream words(last);
    std::vector<std::string> w;
    for (std::string x; words >> x;) w.push_back(x);
    // Filesystem 1024-blocks Used Available Capacity ...
    if (w.size() < 4) return std::nullopt;
    try {
        size_t a = 0, b = 0;
        const uint64_t size = std::stoull(w[1], &a), avail = std::stoull(w[3], &b);
        if (a != w[1].size() || b != w[3].size() || avail > size) return std::nullopt;
        return (size - avail) * 1024;
    } catch (...) {
        return std::nullopt;
    }
}

GuestGrow run_pending_guest_grow(const fs::path& vm_dir, const std::function<int(std::string*)>& run_script) {
    const auto marker = vm_dir / "disk-grow-pending";
    std::error_code ec;
    if (!fs::exists(marker, ec)) return GuestGrow::None;
    int tries = 0;
    std::ifstream(marker) >> tries;
    std::string out;
    if (run_script(&out) == 0) {
        fs::remove(marker, ec);
        return GuestGrow::Done;
    }
    constexpr size_t kLogCap = 64u << 10;   // per run: a chatty guest must not fill the drive
    std::ofstream(vm_dir / "disk-grow.log", std::ios::app)
        << (out.size() > kLogCap ? out.substr(0, kLogCap) + "\n[output cut at 64 KiB]" : out) << "\n";
    if (++tries >= 3) {
        fs::rename(marker, vm_dir / "disk-grow-failed", ec);
        return GuestGrow::GaveUp;
    }
    std::ofstream(marker, std::ios::trunc) << tries << "\n";
    return GuestGrow::Failed;
}

std::string memory_start_error(uint64_t want_mib, uint64_t available_commit_mib) {
    if (available_commit_mib >= want_mib + 1024) return {};
    return "Windows has " + std::to_string(available_commit_mib / 1024) + " GB of memory free for macOS, which needs " +
           std::to_string((want_mib + 1023) / 1024) + " GB. Close programs, or choose less memory.";
}

json apply_change(const RestartSteps& s, bool restart) {
    const bool was_running = s.running();
    std::string err;
    if (!was_running || !restart) {
        if (!s.apply(err)) return {{"ok", false}, {"error", err}};
        return {{"ok", true}, {"restart_needed", was_running}, {"applies", "next-start"}};
    }
    if (!s.stop(err))
        return {{"ok", false}, {"error", "macOS didn't shut down. Save your work in macOS and try again." +
                                         (err.empty() ? std::string() : " (" + err + ")")}};
    if (!s.apply(err)) {
        std::string again;
        const bool up = s.start(again);
        return {{"ok", false}, {"error", err}, {"restored", up}};
    }
    if (s.start(err)) return {{"ok", true}, {"restart_needed", false}, {"applies", "now"}};
    // The new values don't start: back to the old ones.
    std::string undo_err, again;
    const bool restored = s.undo(undo_err) && s.start(again);
    return {{"ok", false},
            {"error", err + (restored ? " macOS was started again with its previous settings." : " macOS couldn't be started again.")},
            {"restored", restored}};
}

} // namespace wsm::runtime
