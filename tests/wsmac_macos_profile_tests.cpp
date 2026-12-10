// P3 V1 (TD-29, TD-23): what differs between macOS versions lives in one table.
#include "wsm/setup_assistant.hpp"
#include "wsm/macos_profile.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using namespace wsm::runtime;
    const MacosProfile* tahoe = macos_profile("tahoe");
    CHECK(tahoe && tahoe->major == 26 && tahoe->supported && tahoe->name == "macOS Tahoe");
    CHECK(tahoe->download_bytes == 19700000000ull && tahoe->disk_needed_bytes == 40000000000ull);
    CHECK(tahoe->setup_assistant_templates && tahoe->geometry_verified);
    // Tahoe's geometry is today's window_streamer constants (TD-23).
    const WindowGeometry& g = tahoe->geometry;
    CHECK(g.close_w == 90 && g.close_h == 44 && g.btn1_x == 49 && g.btn2_x == 72 && g.btn_y == 26);
    CHECK(g.corner_radius == 24 && g.shadow_side == 28 && g.shadow_bottom == 44);
    const MacosProfile* sonoma = macos_profile("sonoma");
    CHECK(sonoma && sonoma->major == 14 && sonoma->supported && !sonoma->geometry_verified);   // V2 T2 2026-12-09: 14.8.9
    const MacosProfile* sequoia = macos_profile("sequoia");
    // V2 T2 2026-12-09: Sequoia 15.8.3 installed end to end (sw_vers, ssh, Metal 3, apps); geometry not wired.
    CHECK(sequoia && sequoia->major == 15 && sequoia->supported && !sequoia->geometry_verified);
    // P3 V2: sizes from Apple's catalog (offline installer plus recovery image), no Tahoe
    // Setup Assistant templates (they would click Tahoe coordinates on another layout).
    CHECK(sequoia->download_bytes == 17000000000ull && sonoma->download_bytes == 15000000000ull);
    CHECK(sequoia->disk_needed_bytes == 37000000000ull && sonoma->disk_needed_bytes == 33000000000ull);
    CHECK(fully_written_bytes(*sonoma) < 30594105344ull);   // measured disk after first sign-in
    CHECK(fully_written_bytes(*sequoia) < 34260320256ull);   // measured disk after first sign-in
    CHECK(!sequoia->setup_assistant_templates && !sonoma->setup_assistant_templates);
    CHECK(sequoia->name == "macOS Sequoia" && sonoma->name == "macOS Sonoma");
    CHECK(macos_profile("ventura") == nullptr && macos_profile("") == nullptr && macos_profile("Tahoe") == nullptr);
    CHECK(macos_profiles().size() == 3);
    // L-311: Recovery's Tahoe-measured values are per profile; the others start from Tahoe's
    // (no source documents their Recovery look) until the V2 T2 run measures them.
    CHECK(sonoma->terminal_backgrounds.empty());   // V2 T2: 27,27,27, inside the desktop's greys as on Sequoia
    CHECK(tahoe->terminal_backgrounds.size() == 1);
    CHECK(tahoe->terminal_backgrounds[0].r == 38 && tahoe->terminal_backgrounds[0].g == 44 && tahoe->terminal_backgrounds[0].b == 56);
    for (const MacosProfile* p : {tahoe, sonoma}) {
        CHECK(p->menu.utilities_x == 122.0 / 872 && p->menu.utilities_y == 7.0 / 492);
        CHECK(p->menu.terminal_x == 125.0 / 872 && p->menu.terminal_y == 48.0 / 492);
    }
    // V2 T2 (Sequoia Recovery 15.6.1): Terminal is 28,28,28, inside the desktop's neutral greys, so
    // no colour may count as Terminal; the new-window probe finds it. Utilities is further left.
    CHECK(sequoia->terminal_backgrounds.empty());
    CHECK(sequoia->menu.utilities_x == 243.0 / 2352 && sequoia->menu.utilities_y == 11.0 / 1330);
    CHECK(sequoia->menu.terminal_x - sequoia->menu.utilities_x == 125.0 / 872 - 122.0 / 872);
    CHECK(sequoia->menu.terminal_y == 48.0 / 492);
    {   // The desktop of that Recovery (19,19,19 and 24,24,24) is no Terminal for Sequoia.
        std::vector<uint8_t> desk(120 * 60 * 3, 19);
        CHECK(!terminal_background_seen(desk.data(), 120, 60, sequoia->terminal_backgrounds));
    }
    // L-312: "macOS fully written" is 90 % of the profile's disk peak: Tahoe's 36 GB.
    CHECK(fully_written_bytes(*tahoe) == 36000000000ull);
    MacosProfile small = *sonoma;
    small.disk_needed_bytes = 30000000000ull;
    CHECK(fully_written_bytes(small) == 27000000000ull);
    {   // P3 V2: an instance's macOS is the slug setup recorded in its config_dir() (H1).
        const auto root = std::filesystem::temp_directory_path() / "wsmac_macos_profile_tests";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        const VmPaths vm = *vm_paths(root, "seq-1");
        CHECK(!recorded_macos(vm));   // nothing recorded
        std::filesystem::create_directories(vm.config_dir());
        std::ofstream(vm.config_dir() / "macos") << "sequoia\n";
        CHECK(recorded_macos(vm) == std::string("sequoia"));
        std::ofstream(vm.config_dir() / "macos") << "ventura\n";
        CHECK(!recorded_macos(vm));   // unknown slugs are not trusted
        CHECK(instance_profile(vm).slug == "tahoe");   // L-313: no known record runs Tahoe
        std::ofstream(vm.config_dir() / "macos") << "sonoma\n";
        CHECK(instance_profile(vm).name == "macOS Sonoma");
        CHECK(instance_macos(vm) == "sonoma" && instance_macos_name(vm) == "macOS Sonoma");
        // L-320: an instance without a known record (an import of an unnamed version) is shown as
        // unknown, never as Tahoe; the default without one is P0/P1's Tahoe.
        std::filesystem::remove(vm.config_dir() / "macos");
        CHECK(instance_macos(vm) == "unknown" && instance_macos_name(vm) == "macOS (version unknown)");
        const VmPaths def = *vm_paths(root, "wsmac-default");
        CHECK(instance_macos(def) == "tahoe" && instance_macos_name(def) == "macOS Tahoe");
        std::filesystem::remove_all(root, ec);
    }
    std::cout << "wsmac_macos_profile_tests passed\n";
    return 0;
}
