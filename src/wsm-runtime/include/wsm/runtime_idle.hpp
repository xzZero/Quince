#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

namespace wsm::runtime {
// since_cli_keepalive_ms: time since a wsmac session last posted /api/vm/keepalive (every 30 s),
// so a crashed CLI stops holding the runtime awake after 90 s.
inline bool runtime_idle_ready(bool running, bool desktop_ready, size_t windows, bool busy,
                               int64_t quiet_ms, int64_t since_cli_keepalive_ms) {
    return running && desktop_ready && windows == 0 && !busy && quiet_ms > 180000 &&
           since_cli_keepalive_ms >= 90000;
}
// quinced's busy input to runtime_idle_ready: setup, an install, an API job or route guest command
// (api_work, P2-JOBS), or extra_busy (P2 E2: a localhost forward is active). quinced's own app sync
// is not here: it only holds idle_pause_due (L-205).
inline bool runtime_busy(bool provisioner, bool installer, bool api_work, const std::function<bool()>& extra_busy) {
    return provisioner || installer || api_work || (extra_busy && extra_busy());
}
// Counts a stretch of work in a shared counter; the destructor releases it on every exit path.
struct BusyGuard {
    explicit BusyGuard(std::atomic<int>& n) : n_(n) { ++n_; }
    ~BusyGuard() { --n_; }
    BusyGuard(const BusyGuard&) = delete;
    BusyGuard& operator=(const BusyGuard&) = delete;
    std::atomic<int>& n_;
};
// One 5 s tick of quinced's idle supervisor; true when the runtime should pause now. idle: the
// idle checks (runtime_idle_ready and quinced's own gates) pass; hold: quinced's own guest work
// (the app-sync scan) is running right now. hold defers the pause, so no call is cut off, but does
// not restart the 3-minute timer: a scan every ~20 s would otherwise keep the VM awake (L-205).
inline bool idle_pause_due(int64_t& idle_since, int64_t now, bool idle, bool hold) {
    if (!idle) { idle_since = 0; return false; }
    if (idle_since == 0) idle_since = now;
    if (hold || now - idle_since <= 3 * 60 * 1000) return false;
    idle_since = 0;
    return true;
}
inline bool compact_requested(std::string_view marker) {
    return marker == "asked\n" || marker == "asked\r\n" || marker == "asked";
}
inline bool maintenance_can_shutdown(uint64_t started, uint64_t current, bool desktop_ready,
                                     size_t windows, bool busy) {
    return started == current && desktop_ready && windows == 0 && !busy;
}
}
