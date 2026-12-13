#include "wsm/product.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/setup_assistant.hpp"
#include "wsm/setup_memory.hpp"
#include "wsm/qemu_extra_args.hpp"
#include "wsm/recovery_script.hpp"
#include "wsm/setup_resume.hpp"
#include "wsm/diagnostic_output.hpp"
#include "wsm/reims_registry.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/vm_health.hpp"
#include "wsm/runtime_idle.hpp"
#include "wsm/runtime_desktop.hpp"
#include "wsm/window_pixels.hpp"
#include "wsm/input_batches.hpp"
#include "wsm/window_focus.hpp"
#include "wsm/ssh_port.hpp"
#include "setup_assistant_frames.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

namespace wsm::runtime {
bool change_runtime_password_with_runner(const std::string&, const std::string&, std::string&,
                                         int (*)(const std::string&, const std::string&));
bool reconcile_runtime_password_with_runner(const std::string&, std::string&,
                                            int (*)(const std::string&, const std::string&));
}
namespace fs = std::filesystem;
static int guest_result = 0;
static int probe_result = 0;
static std::string captured_script;
int fake_guest(const std::string&, const std::string& script) {
    if (script == "exit 0\n") return probe_result;
    captured_script = script;
    if (const char* capture = std::getenv("WSM_TEST_CAPTURE_PATH")) std::ofstream(capture, std::ios::binary) << script;
    return guest_result;
}
#define CHECK(x) do { if (!(x)) { std::cerr << "Failed at line " << __LINE__ << ": " #x "\n"; return 1; } } while (0)

