// P6 G1 (TD-23): the title-bar heuristics of the window streamer on real frames of Sonoma,
// Sequoia and Tahoe, light and dark title bars. Fixtures and their measured values:
// tests/fixtures/window_pixels/README.md.
#include "wsm/window_pixels.hpp"

#include <cstdlib>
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

using namespace wsm::runtime;

namespace {

struct Image { int w = 0, h = 0; std::vector<uint8_t> px; };   // BGRA, like a streamed frame

Image load(const std::string& name) {
    Image im;
    std::ifstream f(std::string(WSM_TEST_FIXTURE_DIR) + "/" + name + ".ppm", std::ios::binary);
    std::string magic;
    int max = 0;
    f >> magic >> im.w >> im.h >> max;
    f.get();
    if (!f || magic != "P6" || max != 255 || im.w <= 0 || im.h <= 0) { im.w = im.h = 0; return im; }
    std::vector<uint8_t> rgb(static_cast<size_t>(im.w) * im.h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    if (!f) { im.w = im.h = 0; return im; }
    im.px.resize(static_cast<size_t>(im.w) * im.h * 4);
    for (size_t i = 0, j = 0; i < rgb.size(); i += 3, j += 4) {
        im.px[j] = rgb[i + 2]; im.px[j + 1] = rgb[i + 1]; im.px[j + 2] = rgb[i]; im.px[j + 3] = 255;
    }
    return im;
}

bool near(const std::optional<std::pair<int, int>>& p, double x, double y) {
    return p && std::abs(p->first - x) <= 2 && std::abs(p->second - y) <= 2;
}

struct Buttons { const char* name; double min_x, min_y, zoom_x, zoom_y; };

}  // namespace

int main() {
    // find_title_buttons: centres within 2 px of the README values. The Calculators' zoom button
    // is disabled (grey), so its centre comes from the red-to-yellow spacing.
    const Buttons buttons[] = {
        {"sonoma_light_terminal", 33.5, 13.5, 53.5, 13.5},
        {"sonoma_dark_calculator", 33.5, 13.5, 53.5, 13.5},
        {"sequoia_light_terminal", 33.5, 13.5, 53.5, 13.5},
        {"sequoia_light_settings", 45.5, 25.5, 65.5, 25.5},
        {"sequoia_dark_calculator", 38.5, 18.5, 58.5, 18.5},
        {"tahoe_light_terminal", 38.5, 15.5, 61.5, 15.5},
        {"tahoe_dark_calculator", 48.5, 25.5, 71.5, 25.5},
    };
    for (const Buttons& b : buttons) {
        const Image im = load(b.name);
        CHECK(im.w > 0);
        const ButtonCentres c = find_title_buttons(im.px.data(), im.w, im.h, 1.0);
        if (!near(c.minimize, b.min_x, b.min_y) || !near(c.zoom, b.zoom_x, b.zoom_y)) {
            std::cerr << b.name << ": minimize " << (c.minimize ? std::to_string(c.minimize->first) + "," + std::to_string(c.minimize->second) : "none")
                      << " zoom " << (c.zoom ? std::to_string(c.zoom->first) + "," + std::to_string(c.zoom->second) : "none") << "\n";
            CHECK(false);
        }
    }
    // Inactive windows (and a Graphite accent, T2) show grey buttons: nothing is found, so the
    // streamer keeps the profile geometry (or the centres it saw last).
    for (const char* name : {"sequoia_light_terminal_inactive", "sequoia_dark_calculator_inactive"}) {
        const Image im = load(name);
        CHECK(im.w > 0);
        const ButtonCentres c = find_title_buttons(im.px.data(), im.w, im.h, 1.0);
        CHECK(!c.minimize && !c.zoom);
    }
    // The orange Calculator keys below the title bar are never taken for the yellow button.
    {
        Image im = load("sonoma_dark_calculator");
        CHECK(im.w > 0);
        const ButtonCentres c = find_title_buttons(im.px.data(), im.w, im.h, 1.0);
        CHECK(near(c.minimize, 33.5, 13.5));
    }

    // caption_is_plain: an empty title-bar point is plain; the title text and the toolbar icons
    // are not, light and dark.
    struct Point { const char* name; int x, y; bool plain; };
    const Point points[] = {
        {"sonoma_light_terminal", 150, 14, true},
        {"sonoma_light_terminal", 245, 14, false},   // "wsm" of the title
        {"sequoia_light_terminal", 150, 14, true},
        {"sequoia_light_terminal", 245, 14, false},
        {"tahoe_light_terminal", 275, 16, true},
        {"tahoe_light_terminal", 110, 16, false},    // "Terminal" of the title
        {"sonoma_dark_calculator", 150, 14, true},
        {"sequoia_dark_calculator", 120, 18, true},
        {"tahoe_dark_calculator", 160, 26, true},
        {"tahoe_dark_calculator", 123, 26, false},   // the sidebar button's icon
    };
    for (const Point& p : points) {
        const Image im = load(p.name);
        CHECK(im.w > 0);
        if (caption_is_plain(im.px.data(), im.w, im.h, p.x, p.y) != p.plain) {
            std::cerr << p.name << " at " << p.x << "," << p.y << "\n";
            CHECK(false);
        }
    }

    // background_fill: a dark window's own background is dark (no light-grey patch), also when
    // part of it is covered; a light one stays light.
    for (const char* name : {"sonoma_dark_calculator", "sequoia_dark_calculator", "tahoe_dark_calculator"}) {
        const Image im = load(name);
        CHECK(im.w > 0);
        for (const auto& cover : {std::vector<PixelRect>{}, std::vector<PixelRect>{{0, 60, im.w / 2, im.h}}}) {
            const auto f = background_fill(im.px.data(), im.w, im.h, cover);
            CHECK(f[0] < 80 && f[1] < 80 && f[2] < 80 && f[3] == 255);
        }
    }
    {
        const Image im = load("sonoma_light_terminal");
        CHECK(im.w > 0);
        const auto f = background_fill(im.px.data(), im.w, im.h, {});
        CHECK(f[0] > 200 && f[1] > 200 && f[2] > 200);
    }
    {
        // Nothing of the window visible: no sample, so the neutral light grey of before.
        const Image im = load("tahoe_dark_calculator");
        const auto f = background_fill(im.px.data(), im.w, im.h, {{0, 0, im.w, im.h}});
        CHECK(f[0] == 236 && f[1] == 236 && f[2] == 236 && f[3] == 255);
    }

    // P5 F3 (TD-27): crop_opaque_bgra, the capture loop's crop. Source pixel i has the bytes
    // i*4+0..3 (VNC: B,G,R,X with X never 255) or i*3+0..2 (screendump: R,G,B).
    {
        const int fw = 7, fh = 5;                           // odd width; a crop leaves row padding
        std::vector<uint8_t> bgrx(static_cast<size_t>(fw) * fh * 4), rgb(static_cast<size_t>(fw) * fh * 3);
        for (size_t i = 0; i < bgrx.size(); ++i) bgrx[i] = static_cast<uint8_t>(i % 4 == 3 ? i % 255 / 2 : i);
        for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<uint8_t>(i * 7 + 1);
        const int x = 1, y = 2, w = 5, h = 3;              // odd crop width, inside the frame
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 0xAA);
        crop_opaque_bgra(out.data(), bgrx.data(), fw, 4, x, y, w, h);
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c) {
                const uint8_t* s = &bgrx[((static_cast<size_t>(y + r)) * fw + x + c) * 4];
                const uint8_t* d = &out[(static_cast<size_t>(r) * w + c) * 4];
                CHECK(d[0] == s[0] && d[1] == s[1] && d[2] == s[2] && d[3] == 255);   // X dropped, opaque
            }
        std::fill(out.begin(), out.end(), 0xAA);
        crop_opaque_bgra(out.data(), rgb.data(), fw, 3, x, y, w, h);
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c) {
                const uint8_t* s = &rgb[((static_cast<size_t>(y + r)) * fw + x + c) * 3];
                const uint8_t* d = &out[(static_cast<size_t>(r) * w + c) * 4];
                CHECK(d[0] == s[2] && d[1] == s[1] && d[2] == s[0] && d[3] == 255);   // R,G,B -> B,G,R,A
            }
        // A 1-pixel crop at the last column and row: no read or write past either buffer.
        std::vector<uint8_t> one(4, 0);
        crop_opaque_bgra(one.data(), bgrx.data(), fw, 4, fw - 1, fh - 1, 1, 1);
        const uint8_t* last = &bgrx[bgrx.size() - 4];
        CHECK(one[0] == last[0] && one[1] == last[1] && one[2] == last[2] && one[3] == 255);
        crop_opaque_bgra(one.data(), rgb.data(), fw, 3, fw - 1, fh - 1, 1, 1);
        CHECK(one[0] == rgb[rgb.size() - 1] && one[1] == rgb[rgb.size() - 2] && one[2] == rgb[rgb.size() - 3] && one[3] == 255);
    }

    std::cout << "window_pixels tests passed\n";
    return 0;
}
