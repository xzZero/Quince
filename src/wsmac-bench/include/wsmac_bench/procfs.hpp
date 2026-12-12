#pragma once
// quince-bench's /proc and /sys parsers (P5 H1, Linux). Header-only and pure: the callers open the
// files, so wsmac_bench_tests covers every rule here.
#include <cstdint>
#include <istream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace wsmac::bench {

struct ProcStat {
    std::string comm;
    char state = 0;
    uint64_t utime = 0, stime = 0;   // clock ticks
};

// One /proc/<pid>/stat or /proc/<pid>/task/<tid>/stat line. A comm may hold spaces and ')' (QEMU's
// "CPU 0/KVM"), so it runs from the first '(' to the LAST ')'; fields 14 and 15 count from there.
inline std::optional<ProcStat> parse_proc_stat(std::string_view line) {
    const auto open = line.find('('), close = line.rfind(')');
    if (open == std::string_view::npos || close == std::string_view::npos || close < open) return std::nullopt;
    ProcStat s;
    s.comm = std::string(line.substr(open + 1, close - open - 1));
    std::istringstream in{std::string(line.substr(close + 1))};
    std::string skip;
    if (!(in >> s.state)) return std::nullopt;
    for (int field = 4; field <= 13; ++field)
        if (!(in >> skip)) return std::nullopt;
    if (!(in >> s.utime >> s.stime)) return std::nullopt;
    return s;
}

// write_bytes of /proc/<pid>/io (bytes this process caused to be sent to storage); 0 when absent.
inline uint64_t parse_proc_io_write_bytes(std::istream& in) {
    std::string key;
    uint64_t v = 0;
    while (in >> key >> v)
        if (key == "write_bytes:") return v;
    return 0;
}

// "<key>: <n> kB" of /proc/<pid>/status, smaps_rollup or /proc/meminfo; the whole key must match.
inline std::optional<uint64_t> parse_kb_field(std::istream& in, std::string_view key) {
    for (std::string line; std::getline(in, line);) {
        const auto colon = line.find(':');
        if (colon == std::string::npos || std::string_view(line).substr(0, colon) != key) continue;
        std::istringstream v(line.substr(colon + 1));
        uint64_t kb = 0;
        if (v >> kb) return kb;
        return std::nullopt;
    }
    return std::nullopt;
}

struct DiskStat {
    uint64_t sectors_read = 0, sectors_written = 0, io_ms = 0;   // 512-byte sectors; ms the device was busy
};

// The /proc/diskstats row of device `dev` (exact name: "sda", not "sda1").
inline std::optional<DiskStat> parse_diskstats(std::istream& in, std::string_view dev) {
    for (std::string line; std::getline(in, line);) {
        std::istringstream row(line);
        std::string major, minor, name;
        uint64_t f[10] = {};
        if (!(row >> major >> minor >> name) || name != dev) continue;
        for (auto& v : f)
            if (!(row >> v)) return std::nullopt;
        return DiskStat{f[2], f[6], f[9]};
    }
    return std::nullopt;
}

// CPU use as a percent of one core; -1 for an empty window.
inline double cpu_percent(uint64_t ticks_delta, double seconds, long clk_tck) {
    if (seconds <= 0 || clk_tck <= 0) return -1.0;
    return 100.0 * static_cast<double>(ticks_delta) / static_cast<double>(clk_tck) / seconds;
}

// /proc/<pid>/exe's link text names this root's QEMU: an exact path match only. A replaced binary
// reads "<path> (deleted)" and does not match, nor does another install's QEMU of the same name.
inline bool qemu_pid_matches(std::string_view exe_link, std::string_view expected_qemu) {
    return !expected_qemu.empty() && exe_link == expected_qemu;
}

} // namespace wsmac::bench
