// P5 W3 (first-run guest work waits for a quiet guest) and W4 (one re-launch of an app that shows
// no window), both L-20, and F2 (crop only the windows QEMU changed): the pure rules the window
// streamer follows.
#include "wsm/stream_dirty.hpp"

#include <iostream>
#include <string>
#include <vector>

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

    // watcher_backs_off (plan D2 Step 1, [experimental] quietWatcher): the quiet script polls every
    // 0.25 s once the window list has been still for 2 s, and reads the pasteboard every 300 ms.
    const auto has = [](const std::string& s, const char* part) { return s.find(part) != std::string::npos; };
    const std::string quiet = window_script(true);
    CHECK(has(quiet, "delay(0.25)") && has(quiet, "Date.now()") && has(quiet, "delay(0.05)"));
    CHECK(has(quiet, "now - changedAt < 2000") && has(quiet, "now - pbLast >= 300 || now < pbLast"));
    CHECK(!has(quiet, "++pbTick % 6 == 0"));
    for (const char* line : {"out(\"W \"", "out(\"K\")", "out(\"C \"", "out(\"A \""}) CHECK(has(quiet, line));
    // Flag off: today's script, unchanged (50 ms poll, pasteboard every 6th pass).
    const std::string normal = window_script(false);
    CHECK(has(normal, "delay(0.05)") && has(normal, "++pbTick % 6 == 0"));
    CHECK(!has(normal, "delay(0.25)") && !has(normal, "Date.now()") && !has(normal, "changedAt"));


    // window_needs_crop (P5 F2): a window's last frame is reused only when no damage rect touches
    // it and nothing it depends on changed. Rects are half-open frame pixels.
    const PixelRect win{0, 0, 100, 100};
    const std::vector<PixelRect> none;
    CHECK(!window_needs_crop(win, {{200, 200, 300, 300}}, false, false, false));
    CHECK(window_needs_crop(win, {{99, 99, 300, 300}}, false, false, false));
    CHECK(!window_needs_crop(win, {{100, 0, 200, 100}}, false, false, false));   // touching, half-open
    CHECK(!window_needs_crop(win, {{0, 100, 100, 200}}, false, false, false));
    CHECK(!window_needs_crop(win, none, false, false, false));                    // nothing changed
    CHECK(window_needs_crop(win, none, true, false, false));                      // moved or resized
    CHECK(window_needs_crop(win, none, false, true, false));                       // covered, uncovered, restacked, corners
    CHECK(window_needs_crop(win, none, false, false, true));                      // shown while unsettled
    // Scattered damage (a clock far away, then a cursor inside): only the rect inside counts.
    CHECK(window_needs_crop(win, {{2700, 0, 2860, 40}, {50, 50, 52, 60}}, false, false, false));
    CHECK(!window_needs_crop({1000, 500, 1600, 1000}, {{2700, 0, 2860, 40}, {50, 50, 52, 60}}, false, false, false));

    // add_damage: empty rects are dropped; past 64 rects the list folds into its bounding box,
    // which still holds every rect added.
    std::vector<PixelRect> dmg;
    add_damage(dmg, {5, 5, 5, 9});
    add_damage(dmg, {5, 5, 9, 5});
    CHECK(dmg.empty());
    for (int i = 0; i < 64; ++i) add_damage(dmg, {i * 10, i, i * 10 + 2, i + 1});
    CHECK(dmg.size() == 64);
    add_damage(dmg, {3000, 2000, 3001, 2001});
    CHECK(dmg.size() == 1 && dmg[0] == (PixelRect{0, 0, 3001, 2001}));
    add_damage(dmg, {7, 7, 8, 8});
    CHECK(dmg.size() == 2);
    for (int i = 0; i < 64; ++i) CHECK(window_needs_crop({i * 10, i, i * 10 + 1, i + 1}, dmg, false, false, false));


    // crop_window: [experimental] dirtyWindowsOnly. Off (the default): the decision before F2, one
    // bounding box of all the damage and no look check. On: window_needs_crop.
    const PixelRect between{1000, 500, 1600, 1000};
    const std::vector<PixelRect> scattered{{2700, 0, 2860, 40}, {50, 50, 52, 1200}};
    CHECK(crop_window(between, scattered, false, false, false, false));     // inside the box
    CHECK(!crop_window(between, scattered, false, false, false, true));     // touched by no rect
    CHECK(!crop_window(between, none, false, true, false, false));          // off: look not checked
    CHECK(crop_window(between, none, false, true, false, true));
    CHECK(!crop_window({3000, 0, 3100, 40}, scattered, false, false, false, false));   // outside the box
    for (const bool on : {false, true}) {
        CHECK(crop_window(between, none, true, false, false, on));
        CHECK(crop_window(between, none, false, false, true, on));
        CHECK(!crop_window(between, none, false, false, false, on));
        CHECK(crop_window(win, {{99, 99, 300, 300}}, false, false, false, on));
    }

    std::cout << "wsmac_stream_dirty_tests passed\n";
    return 0;
}
