#pragma once
// P3 W1: WaylandHost, a plain libwayland-client client: one xdg_toplevel per Mac window (replaces
// WSMac's DirectComposition RootlessCompositor). One thread, "wsmac-wayland", touches Wayland objects.
#include "wsm/window_sink.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace wsm::desktop {

struct HostEvents {              // called on the Wayland thread; must not block
    // Surface-local logical px (the streamer divides by ui_scale, P3 W4); id 0: the pointer left our windows.
    std::function<void(uint64_t id, double x_px, double y_px)> pointer;
    std::function<void(uint64_t id, const char* qemu_button, bool down)> button;  // "left" "right" "middle" "side" "extra"
    std::function<void(uint64_t id, double dx, double dy)> scroll;           // in wheel notches (value120 / 120; 15 px per notch)
    std::function<void(uint64_t id, uint32_t evdev, bool down)> key;
    std::function<void(uint64_t id, bool focused)> focus;
    std::function<void(uint64_t id, int w_px, int h_px, WinState)> configure;   // logical px, 0 = client chooses
    std::function<void(uint64_t id)> close;
    std::function<void(std::string text)> host_selection;   // W5: the host selection (valid UTF-8, <= kClipboardMax) from a short-lived reader thread; never blocks
    // W6: the file paths of a text/uri-list drop (parse_uri_list: decoded, untrusted); surface-local logical px like pointer.
    std::function<void(uint64_t id, std::vector<std::string> uris, double x_px, double y_px)> drop;
    std::function<void()> display_lost;
};

// Pure parts, tested without a compositor.
class FramePacer {               // one per surface
public:
    bool may_commit() const { return !pending_; }   // no frame callback pending
    void committed() { pending_ = true; }           // a frame callback was requested
    void frame_done() { pending_ = false; }
private:
    bool pending_ = false;
};

class ShmRing {                  // two memfd-backed buffers per surface
public:
    struct Buf {                         // owns its memfd and mapping (move-only)
        int id = -1, fd = -1;
        uint8_t* data = nullptr;
        size_t size = 0;
        int w = 0, h = 0;
        bool busy = false, retired = false;
        Buf() = default;
        Buf(Buf&& o) noexcept { *this = std::move(o); }
        Buf& operator=(Buf&& o) noexcept;
        Buf(const Buf&) = delete;
        Buf& operator=(const Buf&) = delete;
        ~Buf();
    };
    uint8_t* acquire(int w_px, int h_px);   // nullptr when both are busy; re-creates on size change
    void released(int index);               // index: a Buf id (unique for the ring's life)
    int last() const { return last_; }      // the id acquire returned last
    const Buf* find(int index) const;       // nullptr once destroyed
private:
    std::vector<Buf> bufs_;
    int w_ = 0, h_ = 0, next_id_ = 0, last_ = -1;
};

class SurfaceQueue {             // FramePacer + the one waiting frame + the counters, per surface
public:
    bool offer();                // a new frame: true = commit now; false = it waits (a waiting one is replaced: skipped++)
    bool frame_done();           // true = commit the waiting frame now
    void committed();            // presented++
    bool may_commit() const { return pacer_.may_commit(); }
    WindowSink::Stats stats() const { return stats_; }
private:
    FramePacer pacer_;
    bool waiting_ = false;
    WindowSink::Stats stats_;
};

// Popups (id -> parent id) in the order xdg-shell destroys them, each before its parent: root's
// descendants (root not listed), or with root 0 every popup.
std::vector<uint64_t> popup_teardown(const std::map<uint64_t, uint64_t>& parent_of, uint64_t root);

// The input region of a frame (P3 W4 fix 1): clicks on its transparent pixels (rounded corners, the
// runtime's backdrop around a window) pass through to what is below, as beta.1's HTTRANSPARENT did.
// Cells of 8 buffer px, each sampled at its centre (alpha >= 16 = opaque), merged into runs per
// row and equal neighbouring rows into one rect; a mask that needs more than kMaxInputRects is
// sampled again with cells twice the size. Buffer px. Empty: every cell is opaque (the full,
// default region); one empty Rect: nothing is.
inline constexpr size_t kMaxInputRects = 64;
std::vector<Rect> input_rects(const uint8_t* bgra, int w, int h, int stride);

class WaylandHost final : public WindowSink {
public:
    static std::unique_ptr<WaylandHost> connect(const std::string& display, HostEvents ev);   // nullptr on failure
    // Destroys every surface and joins the thread. Destroy the host off the Wayland thread (never from a
    // HostEvents callback such as display_lost: it would join itself), after every producer has stopped
    // calling it.
    ~WaylandHost() override;

    void upsert(const WinDesc&) override;
    void destroy(uint64_t id) override;
    bool present(uint64_t id, int w_px, int h_px, int stride, const uint8_t* bgra, Rect dirty) override;
    float ui_scale() const override;
    void set_state(uint64_t id, WinState) override;
    void move_by_user(uint64_t id) override;
    void activate(uint64_t id, const std::string& token) override;
    void set_clipboard_text(const std::string& utf8) override;
    void inhibit_shortcuts(bool on) override;
    Stats stats(uint64_t id) const override;

    struct Impl;
private:
    explicit WaylandHost(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace wsm::desktop
