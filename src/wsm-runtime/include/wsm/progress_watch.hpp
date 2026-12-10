#pragma once
// Setup's waits (P3 R1/R2, L-18, TD-15): a stall watchdog for long guest steps, and timeouts that
// scale with the drive macOS is written to and with emulation.
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

namespace wsm::runtime {

// Stalled once the fed value has not grown for `stall_after`. Feeding the same value again does
// not restart the clock; nothing fed yet is never stalled.
class ProgressWatch {
public:
    explicit ProgressWatch(std::chrono::seconds stall_after) : stall_after_(stall_after) {}
    void update(uint64_t value, std::chrono::steady_clock::time_point now) {
        if (!fed_ || value > value_) { value_ = value; since_ = now; fed_ = true; }
    }
    bool stalled(std::chrono::steady_clock::time_point now) const { return fed_ && now - since_ > stall_after_; }

private:
    std::chrono::seconds stall_after_;
    uint64_t value_ = 0;
    bool fed_ = false;
    std::chrono::steady_clock::time_point since_{};
};

// drive_kind() values: "nvme", "ssd" and "" (unknown) 1x, "hdd" 2x, "usb" 3x; then times `slow`
// (4 where the runtime is emulated).
inline std::chrono::seconds scaled_timeout(std::chrono::seconds base, std::string_view drive_kind, int slow) {
    const int factor = drive_kind == "hdd" ? 2 : drive_kind == "usb" ? 3 : 1;
    return base * factor * (slow > 0 ? slow : 1);
}

// How long setup waits for Recovery's screen after the installer starts.
inline int recovery_boot_wait_s(std::string_view drive_kind, int slow) {
    return static_cast<int>(scaled_timeout(std::chrono::seconds(600), drive_kind, slow).count());
}

// Bytes read plus written by every block device, from QMP's query-blockstats reply. A copy that
// overwrites blocks the qcow2 already holds does not grow the file, but it moves this counter.
inline std::optional<uint64_t> blockstats_io_bytes(std::string_view qmp_reply) {
    const auto j = nlohmann::json::parse(qmp_reply, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("return") || !j["return"].is_array()) return std::nullopt;
    uint64_t total = 0;
    for (const auto& dev : j["return"]) {
        if (!dev.is_object() || !dev.contains("stats") || !dev["stats"].is_object()) continue;
        for (const char* key : {"rd_bytes", "wr_bytes"})
            if (const auto& s = dev["stats"]; s.contains(key) && s[key].is_number_unsigned()) total += s[key].get<uint64_t>();
    }
    return total;
}

} // namespace wsm::runtime
