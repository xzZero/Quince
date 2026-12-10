#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wsm::runtime {
// since_cli_keepalive_ms: time since a wsmac session last posted /api/vm/keepalive (every 30 s),
// so a crashed CLI stops holding the runtime awake after 90 s.
inline bool runtime_idle_ready(bool running, bool desktop_ready, size_t windows, bool busy,
                               int64_t quiet_ms, int64_t since_cli_keepalive_ms) {
    return running && desktop_ready && windows == 0 && !busy && quiet_ms > 180000 &&
           since_cli_keepalive_ms >= 90000;
}
inline bool compact_requested(std::string_view marker) {
    return marker == "asked\n" || marker == "asked\r\n" || marker == "asked";
}
inline bool maintenance_can_shutdown(uint64_t started, uint64_t current, bool desktop_ready,
                                     size_t windows, bool busy) {
    return started == current && desktop_ready && windows == 0 && !busy;
}
}
