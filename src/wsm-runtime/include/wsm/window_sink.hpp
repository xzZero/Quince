#pragma once
// P3 W1: what the window streamer needs from the desktop. WaylandHost implements it; FakeSink in tests.
#include "wsm/text_route.hpp"

#include <cstdint>
#include <string>

namespace wsm::desktop {

struct Rect { int x = 0, y = 0, w = 0, h = 0; bool operator==(const Rect&) const = default; };
enum class WinState { Normal, Minimized, Maximized, Fullscreen };

// P6 N2a: what a key makes on the host layout (WaylandHost reads it with libxkbcommon). The default
// (no keymap) routes every key as a positional key, as before.
struct KeyInfo { char32_t produced = 0; wsm::runtime::KeyMods mods; bool dead = false; uint32_t level1_sym = 0; };

struct WinDesc {
    uint64_t id = 0;             // WindowStreamer::kIdBase | guest wid
    int w_pt = 0, h_pt = 0;      // guest points
    std::string app_id, title;   // already sanitised by the streamer
    uint64_t parent = 0;         // toplevel: xdg_toplevel.set_parent; popup: its parent toplevel (required)
    bool popup = false;          // xdg_popup without grab, placed at (x_pt, y_pt) relative to the parent
    int x_pt = 0, y_pt = 0;
    bool above_parent = false;   // the menu bar: anchored to the parent's top edge, gravity top
};

// Rule for implementations: no call blocks on, or calls back into, the caller. The streamer calls
// upsert and destroy while holding its own window-list lock (W2).
class WindowSink {
public:
    virtual ~WindowSink() = default;
    virtual void upsert(const WinDesc&) = 0;
    virtual void destroy(uint64_t id) = 0;
    // Pixels in guest pixels, premultiplied BGRA; dirty in buffer pixels. false: not shown (no
    // window yet, or both buffers busy); the latest frame per window is kept and shown on the next frame callback.
    virtual bool present(uint64_t id, int w_px, int h_px, int stride, const uint8_t* bgra, Rect dirty) = 0;
    virtual float ui_scale() const = 0;                 // logical px per guest point (Display setting; auto = 1)
    virtual void set_ui_scale(float) {}                 // P3 W7: the Display setting changed (1..3)
    virtual void set_state(uint64_t id, WinState) = 0;
    virtual void move_by_user(uint64_t id) = 0;         // xdg_toplevel.move with the last press serial
    virtual void activate(uint64_t id, const std::string& token) = 0;   // "" = request our own token
    virtual void set_clipboard_text(const std::string& utf8) = 0;
    virtual void inhibit_shortcuts(bool on) = 0;
    // presented: wl_surface.commit calls with a new buffer; skipped: frames replaced by a newer
    // one before they were committed. P5 reads both through /api/stream/windows (W2).
    // host_scale (P6 G2): GNOME's preferred scale for the window (wp_fractional_scale_v1; 1 without it).
    struct Stats { uint64_t presented = 0, skipped = 0; double host_scale = 1.0; };
    virtual Stats stats(uint64_t id) const = 0;
};

} // namespace wsm::desktop
