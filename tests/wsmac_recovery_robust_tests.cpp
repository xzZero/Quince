// P3 R1 (L-18, TD-09, TD-15) and R2 wiring: Recovery commands that cannot hang.
#include "wsm/macos_profile.hpp"
#include "wsm/progress_watch.hpp"
#include "wsm/recovery_script.hpp"
#include "wsm/setup_assistant.hpp"
#include "wsm/vm_toml.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace wsm::runtime;

static bool read_ppm(const fs::path& file, std::vector<uint8_t>& rgb, int& w, int& h) {
    std::ifstream f(file, std::ios::binary);
    std::string magic; int maxv = 0;
    f >> magic >> w >> h >> maxv; f.get();
    if (magic != "P6" || w <= 0 || h <= 0) return false;
    rgb.resize(static_cast<size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<size_t>(f.gcount()) == rgb.size();
}

int main() {
    // Stall watchdog: stalled once the value has not grown for the whole period.
    {
        ProgressWatch w(600s);
        const auto t0 = std::chrono::steady_clock::time_point{} + 1h;
        w.update(10, t0);
        CHECK(!w.stalled(t0 + 599s));
        CHECK(w.stalled(t0 + 601s));
        w.update(11, t0 + 601s);
        CHECK(!w.stalled(t0 + 601s) && !w.stalled(t0 + 1200s));
        w.update(11, t0 + 1100s);   // no growth: the clock keeps running from t0 + 601 s
        CHECK(w.stalled(t0 + 1202s));
        ProgressWatch fresh(60s);
        CHECK(!fresh.stalled(t0));  // nothing fed yet: not stalled
    }
    // Waits scale with the drive kind, then with emulation.
    CHECK(scaled_timeout(600s, "hdd", 1) == 1200s);
    CHECK(scaled_timeout(600s, "usb", 4) == 7200s);
    CHECK(scaled_timeout(600s, "", 1) == 600s);
    CHECK(scaled_timeout(600s, "nvme", 1) == 600s && scaled_timeout(600s, "ssd", 2) == 1200s);
    CHECK(recovery_boot_wait_s("ssd", 1) == 600 && recovery_boot_wait_s("hdd", 1) == 1200);

    // Disk I/O counter from QMP query-blockstats: reads and writes of every device.
    CHECK(blockstats_io_bytes(R"({"return":[{"device":"","stats":{"rd_bytes":100,"wr_bytes":50}},)"
                              R"({"device":"x","stats":{"rd_bytes":1,"wr_bytes":2}}]})") == 153u);
    CHECK(!blockstats_io_bytes("not json"));
    CHECK(!blockstats_io_bytes(R"({"error":{"class":"GenericError"}})"));

    // The parse acknowledgement: A (blue) first inside the outer ( ... ), so a line that lost a
    // quote never paints blue.
    {
        const std::string line = ack_wrapped("echo x");
        CHECK(line.rfind(kRecoveryColourFns, 0) == 0);
        CHECK(std::string(kRecoveryColourFns).find("A(){ F 44;};") != std::string::npos);
        CHECK(line.find("\n( A; echo x\n) && G || R") != std::string::npos);
        CHECK(line.size() > 12 && line.substr(line.size() - 12) == "\n) && G || R");
        const std::string logged = ack_wrapped("false", "/tmp/x.log");
        CHECK(logged.find("( A; false\n) && G || { R; printf '\\033[H'; tail -n 20 '/tmp/x.log'; }") != std::string::npos);
    }

    // ack_missing_means_retype: no ack within the timeout gives one Ctrl+C and one retype, then
    // a refusal; an ack on the retype is accepted.
    {
        int typed = 0, interrupted = 0, asked = 0;
        std::vector<bool> acks;
        RecoveryTyping io{[&] { ++typed; return true; }, [&] { ++interrupted; return true; },
                          [&] { return asked < static_cast<int>(acks.size()) && acks[asked++]; }};
        acks = {false, false};
        CHECK(type_with_ack(io) == TypeResult::Refused && typed == 2 && interrupted == 1);
        typed = interrupted = asked = 0; acks = {false, true};
        CHECK(type_with_ack(io) == TypeResult::Retyped && typed == 2 && interrupted == 1);
        typed = interrupted = asked = 0; acks = {true};
        CHECK(type_with_ack(io) == TypeResult::Accepted && typed == 1 && interrupted == 0);
        typed = interrupted = asked = 0;
        RecoveryTyping broken{[&] { ++typed; return false; }, [&] { ++interrupted; return true; }, [] { return true; }};
        CHECK(type_with_ack(broken) == TypeResult::SendFailed && typed == 1 && interrupted == 0);
    }

    // Verdict colours: Recovery's own screen is none; a blue Terminal is the ack; green and red stay.
    {
        std::vector<uint8_t> px; int w = 0, h = 0;
        CHECK(read_ppm(fs::path(WSM_TEST_FIXTURE_DIR) / "recovery_tahoe.ppm", px, w, h));
        CHECK(read_verdict(px, w, h) == Verdict::None);
        auto paint = [&](uint8_t r, uint8_t g, uint8_t b) {
            auto copy = px;
            for (size_t i = 0; i < copy.size() / 3 / 2; ++i) { copy[i * 3] = r; copy[i * 3 + 1] = g; copy[i * 3 + 2] = b; }
            return read_verdict(copy, w, h);
        };
        CHECK(paint(0, 0, 178) == Verdict::Ack);
        CHECK(paint(73, 114, 200) == Verdict::Ack);
        // Tahoe 26.7 Recovery's muted ANSI blue (A2-8 T2, logs\last-recovery-screen.ppm): only
        // ~29 above green. Missed, the long install command was never acked and setup failed.
        CHECK(paint(109, 150, 179) == Verdict::Ack);
        CHECK(paint(107, 146, 174) == Verdict::Ack);
        CHECK(paint(38, 44, 56) == Verdict::None);      // Tahoe's slate Terminal background
        CHECK(paint(236, 236, 236) == Verdict::None);
        CHECK(paint(150, 160, 175) == Verdict::None);   // a grey-blue UI tint is not the ack
        CHECK(paint(108, 170, 113) == Verdict::Green);
        CHECK(paint(194, 54, 33) == Verdict::Red);
    }

    // L-311: Terminal detection that holds on other macOS versions. The real Tahoe Recovery desktop
    // (fixture) shows no Terminal; a Terminal window painted in Tahoe's measured slate is seen by
    // colour; lighter or darker themes are seen by colour only when the profile lists them, and
    // by structure (a new uniform window since the screen before) whatever their colour.
    {
        std::vector<uint8_t> desk; int w = 0, h = 0;
        CHECK(read_ppm(fs::path(WSM_TEST_FIXTURE_DIR) / "recovery_tahoe.ppm", desk, w, h));
        const auto tahoe = macos_profile("tahoe")->terminal_backgrounds;
        auto window = [&](uint8_t r, uint8_t g, uint8_t b) {   // a Terminal window over a third of the screen
            auto copy = desk;
            for (int y = h / 4; y < h * 3 / 4; ++y)
                for (int x = w / 5; x < w * 4 / 5; ++x) {
                    uint8_t* p = &copy[(static_cast<size_t>(y) * w + x) * 3];
                    p[0] = r; p[1] = g; p[2] = b;
                }
            return copy;
        };
        CHECK(!terminal_background_seen(desk.data(), w, h, tahoe));
        CHECK(!new_uniform_area(desk.data(), desk.data(), w, h));
        const auto slate = window(38, 44, 56);
        CHECK(terminal_background_seen(slate.data(), w, h, tahoe));
        const auto lighter = window(236, 236, 236), darker = window(2, 4, 8), grey = window(47, 47, 47);
        CHECK(!terminal_background_seen(lighter.data(), w, h, tahoe));
        CHECK(!terminal_background_seen(darker.data(), w, h, tahoe));
        CHECK(!terminal_background_seen(grey.data(), w, h, tahoe));   // a neutral window is not slate
        CHECK(terminal_background_seen(lighter.data(), w, h, {{38, 44, 56}, {236, 236, 236}}));
        for (const auto* shot : {&slate, &lighter, &darker}) {
            const auto c = new_uniform_area(desk.data(), shot->data(), w, h);
            const uint8_t* p = &(*shot)[(static_cast<size_t>(h / 2) * w + w / 2) * 3];
            CHECK(c && std::abs(c->r - p[0]) <= 4 && std::abs(c->g - p[1]) <= 4 && std::abs(c->b - p[2]) <= 4);
        }
        auto small = desk;   // a highlighted menu title: too small to be a window
        for (int y = 0; y < 3; ++y) for (int x = 10; x < 30; ++x) small[(static_cast<size_t>(y) * w + x) * 3] = 200;
        CHECK(!new_uniform_area(desk.data(), small.data(), w, h));
        auto menu = desk;   // an open menu (about 6 % of the screen) is not a Terminal candidate
        for (int y = 2; y < 20; ++y) for (int x = 20; x < 50; ++x)
            for (int c = 0; c < 3; ++c) menu[(static_cast<size_t>(y) * w + x) * 3 + c] = 236;
        CHECK(!new_uniform_area(desk.data(), menu.data(), w, h));
        CHECK(!new_uniform_area(nullptr, desk.data(), w, h));
        for (const char* name : {"country.ppm", "welcome_tahoe.ppm", "normal_app.ppm", "voiceover_tahoe.ppm", "boot_logo.ppm"}) {
            std::vector<uint8_t> other; int ow = 0, oh = 0;
            CHECK(read_ppm(fs::path(WSM_TEST_FIXTURE_DIR) / name, other, ow, oh));
            CHECK(!terminal_background_seen(other.data(), ow, oh, tahoe));
        }
        // Failure evidence: the screen's main colours with their share.
        const std::string summary = screen_colour_summary(slate.data(), w, h);
        CHECK(summary.find("38,44,56 30%") != std::string::npos);
        CHECK(screen_colour_summary(nullptr, 0, 0).empty());
    }

    // L-311: menu titles found on the screen, so a moved Utilities title is still clicked.
    {
        const int w = 872, h = 492;
        std::vector<uint8_t> bar(static_cast<size_t>(w) * h * 3, 20);
        auto text = [&](int x0, int x1) {   // light glyph columns with 2 px letter gaps
            for (int y = 3; y < 8; ++y)
                for (int x = x0; x < x1; ++x)
                    if ((x - x0) % 6 < 4) for (int c = 0; c < 3; ++c) bar[(static_cast<size_t>(y) * w + x) * 3 + c] = 230;
        };
        text(14, 24); text(40, 100); text(118, 170); text(190, 240);
        const auto spans = menu_title_spans(bar.data(), w, h);
        CHECK(spans.size() == 4);
        CHECK(spans[2].first == 118 && spans[2].second >= 166 && spans[2].second <= 170);
        CHECK(menu_title_near(spans, 122, 35) == std::optional<int>((spans[2].first + spans[2].second) / 2));
        CHECK(menu_title_near(spans, 180, 5) == std::nullopt);   // between titles, too far from both
        CHECK(menu_title_near({}, 122, 35) == std::nullopt);
        CHECK(menu_title_spans(nullptr, 0, 0).empty());
    }

    // The VM disk's size, as the host knows it: the qcow2 header's virtual size (big-endian at 24).
    {
        const auto dir = fs::temp_directory_path() / ("wsmac-r1-" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(dir);
        unsigned char header[32] = {'Q', 'F', 'I', 0xfb, 0, 0, 0, 3};
        const uint64_t size = 137438953472ull;
        for (int i = 0; i < 8; ++i) header[24 + i] = static_cast<unsigned char>(size >> (56 - 8 * i));
        std::ofstream(dir / "disk.qcow2", std::ios::binary).write(reinterpret_cast<const char*>(header), sizeof(header));
        std::ofstream(dir / "raw.img", std::ios::binary) << std::string(64, 'x');
        CHECK(qcow2_virtual_size(dir / "disk.qcow2") == size);
        CHECK(!qcow2_virtual_size(dir / "raw.img"));
        CHECK(!qcow2_virtual_size(dir / "missing.qcow2"));
        fs::remove_all(dir);
    }
    std::cout << "wsmac_recovery_robust_tests passed\n";
    return 0;
}
