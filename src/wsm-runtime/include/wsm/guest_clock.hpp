#pragma once
// P4 E1: the guest clock follows the host's after an idle pause or a host sleep. A paused or
// suspended VM keeps the time it had; macOS's own NTP check can take a long time to fix it.
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <optional>
#include <string>

namespace wsm::runtime {

// "sudo -n /bin/date -u MMDDhhmmCCYY.SS" with the host's UTC time when guest and host differ by
// 2 s or more; nullopt otherwise.
inline std::optional<std::string> clock_fix_command(int64_t host_utc_s, int64_t guest_utc_s) {
    const int64_t d = host_utc_s - guest_utc_s;
    if (d > -2 && d < 2) return std::nullopt;
    const std::time_t t = static_cast<std::time_t>(host_utc_s);
    std::tm tm{};
    if (!gmtime_r(&t, &tm)) return std::nullopt;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "sudo -n /bin/date -u %02d%02d%02d%02d%04d.%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min, tm.tm_year + 1900, tm.tm_sec);
    return std::string(buf);
}

// True when the wall clock moved at least 30 s more than the unbiased interrupt time, which
// stops while the host sleeps (CLOCK_MONOTONIC on Linux; wall = CLOCK_REALTIME).
inline bool host_slept(int64_t wall_delta_ms, int64_t unbiased_delta_ms) {
    return wall_delta_ms - unbiased_delta_ms >= 30000;
}

// The guest's "date -u +%s" output, or nullopt.
inline std::optional<int64_t> parse_guest_epoch(const std::string& out) {
    long long v = 0;
    char extra = 0;
    if (std::sscanf(out.c_str(), " %lld %c", &v, &extra) != 1 || v <= 0) return std::nullopt;
    return static_cast<int64_t>(v);
}

} // namespace wsm::runtime
