// Guest listening-port report: parser, diff against the forwarded set, and the exact watcher loop.
#include "wsm/port_forward.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using wsm::runtime::diff_ports;
    using wsm::runtime::parse_port_line;
    using Ports = std::vector<uint16_t>;

    CHECK(parse_port_line("P 3000 5173") == Ports({3000, 5173}));
    CHECK(parse_port_line("P") == Ports{});
    CHECK(parse_port_line("P 1 65535") == Ports({1, 65535}));
    CHECK(!parse_port_line("P 70000"));
    CHECK(!parse_port_line("P 0"));
    CHECK(!parse_port_line("P x"));
    CHECK(!parse_port_line("P 30a0"));
    CHECK(!parse_port_line("P  3000"));
    CHECK(!parse_port_line("P 3000 "));
    CHECK(!parse_port_line("P3000"));
    CHECK(!parse_port_line("P 000003000"));
    CHECK(!parse_port_line("W 3000"));
    CHECK(!parse_port_line(""));

    auto d = diff_ports({3000}, {3000, 5173}, {});
    CHECK(d.add == Ports({5173}) && d.remove.empty());
    d = diff_ports({3000}, {3000, 5173}, {5173});
    CHECK(d.add.empty() && d.remove.empty());
    d = diff_ports({}, {22, 8080}, {});
    CHECK(d.add == Ports({8080}));
    d = diff_ports({3000, 4000}, {4000}, {});
    CHECK(d.add.empty() && d.remove == Ports({3000}));
    d = diff_ports({3000}, {}, {});
    CHECK(d.add.empty() && d.remove == Ports({3000}));

    CHECK(std::string(wsm::runtime::port_watch_command()) ==
          "while :; do printf 'P'; /usr/sbin/lsof -nP -iTCP -sTCP:LISTEN -a -u wsm -Fn 2>/dev/null | "
          "sed -n 's/^n.*:\\([0-9][0-9]*\\)$/ \\1/p' | sort -un | tr -d '\\n'; echo; sleep 2; done");

    std::cout << "wsmac_port_forward_tests: ok\n";
    return 0;
}
