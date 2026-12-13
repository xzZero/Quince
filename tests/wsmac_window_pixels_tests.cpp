// P6 G1 (TD-23): the title-bar heuristics of the window streamer on synthetic frames. Each frame
// is drawn here from a Spec (title-bar height, background, button centres and colours), so no
// third-party artwork is needed; the specs mirror the geometry measured on Sonoma, Sequoia and
// Tahoe windows, light and dark (P6 G1 plan values).
#include "wsm/window_pixels.hpp"

#include <cstdlib>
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

struct Rgb { uint8_t r, g, b; };

// A window frame at scale 1: title bar of bar_h rows, three buttons of radius 6 spaced `step`
// apart on the line y = cy (minimize at min_x), a title text, optionally a toolbar icon.
struct Spec {
    const char* name;
    bool dark;
    int bar_h;
    double min_x, cy, step;
    bool zoom_disabled = false;   // Calculator-style: grey green button
    bool inactive = false;        // all three buttons grey
    bool toolbar_icon = false;    // glyph at x 112..130 of the title bar
    bool orange_keys = false;     // orange keys in the body, below the title bar
    bool cover_right = false;     // another window covers the right part of the frame
};

constexpr int kW = 400, kH = 300;
constexpr int kTextX = 230, kTextW = 40;   // title text stripes
constexpr int kIconX = 112, kIconW = 18;

void fill(Image& im, int x0, int y0, int x1, int y1, Rgb c) {
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            uint8_t* q = &im.px[(static_cast<size_t>(y) * im.w + x) * 4];
            q[0] = c.b; q[1] = c.g; q[2] = c.r; q[3] = 255;
        }
}

void disc(Image& im, double cx, double cy, double r, Rgb c) {
    for (int y = 0; y < im.h; ++y)
        for (int x = 0; x < im.w; ++x)
            if ((x + 0.5 - cx) * (x + 0.5 - cx) + (y + 0.5 - cy) * (y + 0.5 - cy) <= r * r) fill(im, x, y, x + 1, y + 1, c);
}

Image make(const Spec& s) {
    Image im;
    im.w = kW; im.h = kH;
    im.px.resize(static_cast<size_t>(kW) * kH * 4);
    const Rgb bar = s.dark ? Rgb{44, 44, 46} : Rgb{238, 238, 238};
    const Rgb body = s.dark ? Rgb{30, 30, 30} : Rgb{246, 246, 246};
    const Rgb ink = s.dark ? Rgb{235, 235, 235} : Rgb{40, 40, 40};
    fill(im, 0, 0, kW, s.bar_h, bar);
    fill(im, 0, s.bar_h, kW, kH, body);
    // Title text: vertical strokes of ink, i.e. edges as in glyphs.
    for (int x = kTextX; x < kTextX + kTextW; x += 4)
        fill(im, x, static_cast<int>(s.cy) - 5, x + 2, static_cast<int>(s.cy) + 6, ink);
    if (s.toolbar_icon) {
        fill(im, kIconX, static_cast<int>(s.cy) - 7, kIconX + kIconW, static_cast<int>(s.cy) + 8, ink);
        fill(im, kIconX + 4, static_cast<int>(s.cy) - 3, kIconX + kIconW - 4, static_cast<int>(s.cy) + 4, bar);
    }
    if (s.orange_keys)   // would pass for the yellow button, but lies below the title-bar search area
        for (int i = 0; i < 3; ++i) fill(im, 20 + i * 30, 100, 40 + i * 30, 120, Rgb{255, 159, 10});
    const Rgb grey{200, 200, 200};
    const Rgb red = s.inactive ? grey : Rgb{255, 95, 87}, yellow = s.inactive ? grey : Rgb{254, 188, 46};
    const Rgb green = s.inactive || s.zoom_disabled ? grey : Rgb{40, 200, 64};
    disc(im, s.min_x - s.step, s.cy, 6, red);
    disc(im, s.min_x, s.cy, 6, yellow);
    disc(im, s.min_x + s.step, s.cy, 6, green);
    if (s.cover_right) fill(im, kW / 2, 0, kW, kH, Rgb{200, 60, 160});
    return im;
}

bool near(const std::optional<std::pair<int, int>>& p, double x, double y) {
    return p && std::abs(p->first - x) <= 2 && std::abs(p->second - y) <= 2;
}

// Specs follow the geometry measured per macOS version (the old fixtures' README values).
const Spec kSonomaLight{"sonoma_light", false, 28, 33.5, 13.5, 20};
const Spec kSonomaDark{"sonoma_dark", true, 28, 33.5, 13.5, 20, false, false, false, true};
const Spec kSequoiaLight{"sequoia_light", false, 28, 33.5, 13.5, 20};
const Spec kSequoiaSettings{"sequoia_settings", false, 52, 45.5, 25.5, 20};
const Spec kSequoiaDark{"sequoia_dark", true, 38, 38.5, 18.5, 20, true};
const Spec kTahoeLight{"tahoe_light", false, 32, 38.5, 15.5, 23};
const Spec kTahoeDark{"tahoe_dark", true, 52, 48.5, 25.5, 23, true, false, true};
const Spec kSequoiaLightInactive{"sequoia_light_inactive", false, 28, 33.5, 13.5, 20, false, true};
const Spec kSequoiaDarkInactive{"sequoia_dark_inactive", true, 38, 38.5, 18.5, 20, false, true, false, false, true};

}  // namespace

