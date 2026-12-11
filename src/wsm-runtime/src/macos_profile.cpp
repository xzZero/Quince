#include "wsm/macos_profile.hpp"

#include <fstream>

namespace wsm::runtime {

const std::vector<MacosProfile>& macos_profiles() {
    // Sequoia and Sonoma: unsupported and Tahoe's geometry, unverified, until V2's T2 runs. Their
    // download is reims-util's offline installer (Apple's catalog 2026-12-08: 15.8.3 14.6 GiB,
    // 14.8.9 12.7 GiB) plus the recovery image, rounded up; the disk peak is Tahoe's measured one.
    // No Setup Assistant templates: those are Tahoe screens and would click Tahoe coordinates.
    // Recovery's Terminal colour and menu positions start from Tahoe's: no pinned source (reims,
    // reims-util, WSM history) documents 14 or 15 Recovery; V2 T2 measures them (L-311).
    // Sequoia, measured in its Recovery 15.6.1 (V2 T2, 2352x1330): Terminal is 28,28,28, inside
    // the desktop's neutral greys (19-41), so no colour counts as Terminal there and the new-window
    // probe finds it; the Utilities title is centred at 243,11. The Terminal item's offset below
    // the title is Tahoe's (that menu was not seen open).
    // Sequoia is supported since its V2 T2 install (2026-12-09: 15.8.3 24H241, installer image
    // 16.85 GB, disk.qcow2 34.26 GB after first sign-in, so 37 GB needed and "fully written" at
    // 33.3 GB).
    // Window buttons on 14 and 15 (V2 T2 and A2-5 T2, L-313): close 13.5,13.5 (Sequoia's
    // Calculator 18.5,18.5), buttons 20 apart, so yellow 34,14 and green 54,14; the corner region
    // reaches 18 past the green button as Tahoe's does (72x32 covers Calculator's too).
    // Sonoma likewise (2026-12-09: 14.8.9 23J631, installer image 14.71 GB, disk.qcow2 30.59 GB,
    // so 33 GB needed, "fully written" at 29.7 GB). Its Recovery Terminal is 27,27,27, inside the
    // desktop's greys as on Sequoia, so no colour; Shift+Cmd+T opened it, so its menu positions
    // (Tahoe's) were never used.
    // reims_metal (K5): reims's guest GPU drivers load on 26.4+ only, so Sequoia and Sonoma run on
    // the fallback display (vmware-svga).
    // Toolbar windows draw them lower: Sequoia's System Settings 45.5/65.5,25.5 (G1 fixtures).
    // Sonoma has no toolbar-window fixture yet, so it keeps the one layout measured.
    static const WindowGeometry kSmallButtons{.close_w = 72, .close_h = 32, .btn1_x = 34, .btn2_x = 54, .btn_y = 14,
                                              .alt_btn1_x = 34, .alt_btn2_x = 54, .alt_btn_y = 14};
    static const WindowGeometry kSequoia{.close_w = 72, .close_h = 32, .btn1_x = 34, .btn2_x = 54, .btn_y = 14,
                                         .alt_btn1_x = 46, .alt_btn2_x = 66, .alt_btn_y = 26};
    static const std::vector<MacosProfile> table = {
        {"tahoe", "macOS Tahoe", 26, true, 19700000000ull, 40000000000ull, true, WindowGeometry{}, true, {{38, 44, 56}}, RecoveryMenu{}, true},
        {"sequoia", "macOS Sequoia", 15, true, 17000000000ull, 37000000000ull, false, kSequoia, true, {},
         RecoveryMenu{243.0 / 2352, 11.0 / 1330, 243.0 / 2352 + (125.0 / 872 - 122.0 / 872), 48.0 / 492}, false},
        {"sonoma", "macOS Sonoma", 14, true, 15000000000ull, 33000000000ull, false, kSmallButtons, true, {}, RecoveryMenu{}, false},
    };
    return table;
}

const MacosProfile* macos_profile(std::string_view slug) {
    for (const auto& p : macos_profiles())
        if (p.slug == slug) return &p;
    return nullptr;
}

std::optional<std::string> recorded_macos(const VmPaths& vm) {
    std::string slug;
    std::ifstream(vm.config_dir() / "macos") >> slug;
    if (macos_profile(slug)) return slug;
    return std::nullopt;
}

const MacosProfile& instance_profile(const VmPaths& vm) {
    return *macos_profile(recorded_macos(vm).value_or("tahoe"));
}

std::string instance_macos(const VmPaths& vm) {
    return recorded_macos(vm).value_or(vm.is_default() ? "tahoe" : "unknown");
}

std::string instance_macos_name(const VmPaths& vm) {
    const MacosProfile* p = macos_profile(instance_macos(vm));
    return p ? p->name : "macOS (version unknown)";
}

} // namespace wsm::runtime
