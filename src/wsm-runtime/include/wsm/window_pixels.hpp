#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace wsm::runtime {
// Title-bar heuristics of the window streamer (P6 G1, TD-23). Frames are BGRA, row-major,
// in frame pixels; they hold for light and dark title bars alike.

// Centres of macOS's minimize (yellow) and zoom (green) buttons; nullopt where the frame does
// not show the button, so the caller keeps the profile geometry or what it saw last.
struct ButtonCentres { std::optional<std::pair<int, int>> minimize, zoom; };

// A window that cannot zoom (Calculator) draws its green button grey, so that centre comes from
// the red and yellow ones: the three buttons are evenly spaced on one line.
inline ButtonCentres find_title_buttons(const uint8_t* px, int w, int h, double scale) {
    long sx[3] = {}, sy[3] = {}, n[3] = {};   // red (close), yellow, green
    const int max_y = std::min(h, static_cast<int>(56 * scale)), max_x = std::min(w, static_cast<int>(110 * scale));
    for (int ry = 0; ry < max_y; ++ry)
        for (int rx = 0; rx < max_x; ++rx) {
            const uint8_t* q = &px[(static_cast<size_t>(ry) * w + rx) * 4];
            if (q[3] < 200) continue;
            int k = -1;
            if (q[2] > 220 && q[1] > 150 && q[1] < 215 && q[0] < 110) k = 1;
            else if (q[1] > 160 && q[2] < 130 && q[0] < 130) k = 2;
            else if (q[2] > 200 && q[1] < 120 && q[0] < 120) k = 0;
            if (k >= 0) { sx[k] += rx; sy[k] += ry; ++n[k]; }
        }
    const long min_n = static_cast<long>(30 * scale * scale);
    double cx[3], cy[3];
    bool seen[3];
    for (int k = 0; k < 3; ++k) {
        seen[k] = n[k] > min_n;
        cx[k] = seen[k] ? static_cast<double>(sx[k]) / n[k] : 0;
        cy[k] = seen[k] ? static_cast<double>(sy[k]) / n[k] : 0;
    }
    if (seen[0] && seen[1] && !seen[2]) { cx[2] = 2 * cx[1] - cx[0]; cy[2] = cy[1]; seen[2] = true; }
    else if (seen[0] && seen[2] && !seen[1]) { cx[1] = (cx[0] + cx[2]) / 2; cy[1] = cy[2]; seen[1] = true; }
    ButtonCentres c;
    if (seen[1]) c.minimize = std::make_pair(static_cast<int>(cx[1]), static_cast<int>(cy[1]));
    if (seen[2]) c.zoom = std::make_pair(static_cast<int>(cx[2]), static_cast<int>(cy[2]));
    return c;
}

// No edge between neighbouring pixels around (x, y) (icons, glyphs and outlines have edges):
// a plain spot of the title bar, whatever its brightness.
inline bool caption_is_plain(const uint8_t* px, int w, int h, int x, int y) {
    auto at = [&](int xx, int yy) { return &px[(static_cast<size_t>(yy) * w + xx) * 4]; };
    auto diff = [](const uint8_t* a, const uint8_t* b) {
        return std::max(std::abs(a[0] - b[0]), std::max(std::abs(a[1] - b[1]), std::abs(a[2] - b[2])));
    };
    for (int dy = -5; dy <= 5; ++dy) {
        const int yy = y + dy;
        if (yy < 0 || yy + 1 >= h) continue;
        for (int dx = -7; dx <= 7; ++dx) {
            const int xx = x + dx;
            if (xx < 0 || xx + 1 >= w) continue;
            const uint8_t* q = at(xx, yy);
            if (diff(q, at(xx + 1, yy)) > 8 || diff(q, at(xx, yy + 1)) > 8) return false;
        }
    }
    return true;
}

struct PixelRect {   // frame pixels, x1 and y1 exclusive
    int x0, y0, x1, y1;
    bool operator==(const PixelRect&) const = default;
};

// A window's own background: the most common colour of rows through its content (below the
// title bar), skipping the parts other windows cover. Light grey when nothing of it is seen.
inline std::array<uint8_t, 4> background_fill(const uint8_t* px, int w, int h, const std::vector<PixelRect>& skip) {
    std::array<uint8_t, 4> fill{236, 236, 236, 255};
    std::map<uint32_t, int> hist;
    for (int row = std::min(h - 1, 60); row < h; row += std::max(1, h / 16))
        for (int c = 0; c < w; c += 3) {
            bool hid = false;
            for (const PixelRect& rc : skip) hid |= c >= rc.x0 && c < rc.x1 && row >= rc.y0 && row < rc.y1;
            if (hid) continue;
            const uint8_t* q = &px[(static_cast<size_t>(row) * w + c) * 4];
            hist[q[0] | (q[1] << 8) | (q[2] << 16)]++;
        }
    int best = 0;
    for (const auto& [k, n] : hist)
        if (n > best) { best = n; fill[0] = k & 255; fill[1] = (k >> 8) & 255; fill[2] = (k >> 16) & 255; }
    return fill;
}

// The capture loop's crop (P5 F3, TD-27): w x h pixels at (x, y) of a frame src_w pixels wide,
// with bpp 4 (QEMU's VNC framebuffer: B,G,R,X) or 3 (a screendump: R,G,B), into opaque BGRA rows of
// w * 4 bytes, the byte order of wl_shm ARGB8888. VNC's X byte is undefined, so alpha is set here,
// in the same pass as the copy. The caller keeps the rectangle inside the frame.
inline void crop_opaque_bgra(uint8_t* dst, const uint8_t* src, int src_w, int bpp, int x, int y, int w, int h) {
    for (int row = 0; row < h; ++row) {
        const uint8_t* s = src + (static_cast<size_t>(y + row) * src_w + x) * bpp;
        uint8_t* d = dst + static_cast<size_t>(row) * w * 4;
        if (bpp == 4)   // whole words: GCC vectorizes this, not the byte-wise form (3x slower, P5.md F3)
            for (int c = 0; c < w; ++c) {
                uint32_t p;
                std::memcpy(&p, s + c * 4, 4);
                p |= std::endian::native == std::endian::little ? 0xFF000000u : 0xFFu;   // byte 3
                std::memcpy(d + c * 4, &p, 4);
            }
        else
            for (int c = 0; c < w; ++c, s += 3, d += 4) { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255; }
    }
}

// Clip premultiplied BGRA geometrically. The pixels outside a Mac window can
// belong to another app, so a desktop-colour key cannot identify its corners.
inline void round_window_pixels(uint8_t* pixels, int width, int height, double radius) {
    if (!pixels || width <= 0 || height <= 0) return;
    radius = std::clamp(radius, 0.0, std::min(width, height) / 2.0);
    if (radius < 1) return;
    const int extent = static_cast<int>(std::ceil(radius));
    for (int y = 0; y < extent; ++y) for (int x = 0; x < extent; ++x) {
        const double dx = radius - x - 0.5, dy = radius - y - 0.5;
        const double coverage = std::clamp(radius + 0.5 - std::sqrt(dx * dx + dy * dy), 0.0, 1.0);
        if (coverage >= 1) continue;
        const int xs[] = {x, width - 1 - x}, ys[] = {y, height - 1 - y};
        for (int yy : ys) for (int xx : xs) {
            auto p = pixels + (static_cast<size_t>(yy) * width + xx) * 4;
            for (int c = 0; c < 4; ++c) p[c] = static_cast<uint8_t>(p[c] * coverage + 0.5);
        }
    }
}
}