int main() {
    // find_title_buttons: centres within 2 px of the spec. The Calculators' zoom button is
    // disabled (grey), so its centre comes from the red-to-yellow spacing.
    for (const Spec* s : {&kSonomaLight, &kSonomaDark, &kSequoiaLight, &kSequoiaSettings, &kSequoiaDark, &kTahoeLight, &kTahoeDark}) {
        const Image im = make(*s);
        const ButtonCentres c = find_title_buttons(im.px.data(), im.w, im.h, 1.0);
        if (!near(c.minimize, s->min_x, s->cy) || !near(c.zoom, s->min_x + s->step, s->cy)) {
            std::cerr << s->name << ": minimize " << (c.minimize ? std::to_string(c.minimize->first) + "," + std::to_string(c.minimize->second) : "none")
                      << " zoom " << (c.zoom ? std::to_string(c.zoom->first) + "," + std::to_string(c.zoom->second) : "none") << "\n";
            CHECK(false);
        }
    }
    // Inactive windows (and a Graphite accent, T2) show grey buttons: nothing is found, so the
    // streamer keeps the profile geometry (or the centres it saw last).
    for (const Spec* s : {&kSequoiaLightInactive, &kSequoiaDarkInactive}) {
        const Image im = make(*s);
        const ButtonCentres c = find_title_buttons(im.px.data(), im.w, im.h, 1.0);
        CHECK(!c.minimize && !c.zoom);
    }
    // The orange Calculator keys below the title bar are never taken for the yellow button:
    // without the real buttons (inactive), the keys alone yield nothing; with them, the buttons win.
    {
        Spec keys_only = kSonomaDark;
        keys_only.inactive = true;
        const Image im = make(keys_only);
        const ButtonCentres c = find_title_buttons(im.px.data(), im.w, im.h, 1.0);
        CHECK(!c.minimize && !c.zoom);
        const Image im2 = make(kSonomaDark);
        CHECK(near(find_title_buttons(im2.px.data(), im2.w, im2.h, 1.0).minimize, 33.5, 13.5));
    }

    // caption_is_plain: an empty title-bar point is plain; the title text and the toolbar icons
    // are not, light and dark.
    struct Point { const Spec* spec; int x, y; bool plain; };
    const Point points[] = {
        {&kSonomaLight, 150, 14, true},
        {&kSonomaLight, kTextX + 15, 14, false},   // the title text
        {&kSequoiaLight, 150, 14, true},
        {&kSequoiaLight, kTextX + 15, 14, false},
        {&kTahoeLight, 150, 16, true},
        {&kTahoeLight, kTextX + 15, 16, false},
        {&kSonomaDark, 150, 14, true},
        {&kSequoiaDark, 150, 18, true},
        {&kTahoeDark, 160, 26, true},
        {&kTahoeDark, kIconX + kIconW / 2, 26, false},   // the toolbar button's icon
    };
    for (const Point& p : points) {
        const Image im = make(*p.spec);
        if (caption_is_plain(im.px.data(), im.w, im.h, p.x, p.y) != p.plain) {
            std::cerr << p.spec->name << " at " << p.x << "," << p.y << "\n";
            CHECK(false);
        }
    }

    // background_fill: a dark window's own background is dark (no light-grey patch), also when
    // part of it is covered; a light one stays light.
    for (const Spec* s : {&kSonomaDark, &kSequoiaDark, &kTahoeDark}) {
        const Image im = make(*s);
        for (const auto& cover : {std::vector<PixelRect>{}, std::vector<PixelRect>{{0, 60, im.w / 2, im.h}}}) {
            const auto f = background_fill(im.px.data(), im.w, im.h, cover);
            CHECK(f[0] < 80 && f[1] < 80 && f[2] < 80 && f[3] == 255);
        }
    }
    {
        // A foreign window over the right half is not the window's own background.
        const Image im = make(kSequoiaDarkInactive);
        const auto f = background_fill(im.px.data(), im.w, im.h, {{im.w / 2, 0, im.w, im.h}});
        CHECK(f[0] < 80 && f[1] < 80 && f[2] < 80);
    }
    {
        const Image im = make(kSonomaLight);
        const auto f = background_fill(im.px.data(), im.w, im.h, {});
        CHECK(f[0] > 200 && f[1] > 200 && f[2] > 200);
    }
    {
        // Nothing of the window visible: no sample, so the neutral light grey of before.
        const Image im = make(kTahoeDark);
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
