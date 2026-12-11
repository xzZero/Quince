// P4 E1: guest clock resync after an idle pause or a host sleep.
#include "wsm/guest_clock.hpp"

#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

int main() {
    // 2026-01-01 00:00:00 UTC.
    CHECK(clock_fix_command(1767225600, 1767225590) == std::string("sudo -n /bin/date -u 010100002026.00"));
    CHECK(!clock_fix_command(1767225600, 1767225599));   // 1 s: left alone
    CHECK(!clock_fix_command(1767225600, 1767225601));
    CHECK(clock_fix_command(1767225600, 1767225605).has_value());   // guest ahead by 5
    CHECK(clock_fix_command(1767225600 + 3723, 0) == std::string("sudo -n /bin/date -u 010101022026.03"));
    CHECK(host_slept(65000, 5000) && !host_slept(5100, 5000) && host_slept(35000, 5000));
    CHECK(parse_guest_epoch("1767225600\n") == 1767225600 && !parse_guest_epoch("") && !parse_guest_epoch("12 x") &&
          !parse_guest_epoch("date: illegal option"));
    std::cout << "wsmac_guest_clock_tests passed\n";
    return 0;
}
