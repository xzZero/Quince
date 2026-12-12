#pragma once
// Pure rules for the window streamer's guest work (P5), host-tested in wsmac_stream_dirty_tests.
#include "wsm/window_pixels.hpp"   // PixelRect

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// P5 W3 (L-20): WSMac's own first-run work in the guest (prewarm, system icons, the leftover
// cleanup) starts only on a quiet guest: 1-minute load below 4.0 and no user launch waiting for
// its window. After 10 minutes of waiting it starts anyway.
inline bool first_run_work_may_start(double guest_load_1min, bool user_launch_pending, int64_t waited_ms) {
    return (guest_load_1min < 4.0 && !user_launch_pending) || waited_ms >= 600000;
}

// The 1-minute load from macOS's "sysctl -n vm.loadavg" ("{ 2.10 1.50 1.20 }"); nullopt otherwise.
inline std::optional<double> parse_loadavg(std::string_view out) {
    const auto brace = out.find('{');
    if (brace == std::string_view::npos) return std::nullopt;
    const std::string rest(out.substr(brace + 1));
    char* end = nullptr;
    const double load = std::strtod(rest.c_str(), &end);
    if (end == rest.c_str() || load < 0) return std::nullopt;
    return load;
}

// A user launch (app -> when it was asked for, steady ms) holds first-run work until its window
// shows (the streamer then drops it) or for at most 120 s.
inline bool user_launch_pending(const std::map<std::string, int64_t>& launches, int64_t now_ms) {
    for (const auto& [app, asked_ms] : launches)
        if (now_ms - asked_ms < 120000) return true;
    return false;
}

// P5 W4 (L-20): an app asked for at requested_ms that still has no window 45 s later is opened
// once more (attempts counts earlier re-launches of that request).
inline bool should_relaunch(int64_t requested_ms, int64_t now_ms, bool has_window, int attempts) {
    return !has_window && attempts == 0 && now_ms - requested_ms >= 45000;
}


// P5 F2 (TD-27): the area QEMU's VNC server changed since the capture loop last looked, as the
// rects it sent (frame pixels). Past 64 rects the list folds into their bounding box, which still
// holds every change, so a window is never skipped for want of room.
inline void add_damage(std::vector<PixelRect>& damage, PixelRect r) {
    if (r.x0 >= r.x1 || r.y0 >= r.y1) return;
    if (damage.size() < 64) { damage.push_back(r); return; }
    for (const PixelRect& d : damage)
        r = {std::min(r.x0, d.x0), std::min(r.y0, d.y0), std::max(r.x1, d.x1), std::max(r.y1, d.y1)};
    damage.assign(1, r);
}

// P5 F2: crop a window again only if a damage rect touches it or something else its crop depends
// on changed: its geometry (or it has no frame yet), its look (the rects other windows cover, its
// corner radius: stacking, a window moved off it), or a redo (shown while the stack was unsettled).
// Otherwise its last frame is still exact, so the crop, compare and upload are skipped.
inline bool window_needs_crop(PixelRect win, const std::vector<PixelRect>& damage, bool geometry_changed,
                              bool look_changed, bool redo) {
    if (geometry_changed || look_changed || redo) return true;
    for (const PixelRect& d : damage)
        if (d.x0 < win.x1 && win.x0 < d.x1 && d.y0 < win.y1 && win.y0 < d.y1) return true;
    return false;
}

// The capture loop's choice. dirty_windows_only = [experimental] dirtyWindowsOnly (off by default until
// tested on a real VM): window_needs_crop above. Off: the decision before F2, one bounding box of all
// the damage, and no look check.
inline bool crop_window(PixelRect win, const std::vector<PixelRect>& damage, bool geometry_changed, bool look_changed,
                        bool redo, bool dirty_windows_only) {
    if (dirty_windows_only) return window_needs_crop(win, damage, geometry_changed, look_changed, redo);
    if (damage.empty()) return window_needs_crop(win, damage, geometry_changed, false, redo);
    PixelRect box = damage[0];
    for (const PixelRect& d : damage)
        box = {std::min(box.x0, d.x0), std::min(box.y0, d.y0), std::max(box.x1, d.x1), std::max(box.y1, d.y1)};
    return window_needs_crop(win, {box}, geometry_changed, false, redo);
}

// P5 D2: the guest window watcher (JXA, run by osascript). quiet = [experimental] quietWatcher: poll
// every 0.25 s once the window list has been still for 2 s, and read the pasteboard every 300 ms.
// quiet = false returns today's script unchanged. skip_transient ([experimental] textInput, P6 N2b): a
// pasteboard marked org.nspasteboard.TransientType is not sent to the host. Defined in window_streamer.cpp.
std::string window_script(bool quiet, bool skip_transient = false);

} // namespace wsm::runtime
