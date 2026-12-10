// P5 W3 (first-run guest work waits for a quiet guest) and W4 (one re-launch of an app that shows
// no window), both L-20: the pure rules the window streamer follows.
#include "wsm/stream_dirty.hpp"

#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

int main() {
    // first_run_work_waits_for_load (plan W3 Step 2).
    CHECK(first_run_work_may_start(2.0, false, 0));
    CHECK(!first_run_work_may_start(24.0, false, 0));
    CHECK(!first_run_work_may_start(2.0, true, 0));
    CHECK(first_run_work_may_start(24.0, true, 600000));
    CHECK(!first_run_work_may_start(4.0, false, 599999));   // 4.0 is not below 4.0

    // sysctl -n vm.loadavg on macOS: "{ 1m 5m 15m }".
    CHECK(parse_loadavg("{ 2.10 1.50 1.20 }\n") == 2.10);
    CHECK(parse_loadavg("{ 24.38 20.01 9.75 }") == 24.38);
    CHECK(!parse_loadavg(""));
    CHECK(!parse_loadavg("sysctl: unknown oid"));
    CHECK(!parse_loadavg("{ }"));
    CHECK(!parse_loadavg("{ -1.0 0 0 }"));

    // A user launch holds first-run work for up to 120 s.
    CHECK(user_launch_pending({{"com.apple.Terminal", 1000}}, 120999));
    CHECK(!user_launch_pending({{"com.apple.Terminal", 1000}}, 121000));
    CHECK(!user_launch_pending({}, 5000));

    // should_relaunch (plan W4 Step 1, L-20): once, 45 s after the request, only without a window.
    CHECK(!should_relaunch(0, 44999, false, 0));
    CHECK(should_relaunch(0, 45000, false, 0));
    CHECK(!should_relaunch(0, 90000, true, 0));
    CHECK(!should_relaunch(0, 90000, false, 1));

    std::cout << "wsmac_stream_dirty_tests passed\n";
    return 0;
}
