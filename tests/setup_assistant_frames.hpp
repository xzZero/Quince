// Synthetic 160x90 frames for the Setup Assistant classifier tests. No screenshot of macOS is
// shipped: each frame is drawn here from the classifier's own reference crops
// (src/wsm-runtime/src/setup_assistant_templates.inc, already part of the source) laid onto a
// flat background, the way the classifier reads a frame.
//
// What the classifier requires of a frame (src/wsm-runtime/src/setup_assistant.cpp):
//  * the crop's region of the 160x90 grid equals the crop within a mean error of 1.5 per channel,
//    so a frame carries the crop of its screen, byte for byte, in that region;
//  * "card" screens sit on a solid white 800x600 card (>= 246 on every channel) centred on the
//    display; the card's edges fall inside grid cells, so edge cells are blended by their
//    coverage, exactly as a downscaled capture would be;
//  * popups, dimmed sheets and the dark Welcome screen show no white card, so those frames are a
//    flat background (the colours the crops start with) plus the crop.
// The background outside the crop is arbitrary; it is grey 193 around the card.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

#include "../src/wsm-runtime/src/setup_assistant_templates.inc"

namespace sa_frames {

struct Crop {
    int x0, y0, x1, y1;
    const unsigned char* px;
};

struct Screen {
    std::string_view name;
    int ref_w, ref_h;        // display size the grid was drawn for; the card is 800x600 at 1x
    bool white_card;
    uint8_t bg[3];           // background outside the card (card screens) or the whole frame
    Crop crop;
    Crop extra;              // second crop (a popup over its parent); x1 == 0 when unused
    const char* parent;      // frame this one is drawn over, or nullptr
};

constexpr Crop kNone{0, 0, 0, 0, nullptr};
constexpr uint8_t kDesk[3] = {193, 193, 193};

inline const Screen* screens() {
    static const Screen table[] = {
        {"country", 1744, 984, true, {193, 193, 193}, {58, 23, 102, 36, sample_country}, kNone, nullptr},
        {"country_25g342", 1920, 1080, true, {193, 193, 193}, {58, 23, 102, 36, sample_country_25g342}, kNone, nullptr},
        {"country_tahoe_hidpi", 1744, 984, true, {193, 193, 193}, {58, 23, 102, 36, sample_country_tahoe_hidpi}, kNone, nullptr},
        {"update", 1744, 984, true, {193, 193, 193}, {58, 23, 104, 46, sample_update}, kNone, nullptr},
        {"account", 1920, 1080, true, {193, 193, 193}, {58, 24, 100, 57, sample_account}, kNone, nullptr},
        // The sign-in screen has two crops (the second lies inside the first and agrees with it).
        {"apple_account", 1920, 1080, true, {193, 193, 193}, {35, 14, 72, 58, sample_apple_account}, {56, 24, 96, 56, sample_apple_account_inner}, nullptr},
        {"apple_account_inner", 1920, 1080, true, {193, 193, 193}, {56, 24, 96, 56, sample_apple_account_inner}, kNone, nullptr},
        // A popup leaves its parent unchanged: the parent's crop plus the popup's.
        {"account_menu", 1920, 1080, true, {193, 193, 193}, {47, 63, 68, 75, sample_account_menu}, kNone, "apple_account"},
        {"account_menu_tahoe", 1920, 1080, true, {193, 193, 193}, {47, 63, 68, 75, sample_account_menu_tahoe}, kNone, "apple_account"},
        // Dimmed sheets: no white card, the screen is shaded to about 200.
        {"account_confirm", 1920, 1080, false, {200, 200, 200}, {67, 31, 94, 60, sample_account_confirm}, kNone, nullptr},
        {"account_confirm_tahoe", 1920, 1080, false, {200, 200, 200}, {67, 31, 94, 60, sample_account_confirm_tahoe}, kNone, nullptr},
        {"age_range", 1744, 984, true, {193, 193, 193}, {42, 19, 118, 88, sample_age_range}, kNone, nullptr},
        {"age_range_tahoe", 1808, 1020, true, {193, 193, 193}, {54, 23, 106, 66, sample_age_range_tahoe}, kNone, nullptr},
        {"analytics_tahoe", 1920, 1080, true, {193, 193, 193}, {56, 24, 104, 56, sample_analytics_tahoe}, kNone, nullptr},
        {"filevault", 1920, 1080, true, {193, 193, 193}, {58, 24, 100, 52, sample_filevault}, kNone, nullptr},
        {"filevault_confirm", 1920, 1080, false, {200, 200, 200}, {67, 34, 94, 56, sample_filevault_confirm}, kNone, nullptr},
        {"filevault_confirm_tahoe", 1920, 1080, false, {200, 200, 200}, {67, 34, 94, 56, sample_filevault_confirm_tahoe}, kNone, nullptr},
        // The dark Welcome screen, and the daylight Tahoe one over its sky backdrop.
        {"welcome", 1920, 1080, false, {17, 20, 21}, {55, 30, 105, 84, sample_welcome}, kNone, nullptr},
        {"welcome_tahoe", 1808, 1020, false, {112, 172, 208}, {55, 36, 105, 84, sample_welcome_tahoe}, kNone, nullptr},
        {"welcome_pending", 1920, 1080, false, {17, 19, 21}, {52, 35, 108, 50, sample_welcome_pending}, kNone, nullptr},
        {"welcome_pending_tahoe", 848, 480, false, {112, 172, 208}, {54, 36, 107, 49, sample_welcome_pending_tahoe}, kNone, nullptr},
    };
    return table;
}
inline constexpr size_t kScreenCount = 22;

inline void paint(std::vector<uint8_t>& f, const Crop& c) {
    if (!c.px) return;
    size_t n = 0;
    for (int y = c.y0; y < c.y1; ++y)
        for (int x = c.x0; x < c.x1; ++x)
            for (int k = 0; k < 3; ++k) f[(static_cast<size_t>(y) * 160 + x) * 3 + k] = c.px[n++];
}

// A flat 160x90 frame of one colour.
inline std::vector<uint8_t> flat(uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> f(160 * 90 * 3);
    for (size_t i = 0; i < f.size(); i += 3) { f[i] = r; f[i + 1] = g; f[i + 2] = b; }
    return f;
}

inline void fill_rect(std::vector<uint8_t>& f, int x0, int y0, int x1, int y1, uint8_t v) {
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            for (int k = 0; k < 3; ++k) f[(static_cast<size_t>(y) * 160 + x) * 3 + k] = v;
}

// The 160x90 grid of a display ref_w x ref_h showing a solid `level` rectangle (pixels) over `bg`:
// every cell is blended by the share of its area the rectangle covers.
inline std::vector<uint8_t> with_rect(const uint8_t bg[3], int ref_w, int ref_h,
                                      int rx0, int ry0, int rx1, int ry1, uint8_t level) {
    auto f = flat(bg[0], bg[1], bg[2]);
    for (int cy = 0; cy < 90; ++cy)
        for (int cx = 0; cx < 160; ++cx) {
            const double px0 = cx * ref_w / 160.0, px1 = (cx + 1) * ref_w / 160.0;
            const double py0 = cy * ref_h / 90.0, py1 = (cy + 1) * ref_h / 90.0;
            const double ox = std::max(0.0, std::min(px1, double(rx1)) - std::max(px0, double(rx0)));
            const double oy = std::max(0.0, std::min(py1, double(ry1)) - std::max(py0, double(ry0)));
            const double cov = ox * oy / ((px1 - px0) * (py1 - py0));
            for (int k = 0; k < 3; ++k) {
                const double v = bg[k] + (level - bg[k]) * cov;
                f[(static_cast<size_t>(cy) * 160 + cx) * 3 + k] = static_cast<uint8_t>(v + 0.5);
            }
        }
    return f;
}

// The 800x600 card centred on a display of ref_w x ref_h.
inline std::vector<uint8_t> card_frame(const uint8_t bg[3], int ref_w, int ref_h) {
    const int x0 = (ref_w - 800) / 2, y0 = (ref_h - 600) / 2;
    return with_rect(bg, ref_w, ref_h, x0, y0, x0 + 800, y0 + 600, 255);
}

// A named setup screen as a 160x90 RGB frame. An unknown name is a bug in the test.
inline std::vector<uint8_t> screen(std::string_view name) {
    for (size_t i = 0; i < kScreenCount; ++i) {
        const Screen& s = screens()[i];
        if (s.name != name) continue;
        auto f = s.parent ? screen(s.parent) : s.white_card ? card_frame(s.bg, s.ref_w, s.ref_h) : flat(s.bg[0], s.bg[1], s.bg[2]);
        paint(f, s.crop);
        paint(f, s.extra);
        return f;
    }
    std::cerr << "no synthetic setup frame named " << name << "\n";
    std::abort();
}

inline int ref_w(std::string_view name) {
    for (size_t i = 0; i < kScreenCount; ++i) if (screens()[i].name == name) return screens()[i].ref_w;
    std::abort();
}

// Screens that are not setup screens, drawn from the properties the checks need.
// An ordinary app window: white content, wider than any Setup Assistant card (aspect 3.7).
inline std::vector<uint8_t> normal_app(int ref_w, int ref_h) {
    return with_rect(kDesk, ref_w, ref_h, ref_w / 10, ref_h * 3 / 10, ref_w * 9 / 10, ref_h * 3 / 10 + (ref_w * 8 / 10) * 27 / 100, 255);
}

// Recovery: dark neutral desktop (52, more than 24 from the slate Terminal so a slate window counts as new), a menu bar whose left end holds light menu titles, one light
// options window (200, below any card level).
inline std::vector<uint8_t> recovery() {
    auto f = flat(52, 52, 52);
    fill_rect(f, 0, 0, 160, 1, 30);
    for (int x = 4; x < 22; x += 3) fill_rect(f, x, 0, x + 2, 1, 200);
    fill_rect(f, 50, 25, 80, 50, 200);
    return f;
}

// Sequoia's Country screen: a 236 light-grey card on a coloured wallpaper (no crop for it).
inline std::vector<uint8_t> sequoia_country() {
    const uint8_t wall[3] = {96, 100, 130};
    return with_rect(wall, 1920, 1080, 560, 240, 1360, 840, 236);
}

// Dark screens that are not Recovery: the VoiceOver tutorial (dark neutral, no menu titles) and
// the boot logo (pure black with a light mark).
inline std::vector<uint8_t> voiceover() { return flat(38, 38, 40); }
inline std::vector<uint8_t> boot_logo() {
    auto f = flat(0, 0, 0);
    fill_rect(f, 74, 40, 86, 52, 235);
    return f;
}

}  // namespace sa_frames
