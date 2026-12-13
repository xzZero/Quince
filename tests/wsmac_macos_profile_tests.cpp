// P3 V1 (TD-29, TD-23): what differs between macOS versions lives in one table.
#include "wsm/setup_assistant.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/reims_contract.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>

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
    CHECK(sonoma && sonoma->major == 14 && sonoma->supported && sonoma->geometry_verified);   // V2 T2 2026-12-09: 14.8.9
    const MacosProfile* sequoia = macos_profile("sequoia");
    // V2 T2 2026-12-09: Sequoia 15.8.3 installed end to end (sw_vers, ssh, Metal 3, apps).
    CHECK(sequoia && sequoia->major == 15 && sequoia->supported && sequoia->geometry_verified);
    // A2-5 (L-313): 14 and 15 buttons measured in V2 T2 and A2-5 T2: close 13.5,13.5 (Sequoia's
    // Calculator 18.5,18.5), 20 apart. The yellow and green defaults are the common layout.
    for (const MacosProfile* p : {sonoma, sequoia}) {
        const WindowGeometry& s = p->geometry;
        CHECK(s.btn1_x == 34 && s.btn2_x == 54 && s.btn_y == 14);
        CHECK(in_title_buttons(s, 13, 13) && in_title_buttons(s, 58, 18) && in_title_buttons(s, 64, 24));   // Calculator's green
        CHECK(!in_title_buttons(s, 80, 20) && !in_title_buttons(s, 20, 40));   // Tahoe's region was 90x44
    }
    CHECK(in_title_buttons(g, 89, 43) && !in_title_buttons(g, 90, 10) && !in_title_buttons(g, -1, 10));
    // L-119 (A2-5 RC T2): Windows' Close clicks the red button, one button spacing left of the
    // window's yellow one (found in its frames, else the profile's), never the title bar's centre.
    CHECK(close_button(g, g.btn1_x, g.btn_y) == std::make_pair(26, 26));
    CHECK(close_button(sonoma->geometry, 34, 14) == std::make_pair(14, 14));
    CHECK(close_button(sequoia->geometry, 38, 18) == std::make_pair(18, 18));   // Sequoia's Calculator
    // Both title-bar layouts, from the yellow centre find_title_buttons measures on the G1
    // frames (tests/wsmac_window_pixels_tests.cpp): the red button sits at 15.5,15.5 in Tahoe's plain
    // Terminal, 25.5,25.5 in its toolbar Calculator and in Sequoia's System Settings.
    CHECK(close_button(tahoe->geometry, 38, 15) == std::make_pair(15, 15));     // Tahoe Terminal
    CHECK(close_button(tahoe->geometry, 48, 25) == std::make_pair(25, 25));     // Tahoe Calculator
    CHECK(close_button(sequoia->geometry, 45, 25) == std::make_pair(25, 25));   // Sequoia Settings
    {   // Close on a window: a seen window whose red button is free is clicked at once, where its
        // frames showed the buttons (unchanged). One never seen active (grey buttons, layout
        // unknown) comes to the front first, as a covered one does: its fresh frame shows the
        // buttons, so Tahoe's Terminal is closed at 15,15, not at the toolbar seed 26,26.
        const ClosePlan seen = close_plan(g, true, false, 38, 15);
        CHECK(!seen.raise_first && seen.spot == std::make_pair(15, 15));
        const ClosePlan covered = close_plan(g, true, true, 48, 25);
        CHECK(covered.raise_first && covered.spot == std::make_pair(25, 25));
        const ClosePlan grey = close_plan(g, false, false, g.btn1_x, g.btn_y);
        CHECK(grey.raise_first && grey.spot == std::make_pair(26, 26));   // the seed, if still unseen
        CHECK(close_plan(g, false, true, g.btn1_x, g.btn_y).raise_first);
    }
    {   // beta.1 T2: buttons found in a window's frame are its own only where one of the profile's
        // title-bar layouts puts them. A frame grabbed before the window list knew of a new window
        // in front held that window's coloured buttons (Tahoe Terminal cascaded by 29,29: they
        // showed at 67,44 / 90,44), and Close then clicked the front window's red button.
        using P = std::optional<std::pair<int, int>>;
        CHECK(own_title_buttons(g, P{{38, 15}}, P{{61, 15}}));           // Tahoe Terminal
        CHECK(own_title_buttons(g, P{{48, 25}}, P{{71, 25}}));           // Tahoe Calculator
        CHECK(own_title_buttons(g, P{{38, 15}}, std::nullopt));
        CHECK(own_title_buttons(sequoia->geometry, P{{38, 18}}, P{{58, 18}}));   // Sequoia Calculator
        CHECK(own_title_buttons(sequoia->geometry, P{{45, 25}}, P{{65, 25}}));   // Sequoia Settings
        CHECK(own_title_buttons(sonoma->geometry, P{{33, 13}}, P{{53, 13}}));    // Sonoma Terminal
        CHECK(!own_title_buttons(g, P{{67, 44}}, P{{90, 44}}));          // the cascaded window in front
        CHECK(!own_title_buttons(g, std::nullopt, P{{90, 44}}));
        CHECK(!own_title_buttons(g, P{{38, 15}}, P{{90, 44}}));
        CHECK(!own_title_buttons(g, std::nullopt, std::nullopt));
    }
    {   // A window never seen active shows grey buttons, and the window list carries no hint of
        // its title-bar layout, so both measured layouts are the buttons (frames in
        // tests/wsmac_window_pixels_tests.cpp): minimize 8, zoom 9, close and an empty title bar 0.
        struct Click { const MacosProfile* p; const char* window; int x, y, hit; };
        const Click clicks[] = {
            {tahoe, "Terminal", 38, 15, 8}, {tahoe, "Terminal", 61, 15, 9}, {tahoe, "Terminal", 15, 15, 0},
            {tahoe, "Calculator", 48, 25, 8}, {tahoe, "Calculator", 71, 25, 9}, {tahoe, "Calculator", 25, 25, 0},
            {sequoia, "Terminal", 33, 13, 8}, {sequoia, "Terminal", 53, 13, 9}, {sequoia, "Terminal", 13, 13, 0},
            {sequoia, "Calculator", 38, 18, 8}, {sequoia, "Calculator", 58, 18, 9}, {sequoia, "Calculator", 18, 18, 0},
            {sequoia, "Settings", 45, 25, 8}, {sequoia, "Settings", 65, 25, 9}, {sequoia, "Settings", 25, 25, 0},
            {sonoma, "Terminal", 33, 13, 8}, {sonoma, "Terminal", 53, 13, 9}, {sonoma, "Terminal", 13, 13, 0},
            {tahoe, "title", 150, 14, 0}, {sequoia, "title", 150, 14, 0}, {sonoma, "title", 150, 14, 0},
        };
        for (const Click& c : clicks)
            if (profile_button_hit(c.p->geometry, c.x, c.y) != c.hit) {
                std::cerr << c.p->slug << " " << c.window << " at " << c.x << "," << c.y << "\n";
                CHECK(false);
            }
    }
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
        const VmPaths def = *vm_paths(root, "quince-default");
        CHECK(instance_macos(def) == "tahoe" && instance_macos_name(def) == "macOS Tahoe");
        std::filesystem::remove_all(root, ec);
    }
    // K5 (ruling 16): reims's guest GPU drivers load on macOS 26.4+ only; older versions get the fallback display.
    CHECK(macos_profile("tahoe")->reims_metal);
    CHECK(!macos_profile("sequoia")->reims_metal);
    CHECK(!macos_profile("sonoma")->reims_metal);
    CHECK(reims_catalog_has("tahoe") && !reims_catalog_has("sonoma"));
    CHECK(graphics_for(macos_profile("sequoia"), "reims-vgpu") == "vmware-svga");
    CHECK(graphics_for(macos_profile("tahoe"), "reims-vgpu") == "reims-vgpu");
    CHECK(graphics_for(macos_profile("tahoe"), "vmware-svga") == "vmware-svga");
    CHECK(graphics_for(nullptr, "reims-vgpu") == "vmware-svga");
    std::cout << "wsmac_macos_profile_tests passed\n";
    return 0;
}
