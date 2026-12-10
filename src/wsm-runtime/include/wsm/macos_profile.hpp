#pragma once
// What differs between the macOS versions WSMac knows (TD-29, TD-23). Slugs are reims-util's.
// Dark mode and accent colours stay with P6 M6.3.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wsm/vm_paths.hpp"

namespace wsm::runtime {

struct WindowGeometry {   // in guest points; Tahoe's values are window_streamer's measured ones
    int close_w = 90, close_h = 44;
    int btn1_x = 49, btn2_x = 72, btn_y = 26;
    int corner_radius = 24;
    int shadow_side = 28, shadow_bottom = 44;
};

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
};

const std::vector<MacosProfile>& macos_profiles();
const MacosProfile* macos_profile(std::string_view slug);   // nullptr when unknown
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
