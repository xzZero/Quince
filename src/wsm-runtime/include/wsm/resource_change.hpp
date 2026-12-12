#pragma once
// Disk size, memory and CPU changes without a reinstall (docs/superpowers/specs/
// 2026-12-08-dynamic-resources-design.md 5.2, 5.3): the checks, and the restart a change may need.
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace wsm::runtime {

// "" when the disk may grow from current_bytes to new_bytes (whole GiB, larger, at most max_bytes);
// else the reason for the user.
std::string disk_grow_error(uint64_t current_bytes, uint64_t new_bytes, uint64_t max_bytes);
// D4: the disk is nearly full at 80 % of its size.
inline bool disk_nearly_full(uint64_t used, uint64_t virtual_bytes) { return virtual_bytes && used >= virtual_bytes / 5 * 4; }
// The used bytes of the APFS container from the last line of `df -k /System/Volumes/Data`
// (size minus available, in KiB); nullopt when the text is not that.
std::optional<uint64_t> parse_df_used(const std::string& df_output);

// The guest step after a disk grow (<vm dir>\disk-grow-pending): run the grow script once per
// boot; success removes the marker; the 3rd failure renames it to disk-grow-failed.
enum class GuestGrow { None, Done, Failed, GaveUp };
GuestGrow run_pending_guest_grow(const std::filesystem::path& vm_dir, const std::function<int(std::string*)>& run_script);

// The pre-start memory check: the guest's memory plus 1 GiB must fit in the host's available RAM.
// available_mib is host_avail_ram_bytes() >> 20 (MemAvailable), not Windows' available commit. "" when it fits.
std::string memory_start_error(uint64_t want_mib, uint64_t available_mib);

// A change that may need macOS restarted (R1). running: macOS runs now. apply: save the change;
// undo: put the old values back; stop: graceful shutdown (never forced); start: start macOS.
struct RestartSteps {
    std::function<bool()> running;
    std::function<bool(std::string&)> stop, apply, undo, start;
};
// {"ok":true,"restart_needed":bool,"applies":"now"|"next-start"}, or {"ok":false,"error"} with
// "restored":true when macOS was started again on the old values.
nlohmann::json apply_change(const RestartSteps& steps, bool restart);

} // namespace wsm::runtime
