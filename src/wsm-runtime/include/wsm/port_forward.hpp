#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// Parses one watcher line "P <port> <port> ..." (may be just "P"). Ports are 1..65535 and
// separated by exactly one space. Anything else (noise, a login banner) gives nullopt.
inline std::optional<std::vector<uint16_t>> parse_port_line(std::string_view line) {
    if (line.empty() || line[0] != 'P') return std::nullopt;
    std::vector<uint16_t> ports;
    size_t i = 1;
    while (i < line.size()) {
        if (line[i++] != ' ') return std::nullopt;
        uint32_t value = 0;
        size_t digits = 0;
        for (; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i, ++digits) {
            if (digits == 5) return std::nullopt;
            value = value * 10 + static_cast<uint32_t>(line[i] - '0');
        }
        if (digits == 0 || value == 0 || value > 65535) return std::nullopt;
        if (i < line.size() && line[i] != ' ') return std::nullopt;
        ports.push_back(static_cast<uint16_t>(value));
    }
    return ports;
}

struct PortDiff { std::vector<uint16_t> add, remove; };

// add = reported, minus current, minus excluded and 22 (the guest sshd); remove = current no longer reported.
inline PortDiff diff_ports(const std::vector<uint16_t>& current, const std::vector<uint16_t>& reported,
                           const std::vector<uint16_t>& excluded) {
    const auto has = [](const std::vector<uint16_t>& set, uint16_t port) {
        return std::find(set.begin(), set.end(), port) != set.end();
    };
    PortDiff diff;
    for (uint16_t port : reported)
        if (port != 22 && !has(current, port) && !has(excluded, port) && !has(diff.add, port)) diff.add.push_back(port);
    for (uint16_t port : current)
        if (!has(reported, port) && !has(diff.remove, port)) diff.remove.push_back(port);
    std::sort(diff.add.begin(), diff.add.end());
    std::sort(diff.remove.begin(), diff.remove.end());
    return diff;
}

// Guest loop: one line per 2 s tick listing user wsm's TCP listeners, IPv4 and IPv6
// ("127.0.0.1:3000" and "[::1]:3000" both give 3000).
inline const char* port_watch_command() {
    return "while :; do printf 'P'; /usr/sbin/lsof -nP -iTCP -sTCP:LISTEN -a -u wsm -Fn 2>/dev/null | "
           "sed -n 's/^n.*:\\([0-9][0-9]*\\)$/ \\1/p' | sort -un | tr -d '\\n'; echo; sleep 2; done";
}

} // namespace wsm::runtime
