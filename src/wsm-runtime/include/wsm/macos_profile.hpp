#pragma once
// What differs between the macOS versions WSMac knows (TD-29, TD-23). Slugs are reims-util's.
// Dark mode and accent colours stay with P6 M6.3.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "wsm/vm_paths.hpp"

namespace wsm::runtime {

struct WindowGeometry {   // in guest points; Tahoe's values are window_streamer's measured ones
    int close_w = 90, close_h = 44;
    int btn1_x = 49, btn2_x = 72, btn_y = 26;   // yellow and green; Tahoe: toolbar windows (Calculator)
    int corner_radius = 24;
    int shadow_side = 28, shadow_bottom = 44;
    // The other title-bar layout's yellow and green (Tahoe: plain windows such as Terminal,
    // 38.5/61.5,15.5 in the G1 fixtures); the same as btn* where only one layout was measured.
    int alt_btn1_x = 39, alt_btn2_x = 62, alt_btn_y = 16;
};

// The title-bar corner that holds the three buttons (close_w x close_h from the window's top
// left, guest points): a press there may close the window, and it is never a drag handle.
inline bool in_title_buttons(const WindowGeometry& g, int x, int y) {
    return x >= 0 && y >= 0 && x < g.close_w && y < g.close_h;
}

// The red close button's centre from the window's yellow one (min_x, min_y: found in its frames,
// else the profile's): one button spacing to the left. Windows' Close clicks it (L-119).
inline std::pair<int, int> close_button(const WindowGeometry& g, int min_x, int min_y) {
    return {min_x - (g.btn2_x - g.btn1_x), min_y};
}

// What Windows' Close does on a window: the spot to click (its red button, close_button from the
// yellow centre: measured, else the profile's seed) and whether the app comes to the front first.
// It does when another window covers the button, and when the window's frames never showed the
// buttons: grey, its title-bar layout is unknown, and Tahoe's seed is the toolbar layout, which
// misses a plain window's red button (Terminal: 15,15, not 26,26). In front, its next frame shows
// them in colour; the caller then plans again with the measured centre.
struct ClosePlan {
    bool raise_first = false;
    std::pair<int, int> spot;
};
inline ClosePlan close_plan(const WindowGeometry& g, bool buttons_seen, bool covered, int min_x, int min_y) {
    return {covered || !buttons_seen, close_button(g, min_x, min_y)};
}

// A press on the yellow (8, HTMINBUTTON) or green (9, HTMAXBUTTON) button of a window whose frames
// never showed them (grey since it opened): the window list carries no hint of its title-bar
// layout, so both layouts count. Within 9 points; no layout's button lies in the other's spots.
inline int profile_button_hit(const WindowGeometry& g, int x, int y) {
    auto close_to = [&](int cx, int cy) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 81; };
    if (close_to(g.btn1_x, g.btn_y) || close_to(g.alt_btn1_x, g.alt_btn_y)) return 8;
    if (close_to(g.btn2_x, g.btn_y) || close_to(g.alt_btn2_x, g.alt_btn_y)) return 9;
    return 0;
}

// Minimize and zoom centres found in a window's frame are its own only where one of the profile's
// title-bar layouts puts them. The frame is cut from the guest screen by the window list's
// bounds, and a frame grabbed before the list knows of a new window in front holds that window's
// coloured buttons (beta.1 T2: a Terminal cascaded by 29,29; Close then clicked the front
// window's red button). Nothing found: nothing to take.
inline bool own_title_buttons(const WindowGeometry& g, const std::optional<std::pair<int, int>>& minimize,
                              const std::optional<std::pair<int, int>>& zoom) {
    if (!minimize && !zoom) return false;
    if (minimize && profile_button_hit(g, minimize->first, minimize->second) != 8) return false;
    return !zoom || profile_button_hit(g, zoom->first, zoom->second) == 9;
}

struct Rgb { int r = 0, g = 0, b = 0; };

// Recovery's Utilities > Terminal menu, as fractions of the guest display (Tahoe's measured 872x492).
struct RecoveryMenu {
    double utilities_x = 122.0 / 872, utilities_y = 7.0 / 492;
    double terminal_x = 125.0 / 872, terminal_y = 48.0 / 492;
};

struct MacosProfile {
    std::string slug, name;
    int major = 0;
    bool supported = false;              // setup offers it; false until proven on a real VM (V2)
    uint64_t download_bytes = 0, disk_needed_bytes = 0;
    bool setup_assistant_templates = false;   // setup_assistant.cpp's pixel samples apply
    WindowGeometry geometry;
    bool geometry_verified = false;
    // Recovery Terminal's window background(s); Tahoe's slate is measured (L-311).
    std::vector<Rgb> terminal_backgrounds = {{38, 44, 56}};
    RecoveryMenu menu;
    // reims's guest GPU drivers load on macOS 26.4+ only (K5, ruling 16): true for Tahoe alone;
    // older versions run on the fallback display. Every table row sets it.
    bool reims_metal;
};

const std::vector<MacosProfile>& macos_profiles();
// The graphics a VM of profile p runs (reims-ctl's own values): configured ([runtime] graphics,
// reims-vgpu or vmware-svga) where reims Metal works, else vmware-svga. The one place the fallback
// is decided: setup's create and every start (RuntimeHost) call it.
inline std::string graphics_for(const MacosProfile* p, std::string_view configured) {
    return p && p->reims_metal ? std::string(configured) : "vmware-svga";
}
const MacosProfile* macos_profile(std::string_view slug);   // nullptr when unknown
// Bytes setup needs free: macOS's own download (0 when an offline installer is reused) plus the VM disk.
// The one rule for setup's plan and `quince-debug doctor`.
inline uint64_t setup_disk_needed(const MacosProfile& p, bool offline_installer) {
    return (offline_installer ? 0 : p.download_bytes) + p.disk_needed_bytes;
}
// The slug setup recorded for the instance (config_dir()\macos, H1); nullopt when none or unknown.
// Instances set up before P3 have none and run Tahoe.
std::optional<std::string> recorded_macos(const VmPaths& vm);
// The profile of recorded_macos(vm), else Tahoe's.
const MacosProfile& instance_profile(const VmPaths& vm);
// What is shown for the instance (L-320): the recorded slug; "tahoe" for the default without a
// record (P0 and P1 installed only Tahoe); else "unknown" (an import that named no known version).
std::string instance_macos(const VmPaths& vm);
// The profile's name for instance_macos(vm), or "macOS (version unknown)".
std::string instance_macos_name(const VmPaths& vm);
// The disk size at which macOS counts as fully written (black-screen fallback, L-312): 90 % of
// the profile's disk peak, Tahoe's measured 36 GB of 40 GB.
inline uint64_t fully_written_bytes(const MacosProfile& p) { return p.disk_needed_bytes / 10 * 9; }

} // namespace wsm::runtime