int main() {
    using namespace wsm::runtime;
    const FocusBounds focus_target{100,100,500,400,0};
    CHECK(!guest_point_covered(200,108,0,{{400,200,500,400,1}}));
    CHECK(guest_point_covered(200,108,0,{{100,100,500,400,1}}));
    CHECK((visible_title_point(focus_target, {}, 1920,1080) == std::pair<int,int>{350,108}));
    CHECK(!visible_title_point(focus_target, {{0,0,1920,1080,1}},1920,1080));
    const auto exposed = visible_title_point(focus_target, {{300,100,200,400,1}},1920,1080);
    CHECK(exposed && !guest_point_covered(exposed->first, exposed->second,0,{{300,100,200,400,1}}));
    CHECK(gui_open_command("com.apple.Safari").find("asuser") != std::string::npos);
    CHECK(gui_open_command("/Applications/Alice's App.app").find("'\\''") != std::string::npos);
    const auto clicks = synchronized_input_batches({"Mold-position", "Mclick-position", "Eleft-down", "Eleft-up", "Eright-down", "Eright-up"});
    CHECK(clicks.size() == 4 && clicks[0] == "click-position,left-down");
    CHECK(clicks[1] == "left-up" && clicks[2] == "right-down" && clicks[3] == "right-up");
    CHECK(synchronized_input_batches({"Mfirst", "Mlast"}) == std::vector<std::string>{"last"});
    CHECK(pick_free_ssh_port(0) > 0);
    {   // L-214: a service listening on [::1]:p only makes p busy too (skipped without IPv6 loopback).
        const int v6 = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const int v6only = 1;
        if (v6 >= 0) setsockopt(v6, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof v6only);
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_loopback;
        socklen_t len = sizeof(a);
        if (v6 >= 0 && bind(v6, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && listen(v6, 1) == 0 &&
            getsockname(v6, reinterpret_cast<sockaddr*>(&a), &len) == 0) {
            const bool busy = !tcp_port_free(ntohs(a.sin6_port));
            close(v6);
            CHECK(busy);
        } else {
            std::cout << "IPv6 loopback unavailable: L-214 check skipped\n";
            if (v6 >= 0) close(v6);
        }
    }
    {
        const std::string up = "{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"wheel-up\"}},{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"wheel-up\"}}";
        const std::string down = "{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"wheel-down\"}},{\"type\":\"btn\",\"data\":{\"down\":false,\"button\":\"wheel-down\"}}";
        // Same-direction notches share one report; a direction change or a click starts a new one.
        const auto wheel = synchronized_input_batches({"Mpos", "W" + up, "W" + up, "W" + up, "W" + down, "Eleft-down", "W" + up});
        CHECK(wheel.size() == 4);
        CHECK(wheel[0] == "pos," + up + "," + up + "," + up);
        CHECK(wheel[1] == down && wheel[2] == "left-down" && wheel[3] == up);
        std::deque<std::string> many;
        for (int i = 0; i < 20; ++i) many.push_back("W" + up);
        CHECK(synchronized_input_batches(many).size() == 2);   // at most 12 notches per report
        InputCadence wc;
        CHECK(InputCadence::interval(up) == 4);
        wc.delivered(up, 1000);
        CHECK(wc.wait_ms(up, 1001) == 3);
    }
    CHECK(input_key_code("{\"key\":{\"type\":\"qcode\",\"data\":\"a\"}}") == "a");
    CHECK(input_key_code("{\"type\":\"btn\"}").empty());
    CHECK(is_guest_app_path("/System/Library/CoreServices/Finder.app"));
    CHECK(!is_guest_app_path("/System/Library/CoreServices/../Other.app"));
    InputCadence cadence;
    const std::string key_a = "{\"key\":{\"type\":\"qcode\",\"data\":\"a\"}}";
    CHECK(cadence.wait_ms(key_a, 100) == 0);
    cadence.delivered(key_a, 100);
    CHECK(cadence.wait_ms(key_a, 101) == 1);   // keyboard polled every 1 ms: 2 ms apart
    CHECK(cadence.wait_ms(key_a, 102) == 0);
    CHECK(cadence.wait_ms(key_a, 300) == 0); // normal typing never sleeps
    CHECK(cadence.wait_ms("{\"type\":\"abs\"}", 102) == 0);
    CHECK(cadence.wait_ms("{\"down\":true}", 102) == 0); // pointer independent of keyboard
    CHECK(InputCadence::interval("{\"type\":\"btn\",\"data\":{\"down\":true,\"button\":\"left\"}}") == 3);
    CHECK(released_input_events({"a"}).find("\"down\":true") == std::string::npos);
    CHECK(released_input_events({"a"}).find("\"data\":\"a\"") != std::string::npos);
    std::vector<uint8_t> corner_pixels(80 * 60 * 4, 255);
    round_window_pixels(corner_pixels.data(), 80, 60, 24);
    CHECK(corner_pixels[3] == 0 && corner_pixels[(80 * 60 - 1) * 4 + 3] == 0);
    CHECK(corner_pixels[(30 * 80 + 40) * 4 + 3] == 255);
    std::vector<uint8_t> dark_pixels(80 * 60 * 4, 0);
    for (size_t i = 3; i < dark_pixels.size(); i += 4) dark_pixels[i] = 255;
    round_window_pixels(dark_pixels.data(), 80, 60, 24);
    CHECK(dark_pixels[(24 * 80 + 24) * 4 + 3] == 255);
    for (size_t i = 0; i < corner_pixels.size(); i += 4) CHECK(corner_pixels[i] <= corner_pixels[i+3]);
    CHECK(desktop_elapsed_seconds(" 03:01\n") == 181);
    CHECK(desktop_elapsed_seconds("01:02:03") == 3723);
    CHECK(desktop_elapsed_seconds("2-00:00:01") == 172801);
    CHECK(desktop_elapsed_seconds("bad") == -1);
    CHECK(desktop_elapsed_seconds("00:99") == -1);
    CHECK(!account_recovery_due(29)); CHECK(account_recovery_due(30));
    CHECK(!window_watcher_timed_out(119999, false)); CHECK(window_watcher_timed_out(120000, false));
    CHECK(!window_watcher_timed_out(14999, true)); CHECK(window_watcher_timed_out(15000, true));
    CHECK(!runtime_idle_ready(true, false, 0, false, 900000, 900000)); // SSH/old session alone is not an idle desktop.
    CHECK(!runtime_idle_ready(false, true, 0, false, 900000, 900000));
    CHECK(!runtime_idle_ready(true, true, 1, false, 900000, 900000));
    CHECK(!runtime_idle_ready(true, true, 0, true, 900000, 900000));
    CHECK(!runtime_idle_ready(true, true, 0, false, 180000, 900000));
    CHECK(runtime_idle_ready(true, true, 0, false, 180001, 900000));
    CHECK(!runtime_idle_ready(true, true, 0, false, 200000, 30000));   // a wsmac session sent a keep-alive 30 s ago
    CHECK(runtime_idle_ready(true, true, 0, false, 200000, 100000));   // none for 100 s: a crashed CLI no longer holds it
    CHECK(!runtime_idle_ready(true, true, 0, false, 200000, 89999));
    {   // L-205: quinced's own app-sync scan (one ssh call every ~20 s) is not user activity.
        const auto first_pause = [](const std::function<bool(int64_t)>& idle_at, const std::function<bool(int64_t)>& hold_at) {
            int64_t since = 0;
            for (int64_t t = 5000; t <= 15 * 60 * 1000; t += 5000)   // the supervisor's 5 s ticks
                if (idle_pause_due(since, t, idle_at(t), hold_at(t))) return t;
            return int64_t{-1};
        };
        const auto always = [](int64_t) { return true; };
        const auto never = [](int64_t) { return false; };
        CHECK(first_pause(always, never) == 190000);
        // A 1.5 s scan every 21 s: a tick lands inside one every 105 s. The VM still pauses ~3 min in.
        CHECK(first_pause(always, [](int64_t t) { return t % 21000 < 1500; }) == 195000);
        // A scan running at the due tick defers the pause (never pause mid-call); it does not restart the timer.
        CHECK(first_pause(always, [](int64_t t) { return t == 190000; }) == 195000);
        // User activity (a command, a session's keep-alive, a forward) every 2 min keeps it awake.
        CHECK(first_pause([](int64_t t) { return t % 120000 != 0; }, never) == -1);
    }
    {   // P2-JOBS: API jobs and route guest commands count as busy (api_work); app sync still does not.
        CHECK(!runtime_busy(false, false, false, nullptr));
        CHECK(runtime_busy(false, false, true, nullptr));
        std::atomic<int> n{0};
        {   BusyGuard a(n); BusyGuard b(n); CHECK(n == 2); }
        CHECK(n == 0);
        try { BusyGuard g(n); CHECK(n == 1); throw 1; } catch (int) {}
        CHECK(n == 0);   // an exception still releases the guard
    }
    CHECK(!compact_requested("after setup\n"));
    CHECK(compact_requested("asked\n"));
    CHECK(!maintenance_can_shutdown(3, 4, true, 0, false)); // A launch during maintenance cancels shutdown.
    CHECK(!maintenance_can_shutdown(3, 3, false, 0, false));
    CHECK(maintenance_can_shutdown(3, 3, true, 0, false));
    const std::string legacy_launch = "19:16:10 guest$ A=/Applications/Install.app; \"$A/Contents/Resources/startosinstall\" --agreetolicense --volume \"$V\"\n";
    CHECK(legacy_install_needs_resume(legacy_launch + "22:20:23 [booting] Starting the macOS installer\n22:22:18 [failed] WSM couldn't take control of the macOS installer.\n"));
    CHECK(!legacy_install_needs_resume("[booting] Starting the macOS installer\n"));
    CHECK(!legacy_install_needs_resume(legacy_launch + "[failed] The macOS installer reported an error before first boot.\n"));
    CHECK(!legacy_install_needs_resume(legacy_launch + "[first_boot] Setting up macOS\n"));
    CHECK(!legacy_install_needs_resume(legacy_launch + "[downloading] Downloading macOS\n"));
    // L-19: the 2026-12-07 log, failed at first boot: the retry must keep the installed disk.
    const std::string installed_log = "21:11:13 [copying] Copying the installer\n21:15:41 [installing] Installing macOS\n"
        "22:27:58 [first_boot] Setting up macOS for WSMac\n22:54:05 [failed] WSMac couldn't start macOS's recovery system\n"
        "22:54:25 [preparing] Checking this PC\n22:54:26 [booting] Starting the macOS installer\n";
    CHECK(legacy_install_complete(installed_log));
    CHECK(!legacy_install_complete(installed_log + "23:00:00 [disk] Preparing the disk\n"));
    CHECK(!legacy_install_complete(installed_log + "23:00:00 [downloading] Downloading macOS\n"));
    CHECK(!legacy_install_complete("21:15:41 [installing] Installing macOS\n"));
    CHECK(!legacy_install_complete(""));
    CHECK(recovery_script_cksum("123456789") == 930766865u);
    CHECK(recovery_script_cksum("") == 4294967295u);
    const auto transfer = recovery_script_transfer(std::string(6000, 'x'), "/tmp/test-script.sh");
    CHECK(transfer.size() < 7500);
    size_t line_start = 0;
    while (line_start < transfer.size()) {
        const auto end = transfer.find('\n', line_start);
        CHECK((end == std::string::npos ? transfer.size() : end) - line_start < 512);
        line_start = end == std::string::npos ? transfer.size() : end + 1;
    }
    const auto quotes = recovery_script_transfer(std::string(1000, '\''), "/tmp/test-script.sh");
    for (size_t start = 0; start < quotes.size();) {
        const auto end = quotes.find('\n', start);
        CHECK((end == std::string::npos ? quotes.size() : end) - start < 512);
        start = end == std::string::npos ? quotes.size() : end + 1;
    }
    CHECK(!setup_action_clickable(SetupAssistantStep::WelcomePending));
    CHECK(!setup_action_clickable(SetupAssistantStep::Unknown));
    CHECK(setup_action_clickable(SetupAssistantStep::Welcome));
    CHECK(!welcome_restart_due(true, false, 119));
    CHECK(welcome_restart_due(true, false, 120));
    CHECK(!welcome_restart_due(false, false, 1200));
    CHECK(!welcome_restart_due(true, true, 1200));
    CHECK(!first_sign_in_restart_due(true, false, 119, 179));
    CHECK(first_sign_in_restart_due(true, false, 120, 0));
    CHECK(first_sign_in_restart_due(true, false, 0, 180));
    CHECK(!first_sign_in_restart_due(false, false, 1200, 1200));
    CHECK(!first_sign_in_restart_due(true, true, 1200, 1200));
    CHECK(setup_memory_mib(8077) == 4096);
    CHECK(qemu_extra_arg("dir=C:/Users/Alice Smith/payload") == "'dir=C:/Users/Alice Smith/payload'");
    CHECK(qemu_extra_arg("O'Neil") == "'O'\\''Neil'");
    CHECK(qemu_option_path("C:\\Users\\Alice, Smith") == "C:/Users/Alice,, Smith");
    CHECK(payload_extra_args("C:/Users/Alice Smith/payload").find("-drive 'if=none,id=wsmpayload,driver=vvfat,dir=C:/Users/Alice Smith/payload,") == 0);
    CHECK(setup_memory_mib(16384) == 5120);
    CHECK(setup_memory_mib(8077, "memory_mib = 5120\n") == 5120);
    CHECK(setup_memory_mib(16384, "memory_mib=8192 # existing runtime\n") == 8192);
    CHECK(!setup_commit_available(4096ull * 1024 * 1024, 4096));
    CHECK(setup_commit_available(4352ull * 1024 * 1024, 4096));
    CHECK(is_guest_app_path("/Applications/Sketch.app"));
    CHECK(is_guest_app_path("/Applications/Alice's App (2).app"));
    CHECK(is_guest_app_path("/Applications/Glazba Čarobnjak.app"));
    CHECK(!is_guest_app_path("/Applications/../tmp/Not.app"));
    CHECK(!is_guest_app_path("/Applications/Bad\nName.app"));
    CHECK(!is_guest_app_path("/tmp/Not.app"));
    CHECK(guest_app_name("/Applications/Alice's App.app") == "Alice's App");
    CHECK(guest_shell_quote("a'b") == "'a'\\''b'");
    CHECK(guest_command_base64("hello") == "aGVsbG8=");

    const struct { std::string_view file; SetupAssistantStep step; int x, y; } screens[] = {
        {"country", SetupAssistantStep::Country, 0, 0},
        {"country_25g342", SetupAssistantStep::Country, 0, 0},
        {"country_tahoe_hidpi", SetupAssistantStep::Country, 0, 0},
        {"update", SetupAssistantStep::Update, 325, 414},
        {"account", SetupAssistantStep::Account, 335, 401},
        {"apple_account", SetupAssistantStep::AppleAccount, 335, 402},
        {"apple_account_inner", SetupAssistantStep::AppleAccount, 335, 402},
        {"account_menu", SetupAssistantStep::AccountMenu, 335, 429},
        {"account_menu_tahoe", SetupAssistantStep::AccountMenu, 335, 429},
        {"account_confirm", SetupAssistantStep::AccountConfirm, 509, 331},
        {"account_confirm_tahoe", SetupAssistantStep::AccountConfirm, 509, 331},
        {"age_range", SetupAssistantStep::AgeRange, 480, 382},
        {"age_range_tahoe", SetupAssistantStep::AgeRange, 480, 379},
        {"analytics_tahoe", SetupAssistantStep::Analytics, 637, 404},
        {"filevault", SetupAssistantStep::FileVault, 566, 401},
        {"filevault_confirm", SetupAssistantStep::FileVaultConfirm, 510, 306},
        {"filevault_confirm_tahoe", SetupAssistantStep::FileVaultConfirm, 510, 306},
        {"welcome", SetupAssistantStep::Welcome, 480, 481},
        {"welcome_tahoe", SetupAssistantStep::Welcome, 480, 477},
        {"welcome_pending", SetupAssistantStep::WelcomePending, 0, 0},
        {"welcome_pending_tahoe", SetupAssistantStep::WelcomePending, 0, 0},
        {"normal_app", SetupAssistantStep::Unknown, 0, 0},
    };
    for (const auto& s : screens) {
        const int width = 160, height = 90;
        const auto pixels = s.file == "normal_app" ? sa_frames::normal_app(1920, 1080) : sa_frames::screen(s.file);
        CHECK(pixels.size() == static_cast<size_t>(width) * height * 3);
        const auto action = recognize_setup_assistant(pixels.data(), width, height);
        if (action.step != s.step) { std::cerr << "setup frame mismatch: " << s.file << " got " << static_cast<int>(action.step) << " expected " << static_cast<int>(s.step) << "\n"; return 1; }
        CHECK(action.x == s.x * 32767 / 960 && action.y == s.y * 32767 / 540);
        if (s.step == SetupAssistantStep::Country) {
            for (int offset : {-2, 2}) {
                std::vector<uint8_t> shifted(pixels.size(), 193);
                for (int y = 4; y < height - 4; ++y) for (int x = 4; x < width - 4; ++x)
                    for (int c = 0; c < 3; ++c)
                        shifted[((y + offset) * width + x + offset) * 3 + c] = pixels[(y * width + x) * 3 + c];
                CHECK(recognize_setup_assistant(shifted.data(), width, height).step == SetupAssistantStep::Country);
            }
        }
    }
    CHECK(recognize_setup_assistant(nullptr, 0, 0).step == SetupAssistantStep::Unknown);
    {
        // A popup leaves its parent screen unchanged: the parent alone is the parent, the popup over it
        // (account_menu is the parent plus the popup's crop) reads as the popup.
        const auto parent_alone = sa_frames::screen("apple_account");
        CHECK(recognize_setup_assistant(parent_alone.data(), 160, 90).step == SetupAssistantStep::AppleAccount);
        const auto parent = sa_frames::screen("account_menu");
        CHECK(parent.size() == 160 * 90 * 3);
        CHECK(recognize_setup_assistant(parent.data(), 160, 90).step == SetupAssistantStep::AccountMenu);
        const auto normal_app_frame = sa_frames::normal_app(1920, 1080);
        CHECK(recognize_setup_assistant(parent.data(), 160, 90).step == SetupAssistantStep::AccountMenu);

        // Centered-card cross-resolution tests: macOS Setup Assistant draws its 800x600 card at
        // fixed 1x pixel size centered on any guest resolution (e.g. 1744x984 vs 1818x1033 vs 1920x1080 vs 2560x1440).
        auto project_centered = [](const std::vector<uint8_t>& src160, int src_w, int src_h, int dst_w, int dst_h,
                                   int shift_x = 0, int shift_y = 0) {
            std::vector<uint8_t> dst(static_cast<size_t>(dst_w) * dst_h * 3, 193);
            const int ox = (dst_w - src_w) / 2 + shift_x;
            const int oy = (dst_h - src_h) / 2 + shift_y;
            for (int y = 0; y < 90; ++y) {
                const int py0 = oy + y * src_h / 90, py1 = oy + (y + 1) * src_h / 90;
                for (int x = 0; x < 160; ++x) {
                    const int px0 = ox + x * src_w / 160, px1 = ox + (x + 1) * src_w / 160;
                    const uint8_t* p = &src160[(y * 160 + x) * 3];
                    for (int py = py0; py < py1; ++py) {
                        if (py < 0 || py >= dst_h) continue;
                        for (int px = px0; px < px1; ++px) {
                            if (px < 0 || px >= dst_w) continue;
                            const size_t off = (static_cast<size_t>(py) * dst_w + px) * 3;
                            dst[off] = p[0]; dst[off + 1] = p[1]; dst[off + 2] = p[2];
                        }
                    }
                }
            }
            return dst;
        };
        // 1744x984 templates (Update, AgeRange) recognized on a 1920x1080 display with remapped click targets.
        const auto update_on_1080 = project_centered(sa_frames::screen("update"), 1744, 984, 1920, 1080);
        const auto update_action = recognize_setup_assistant(update_on_1080.data(), 1920, 1080);
        CHECK(update_action.step == SetupAssistantStep::Update);
        CHECK(update_action.x > 11300 && update_action.x < 11900 && update_action.y > 24000 && update_action.y < 24800);

        const auto age_on_1080 = project_centered(sa_frames::screen("age_range"), 1744, 984, 1920, 1080);
        const auto age_action = recognize_setup_assistant(age_on_1080.data(), 1920, 1080);
        CHECK(age_action.step == SetupAssistantStep::AgeRange);
        CHECK(age_action.x > 16200 && age_action.x < 16600 && age_action.y > 22200 && age_action.y < 23000);

        // Windows-taskbar-clamped 1818x1033 display with off-center (+5px vertical, -3px horizontal) card shift.
        const auto country_on_1818 = project_centered(sa_frames::screen("country_25g342"), 1920, 1080, 1818, 1033, -3, 5);
        CHECK(recognize_setup_assistant(country_on_1818.data(), 1818, 1033).step == SetupAssistantStep::Country);
        const auto update_on_1818 = project_centered(sa_frames::screen("update"), 1744, 984, 1818, 1033, -3, 5);
        CHECK(recognize_setup_assistant(update_on_1818.data(), 1818, 1033).step == SetupAssistantStep::Update);

        // 16:10 (1920x1200) and 21:9 ultrawide (3440x1440) displays with non-16:9 aspect ratios.
        const auto country_on_1200 = project_centered(sa_frames::screen("country_25g342"), 1920, 1080, 1920, 1200, 0, 12);
        CHECK(recognize_setup_assistant(country_on_1200.data(), 1920, 1200).step == SetupAssistantStep::Country);
        const auto country_on_ultrawide = project_centered(sa_frames::screen("country_25g342"), 1920, 1080, 3440, 1440, 0, 10);
        CHECK(recognize_setup_assistant(country_on_ultrawide.data(), 3440, 1440).step == SetupAssistantStep::Country);

        // 1920x1080 templates (Country 25G342, AppleAccount, AccountMenu popup, FileVault) on 1744x984 & 2560x1440.
        const auto country_on_1744 = project_centered(sa_frames::screen("country_25g342"), 1920, 1080, 1744, 984);
        CHECK(recognize_setup_assistant(country_on_1744.data(), 1744, 984).step == SetupAssistantStep::Country);
        // Unfocused Country screen on 1712x964 where the first list row turns grey (#D4D4D4) instead of blue.
        auto country_unfocused_160 = sa_frames::screen("country_25g342");
        for (int y = 36; y < 40; ++y) for (int x = 58; x < 102; ++x)
            for (int c = 0; c < 3; ++c) country_unfocused_160[(y * 160 + x) * 3 + c] = 212;
        const auto country_unfocused_1712 = project_centered(country_unfocused_160, 1920, 1080, 1712, 964);
        CHECK(recognize_setup_assistant(country_unfocused_1712.data(), 1712, 964).step == SetupAssistantStep::Country);
        const auto apple_on_1744 = project_centered(sa_frames::screen("apple_account"), 1920, 1080, 1744, 984);
        CHECK(recognize_setup_assistant(apple_on_1744.data(), 1744, 984).step == SetupAssistantStep::AppleAccount);
        const auto popup_on_1744 = project_centered(parent, 1920, 1080, 1744, 984);
        CHECK(recognize_setup_assistant(popup_on_1744.data(), 1744, 984).step == SetupAssistantStep::AccountMenu);
        const auto fv_on_1440 = project_centered(sa_frames::screen("filevault"), 1920, 1080, 2560, 1440);
        CHECK(recognize_setup_assistant(fv_on_1440.data(), 2560, 1440).step == SetupAssistantStep::FileVault);

        // 2x HiDPI/Retina 3488x1968 and 3616x2040 displays (1600x1200 card) + 1280x720 small display.
        const auto country_on_retina = project_centered(sa_frames::screen("country_tahoe_hidpi"), 3488, 1968, 3488, 1968);
        CHECK(recognize_setup_assistant(country_on_retina.data(), 3488, 1968).step == SetupAssistantStep::Country);
        const auto age_on_retina = project_centered(sa_frames::screen("age_range_tahoe"), 3616, 2040, 3616, 2040);
        CHECK(recognize_setup_assistant(age_on_retina.data(), 3616, 2040).step == SetupAssistantStep::AgeRange);
        const auto analytics_on_retina = project_centered(sa_frames::screen("analytics_tahoe"), 3840, 2160, 3616, 2040);
        CHECK(recognize_setup_assistant(analytics_on_retina.data(), 3616, 2040).step == SetupAssistantStep::Analytics);
        const auto analytics_on_1280 = project_centered(sa_frames::screen("analytics_tahoe"), 1920, 1080, 1280, 800);
        CHECK(recognize_setup_assistant(analytics_on_1280.data(), 1280, 800).step == SetupAssistantStep::Analytics);
        const auto welcome_tahoe_on_1080 = project_centered(sa_frames::screen("welcome_tahoe"), 1808, 1020, 1920, 1080);
        CHECK(recognize_setup_assistant(welcome_tahoe_on_1080.data(), 1920, 1080).step == SetupAssistantStep::Welcome);
        // Lake Tahoe backdrop at a size no template was drawn for, with the "Get Started" pill
        // (pass 4: backdrop plus pill, found by shape and read against the 1x pill crop). The
        // backdrop is the Welcome crop above the pill rows; the pill is a 104x34 bright rounded
        // block centred at (856, 846) whose centre 80x20 holds the crop on a 20x5 grid of 4x4 px.
        auto backdrop160 = sa_frames::screen("welcome_tahoe");
        for (int y = 77; y < 84; ++y) for (int x = 55; x < 105; ++x)
            for (int c = 0; c < 3; ++c) backdrop160[(y * 160 + x) * 3 + c] = (c == 0 ? 112 : c == 1 ? 172 : 208);
        auto with_pill = [&](bool text) {
            auto px = project_centered(backdrop160, 1712, 964, 1712, 964);
            auto put = [&](int x, int y, const uint8_t* v) { for (int c = 0; c < 3; ++c) px[(static_cast<size_t>(y) * 1712 + x) * 3 + c] = v[c]; };
            const uint8_t flat250[3] = {250, 250, 250};
            for (int y = 829; y < 863; ++y) for (int x = 804; x < 908; ++x) put(x, y, flat250);
            // Each 4x4 block averages to its crop value, but its first column stays bright (250) like the
            // gaps between glyph strokes, so the pill still reads as one bright shape row by row.
            if (text)
                for (int gy = 0; gy < 5; ++gy) for (int gx = 0; gx < 20; ++gx)
                    for (int dy = 0; dy < 4; ++dy) for (int dx = 0; dx < 4; ++dx) {
                        uint8_t v[3];
                        for (int c = 0; c < 3; ++c) {
                            const int mean = ::sample_get_started_1x[(gy * 20 + gx) * 3 + c];
                            v[c] = dx == 0 ? 250 : static_cast<uint8_t>(std::clamp((16 * mean - 4 * 250 + 6) / 12, 0, 255));
                        }
                        put(816 + gx * 4 + dx, 836 + gy * 4 + dy, v);
                    }
            return px;
        };
        const auto pill_with_text = with_pill(true);
        const auto pill_action = recognize_setup_assistant(pill_with_text.data(), 1712, 964);
        CHECK(pill_action.step == SetupAssistantStep::Welcome);
        CHECK(std::abs(pill_action.x - 856 * 32767 / 1712) <= 40 && std::abs(pill_action.y - 846 * 32767 / 964) <= 40);
        // The same backdrop with a blank white pill (no "Get Started" text) must never trigger Welcome.
        const auto tahoe_blank_pill = with_pill(false);
        CHECK(recognize_setup_assistant(tahoe_blank_pill.data(), 1712, 964).step != SetupAssistantStep::Welcome);
        const auto age_tahoe_on_1080 = project_centered(sa_frames::screen("age_range_tahoe"), 1808, 1020, 1920, 1080);
        const auto age_tahoe_action = recognize_setup_assistant(age_tahoe_on_1080.data(), 1920, 1080);
        CHECK(age_tahoe_action.step == SetupAssistantStep::AgeRange);
        CHECK(age_tahoe_action.x > 16200 && age_tahoe_action.x < 16600 && age_tahoe_action.y > 22400 && age_tahoe_action.y < 23000);
        const auto apple_on_720 = project_centered(sa_frames::screen("apple_account"), 1920, 1080, 1280, 720);
        CHECK(recognize_setup_assistant(apple_on_720.data(), 1280, 720).step == SetupAssistantStep::AppleAccount);
        const auto fv_on_retina = project_centered(sa_frames::screen("filevault"), 3840, 2160, 3488, 1968);
        CHECK(recognize_setup_assistant(fv_on_retina.data(), 3488, 1968).step == SetupAssistantStep::FileVault);
        // Dark-grey (#808080) reduceTransparency footer bar on a 1280x800 FileVault card must still
        // restore full 4:3 height and land clicks accurately on "Not Now".
        auto fv_grey_footer = project_centered(sa_frames::screen("filevault"), 1920, 1080, 1280, 800);
        for (int y = 637; y < 700; ++y) for (int x = 240; x < 1040; ++x)
            for (int c = 0; c < 3; ++c) fv_grey_footer[(static_cast<size_t>(y) * 1280 + x) * 3 + c] = 128;
        const auto fv_grey_action = recognize_setup_assistant(fv_grey_footer.data(), 1280, 800);
        CHECK(fv_grey_action.step == SetupAssistantStep::FileVault);
        CHECK(fv_grey_action.y > 26600 && fv_grey_action.y < 27600);
        const auto fv_confirm_on_retina = project_centered(sa_frames::screen("filevault_confirm_tahoe"), 3840, 2160, 3488, 1968);
        CHECK(recognize_setup_assistant(fv_confirm_on_retina.data(), 3488, 1968).step == SetupAssistantStep::FileVaultConfirm);

        // Non-setup screens must still be rejected at full resolution (strict <= 1.5 threshold intact).
        const auto normal_on_1080 = project_centered(normal_app_frame, 1920, 1080, 1920, 1080);
        CHECK(recognize_setup_assistant(normal_on_1080.data(), 1920, 1080).step == SetupAssistantStep::Unknown);
        const auto normal_on_1818 = project_centered(normal_app_frame, 1920, 1080, 1818, 1033);
        CHECK(recognize_setup_assistant(normal_on_1818.data(), 1818, 1033).step == SetupAssistantStep::Unknown);
        const auto normal_on_1744 = project_centered(sa_frames::normal_app(1744, 984), 1744, 984, 1744, 984);
        CHECK(recognize_setup_assistant(normal_on_1744.data(), 1744, 984).step == SetupAssistantStep::Unknown);
        std::vector<uint8_t> blank_1080(1920 * 1080 * 3, 255);
        CHECK(recognize_setup_assistant(blank_1080.data(), 1920, 1080).step == SetupAssistantStep::Unknown);
        // Synthetic white centered app window (800x600 solid white on grey) must also be rejected.
        std::vector<uint8_t> fake_white_card(1818 * 1033 * 3, 193);
        for (int y = 216; y < 816; ++y) for (int x = 509; x < 1309; ++x)
            for (int c = 0; c < 3; ++c) fake_white_card[(static_cast<size_t>(y) * 1818 + x) * 3 + c] = 255;
        CHECK(recognize_setup_assistant(fake_white_card.data(), 1818, 1033).step == SetupAssistantStep::Unknown);

        // L-19: keys for Recovery go only to Recovery, never to Setup Assistant (Esc there starts
        // the VoiceOver tutorial) or a screen still booting.
        const auto recovery = sa_frames::recovery();
        CHECK(recovery_screen_visible(recovery.data(), 160, 90));
        CHECK(recognize_setup_assistant(recovery.data(), 160, 90).step == SetupAssistantStep::Unknown);
        CHECK(!setup_assistant_card_visible(recovery.data(), 160, 90));
        const auto recovery_on_1080 = project_centered(recovery, 1920, 1080, 1920, 1080);
        CHECK(recovery_screen_visible(recovery_on_1080.data(), 1920, 1080));
        // V2 T2: Sequoia's Country screen has no template, so first boot is the card on a quiet
        // disk. Its card is light grey (236), and idle Sequoia still adds one 64 KB qcow2 cluster
        // about every minute.
        const auto sequoia_country = sa_frames::sequoia_country();
        const auto sequoia_on_1080 = project_centered(sequoia_country, 1920, 1080, 1920, 1080);
        CHECK(setup_assistant_card_visible(sequoia_on_1080.data(), 1920, 1080, kGreyCardLevel));
        CHECK(!setup_assistant_card_visible(sequoia_on_1080.data(), 1920, 1080));   // Tahoe's level: white only
        CHECK(!recovery_screen_visible(sequoia_on_1080.data(), 1920, 1080));
        CHECK(!setup_assistant_card_visible(recovery_on_1080.data(), 1920, 1080, kGreyCardLevel));
        // V2 T2: Sequoia's dark Terminal makes the screen signature 0; it still counts.
        CHECK(terminal_shortcut_worked(0x1234, 0, true));
        CHECK(terminal_shortcut_worked(0x1234, 0x5678, true));
        CHECK(!terminal_shortcut_worked(0x1234, 0x1234, true));
        CHECK(!terminal_shortcut_worked(0x1234, 0, false));
        CHECK(disk_still_quiet(34207956992ull, 34207956992ull));
        CHECK(disk_still_quiet(34207956992ull, 34207956992ull + 30 * 65536));
        CHECK(!disk_still_quiet(34207956992ull, 34207956992ull + 17ull * 1024 * 1024));
        for (const auto& [name, screen] : std::vector<std::pair<const char*, std::vector<uint8_t>>>{
                 {"country", sa_frames::screen("country")}, {"country_25g342", sa_frames::screen("country_25g342")},
                 {"voiceover", sa_frames::voiceover()}, {"boot_logo", sa_frames::boot_logo()}, {"welcome", sa_frames::screen("welcome")},
                 {"welcome_pending", sa_frames::screen("welcome_pending")}, {"welcome_tahoe", sa_frames::screen("welcome_tahoe")},
                 {"normal_app", normal_app_frame}, {"filevault", sa_frames::screen("filevault")}, {"update", sa_frames::screen("update")}}) {
            if (screen.size() != 160 * 90 * 3 || recovery_screen_visible(screen.data(), 160, 90)) {
                std::cerr << "recovery screen mismatch: " << name << "\n";
                return 1;
            }
        }
        CHECK(!recovery_screen_visible(nullptr, 0, 0));
        CHECK(!recovery_screen_visible(blank_1080.data(), 1920, 1080));
    }
    std::vector<uint8_t> blank(160 * 90 * 3, 255);
    CHECK(recognize_setup_assistant(blank.data(), 160, 90).step == SetupAssistantStep::Unknown);
    if (const char* full_dir = std::getenv("WSM_SETUP_FULL_FRAME_DIR")) {
        for (const auto& s : screens) {
            std::ifstream f(fs::path(full_dir) / (std::string(s.file) + ".ppm"), std::ios::binary);
            std::string magic; int w = 0, h = 0, max = 0;
            f >> magic >> w >> h >> max; f.get();
            CHECK(f && magic == "P6" && w == 960 && h == 540 && max == 255);
            std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 3);
            f.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
            CHECK(static_cast<size_t>(f.gcount()) == pixels.size());
            CHECK(recognize_setup_assistant(pixels.data(), w, h).step == s.step);
        }
    }

    const fs::path root = fs::temp_directory_path() / ("wsm-app-sync-test-" + std::to_string(getpid()));
    CHECK(!fs::exists(root));
    const auto standalone_ssh = root / "Standalone OpenSSH";
    fs::create_directories(standalone_ssh);
    for (auto name : {"ssh", "scp", "ssh-keygen"}) { std::ofstream(standalone_ssh / name) << "test fixture"; }
    CHECK(find_ssh_tool("ssh", {root / "missing", standalone_ssh}) == fs::absolute(standalone_ssh / "ssh"));
    CHECK(find_ssh_tool("scp", {standalone_ssh}) == fs::absolute(standalone_ssh / "scp"));
    CHECK(find_ssh_tool("ssh-keygen", {standalone_ssh}) == fs::absolute(standalone_ssh / "ssh-keygen"));
    CHECK(find_ssh_tool("../ssh", {standalone_ssh}).empty());
    CHECK(find_ssh_tool("ssh", {root / "missing"}).empty());
    const fs::path own_executable = fs::read_symlink("/proc/self/exe");
    CHECK(process_runs_executable(getpid(), own_executable));
    CHECK(!process_runs_executable(getpid(), standalone_ssh / "ssh"));
    CHECK(!process_runs_executable(0, own_executable));
    // Quince runs its own qemu-system-x86_64: a process with the same image name but another file
    // (here: a copy of this test) must not count as this install's runtime.
    {
        const auto own_pids = processes_running_executable(own_executable);
        CHECK(std::find(own_pids.begin(), own_pids.end(), getpid()) != own_pids.end());
        const fs::path other_install = root / "other-install" / own_executable.filename();
        fs::create_directories(other_install.parent_path());
        CHECK(fs::copy_file(own_executable, other_install));
        const auto other_pids = processes_running_executable(other_install);
        CHECK(std::find(other_pids.begin(), other_pids.end(), getpid()) == other_pids.end());
        fs::remove(other_install); fs::remove(other_install.parent_path());
        CHECK(runtime_qemu_executable("/X") == fs::path("/X/runtime/reims-ctl/qemu/current/bin/qemu-system-x86_64"));
    }
    CHECK(qmp_status_name("{\"return\":{\"status\": \"paused\",\"running\":false}}") == "paused");
    CHECK(qmp_status_name("{\"return\":{\"status\":\"running\"}}") == "running");
    CHECK(qmp_status_name("{\"error\":{}}").empty());
    CHECK(unexpected_setup_stop("paused"));
    CHECK(unexpected_setup_stop("guest-panicked"));
    CHECK(!unexpected_setup_stop("running"));
    CHECK(!unexpected_setup_stop("shutdown"));
    for (auto name : {"ssh", "scp", "ssh-keygen"}) fs::remove(standalone_ssh / name);
    fs::remove(standalone_ssh);
    fs::create_directories(root / "runtime" / "config" / "guest");
    CHECK(!wsm::core::QmpUnixClient((root / "missing-qmp.sock").string()).type_ascii_text("test"));
    const auto ssh_key = root / "runtime" / "config" / "guest" / "id_ed25519";
    CHECK(ssh_private_key_path(root.string()).empty());
    { std::ofstream(ssh_key) << "test key"; }
    CHECK(ssh_private_key_path(root.string()) == ssh_key.string());
    CHECK(restrict_to_current_account(ssh_key));
    {   // the key is used in place, never copied; a loose mode is tightened to 0600
        struct stat st{};
        CHECK(::stat(ssh_key.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    }
    // L-317: each instance has its own key file in its guest dir.
    const VmPaths sonoma{root, "sonoma-t"};
    fs::create_directories(sonoma.guest_dir());
    { std::ofstream(sonoma.guest_dir() / "id_ed25519") << "sonoma key"; }
    CHECK(ssh_private_key_path(sonoma) == (sonoma.guest_dir() / "id_ed25519").string());
    fs::remove_all(root / "runtime" / "config" / "instances");
    fs::remove(ssh_key);
    CHECK(should_isolate_reims_registry(root));
    const auto vm_dir = root / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName;
    fs::create_directories(vm_dir);
    { std::ofstream(vm_dir / "vm.toml") << "legacy"; }
    CHECK(!should_isolate_reims_registry(root));
    const auto isolated_registry = root / "runtime" / "config" / "reims-ctl";
    fs::create_directories(isolated_registry);
    CHECK(should_isolate_reims_registry(root));
    fs::remove(vm_dir / "vm.toml"); fs::remove(vm_dir); fs::remove(vm_dir.parent_path());
    fs::remove(vm_dir.parent_path().parent_path()); fs::remove(isolated_registry);
    const auto redirected = root / "redirected-desktop";
    fs::create_directories(redirected);
    std::string report_path;
    CHECK(write_diagnostic_report({root / "missing-desktop", redirected}, "report.txt", "setup log content", report_path));
    CHECK(fs::exists(redirected / "report.txt"));
    { std::ifstream in(redirected / "report.txt"); std::string content; std::getline(in, content); CHECK(content == "setup log content"); }
    CHECK(!write_diagnostic_report({root / "missing-desktop"}, "report.txt", "x", report_path));
    fs::remove(redirected / "report.txt"); fs::remove(redirected);

    // L-320: /etc/kcpassword as `od -An -v -tx1` prints it, back to the password. "abc" is
    // 61 62 63 00 + 8 padding NULs, XORed with Apple's key 7d 89 52 23 d2 bc dd ea a3 b9 1f.
    CHECK(kc_password_from_od(" 1c eb 31 23 d2 bc dd ea a3 b9 1f 7d\n") == "abc");
    CHECK(kc_password_from_od(" 1c eb 31 23 d2 bc dd ea a3 b9 1f\n").empty());   // not a 12-byte block
    CHECK(kc_password_from_od(" 7d 89 52 23 d2 bc dd ea a3 b9 1f 7d\n").empty());   // empty password
    CHECK(kc_password_from_od(" 77 eb 31 23 d2 bc dd ea a3 b9 1f 7d\n").empty());   // a control character
    CHECK(kc_password_from_od("cat: /etc/kcpassword: No such file\n").empty());
    CHECK(kc_password_from_od("").empty());

    const fs::path password_file = root / "runtime" / "config" / "guest" / "password";
    const fs::path pending_file = root / "runtime" / "config" / "guest" / "password.pending";
    { std::ofstream f(password_file); f << "original123"; }
    std::string error, value;
    CHECK(!change_runtime_password_with_runner(root.string(), "short", error, fake_guest));
    CHECK(!fs::exists(pending_file));
    probe_result = 255; error.clear();
    CHECK(!change_runtime_password_with_runner(root.string(), "new password 123", error, fake_guest));
    CHECK(!fs::exists(pending_file));
    probe_result = 0;
    guest_result = 12; error.clear();
    CHECK(!change_runtime_password_with_runner(root.string(), "new password 123", error, fake_guest));
    CHECK(!fs::exists(pending_file));
    CHECK(read_runtime_password(root.string(), value, error) && value == "original123");
    CHECK(error.find("Restart the runtime") != std::string::npos);
    // L-812: with passwordless sudo off, exit 12 means macOS refused the saved password: say so, not "restart".
    setenv("XDG_CONFIG_HOME", (root / "xdg").c_str(), 1);
    fs::create_directories(wsmac_config_path().parent_path());
    { std::ofstream(wsmac_config_path()) << "[user]\npasswordlessSudo = false\n"; }
    error.clear();
    CHECK(!change_runtime_password_with_runner(root.string(), "new password 123", error, fake_guest));
    CHECK(error.find("no longer accepts Quince's saved password") != std::string::npos && !fs::exists(pending_file));
    CHECK(captured_script.find("|| exit 15\nQUINCE_SUDO_PW=$new\n") != std::string::npos);
    fs::remove(wsmac_config_path());
    unsetenv("XDG_CONFIG_HOME");
    // A saved password that macOS no longer accepts must not block a change (sudo resets it).
    CHECK(captured_script.find("authonly wsm \"$old\" >/dev/null 2>&1 || exit") == std::string::npos);
    guest_result = 255; error.clear();
    CHECK(!change_runtime_password_with_runner(root.string(), "new password 123", error, fake_guest));
    CHECK(fs::exists(pending_file));
    // The saved password stays readable while a change is unresolved.
    CHECK(read_runtime_password(root.string(), value, error) && value == "original123");
    CHECK(captured_script.find("new password 123") == std::string::npos);
    // Interrupted change that macOS did apply: reconcile adopts the pending password.
    guest_result = 0; error.clear();
    CHECK(reconcile_runtime_password_with_runner(root.string(), error, fake_guest));
    CHECK(!fs::exists(pending_file));
    CHECK(read_runtime_password(root.string(), value, error) && value == "new password 123");
    // Interrupted change that macOS did not apply: reconcile drops it, the next change proceeds.
    guest_result = 255; error.clear();
    CHECK(!change_runtime_password_with_runner(root.string(), "third password 789", error, fake_guest));
    CHECK(fs::exists(pending_file));
    guest_result = 1; error.clear();
    CHECK(reconcile_runtime_password_with_runner(root.string(), error, fake_guest));
    CHECK(!fs::exists(pending_file));
    CHECK(read_runtime_password(root.string(), value, error) && value == "new password 123");
    // A pending file left behind is resolved automatically by the next change.
    guest_result = 255; error.clear();
    CHECK(!change_runtime_password_with_runner(root.string(), "third password 789", error, fake_guest));
    guest_result = 0; error.clear();
    CHECK(change_runtime_password_with_runner(root.string(), "fourth password 000", error, fake_guest));
    CHECK(!fs::exists(pending_file));
    CHECK(read_runtime_password(root.string(), value, error) && value == "fourth password 000");
    // E2 (TD-10): the runtime password at rest is a 0600 file.
    {
        const auto mode_of = [](const fs::path& f) {
            struct stat st{};
            return ::stat(f.c_str(), &st) == 0 ? static_cast<int>(st.st_mode & 0777) : -1;
        };
        const std::string r = root.string();
        const auto guest = root / "runtime" / "config" / "guest";
        std::string pw, err;
        { std::ofstream(guest / "password", std::ios::binary | std::ios::trunc) << "original123"; ::chmod((guest / "password").c_str(), 0600); }
        CHECK(read_runtime_password(r, pw, err) && pw == "original123");
        const auto macos_ok = [](const std::string&, const std::string&) { return 0; };
        CHECK(change_runtime_password_with_runner(r, "new password 123", err, macos_ok));
        CHECK(mode_of(guest / "password") == 0600 && !fs::exists(guest / "password.pending"));
        CHECK(read_runtime_password(r, pw, err) && pw == "new password 123");
        // A pending entry that is neither readable nor removable is another change in progress.
        fs::create_directories(guest / "password.pending" / "busy");
        CHECK(!change_runtime_password_with_runner(r, "other password 456", err, macos_ok));
        CHECK(err.find("Another password change is in progress") == 0);
        fs::remove_all(guest / "password.pending");
        // A password left readable by others is read and tightened (SecretPolicy::Tighten).
        ::chmod((guest / "password").c_str(), 0644);
        CHECK(read_runtime_password(r, pw, err) && pw == "new password 123");
        CHECK(mode_of(guest / "password") == 0600);
        // A pending file written by a crashed change is 0600 too and reconciles.
        CHECK(!change_runtime_password_with_runner(r, "pending pass 1", err, [](const std::string&, const std::string& s) { return s == "exit 0\n" ? 0 : 255; }));
        CHECK(mode_of(guest / "password.pending") == 0600);
        CHECK(reconcile_runtime_password_with_runner(r, err, macos_ok));
        CHECK(!fs::exists(guest / "password.pending"));
        CHECK(read_runtime_password(r, pw, err) && pw == "pending pass 1");
    }
    fs::remove_all(root);
    std::cout << "App paths and password transaction tests passed.\n";
    return 0;
}
