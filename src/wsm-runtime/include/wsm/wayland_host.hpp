#pragma once
// P3 W1: WaylandHost, a plain libwayland-client client: one xdg_toplevel per Mac window (replaces
// WSMac's DirectComposition RootlessCompositor). One thread, "wsmac-wayland", touches Wayland objects.
#include "wsm/window_sink.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

struct xkb_state;
struct xkb_compose_state;

namespace wsm::desktop {

struct HostEvents {              // called on the Wayland thread; must not block
    // Surface-local logical px (the streamer divides by ui_scale, P3 W4); id 0: the pointer left our windows.
    std::function<void(uint64_t id, double x_px, double y_px)> pointer;
    std::function<void(uint64_t id, const char* qemu_button, bool down)> button;  // "left" "right" "middle" "side" "extra"
    std::function<void(uint64_t id, double dx, double dy)> scroll;           // in wheel notches (value120 / 120; 15 px per notch)
    std::function<void(uint64_t id, uint32_t evdev, bool down, const KeyInfo& info)> key;   // info: N2a, from the host keymap
    // P6 N2a: text from zwp_text_input_v3 commits (IBus: dead keys, compose, IMEs) and xkb compose results.
    std::function<void(uint64_t id, std::string utf8)> text;
    // [experimental] textInput: true = enable zwp_text_input_v3 on our surfaces. Empty or false: never enabled.
    std::function<bool()> text_input_on;
    // [experimental] fractionalScale (P6 G2): true = bind wp_fractional_scale_v1 (host_scale in stats, a sharp
    // pointer at 125-200 %). Empty or false: never bound, the pointer as before.
    std::function<bool()> fractional_scale_on;
    std::function<void(uint64_t id, bool focused)> focus;
    std::function<void(uint64_t id, int w_px, int h_px, WinState)> configure;   // logical px, 0 = client chooses
    std::function<void(uint64_t id)> close;
    std::function<void(std::string text)> host_selection;   // W5: the host selection (valid UTF-8, <= kClipboardMax) from a short-lived reader thread; never blocks
    // W7 (W5 M4, privacy): false = Settings turned sharing off; the host selection is then not read at all. Empty: on.
    std::function<bool()> clipboard_on;
    // W6: the file paths of a text/uri-list drop (parse_uri_list: decoded, untrusted); surface-local logical px like pointer.
    std::function<void(uint64_t id, std::vector<std::string> uris, double x_px, double y_px)> drop;
    std::function<void()> display_lost;
};

// P6 N2a: what the key evdev makes now on the host layout (state after the compositor's modifiers).
// compose (may be null) is fed on presses: a key that starts or continues a sequence is dead, and a
// finished sequence's text goes to *composed (the key itself is then dead too).
KeyInfo xkb_key_info(xkb_state* state, xkb_compose_state* compose, uint32_t evdev, bool down, std::string* composed);

// Pure parts, tested without a compositor.
// P6 G2: wp_fractional_scale_v1.preferred_scale is the scale times 120.
inline double scale_from_v120(uint32_t v) { return v ? v / 120.0 : 1.0; }
// The pointer image size in buffer px for a logical size at the host scale: lround(logical * scale), 16..256.
int cursor_buffer_px(int logical, double host_scale);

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
    void set_ui_scale(float k) override;   // W7: viewports, popup positions and input regions follow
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

// P3 W7: quinced's lazy display (spec 9). The streamer's sink for its whole life: calls go to the
// connected host, and are dropped (present: false) while there is none. connect() makes the host on
// first need and again after display_lost; a lost host is destroyed there, on the caller's thread
// (never the Wayland thread, never under a streamer lock), once no sink call can still be using it.
class LazyDesktop final : public WindowSink {
public:
    using Connect = std::function<std::unique_ptr<WindowSink>(HostEvents)>;   // nullptr: no display
    // ev: the streamer's callbacks (bind_input); display_lost is chained, not replaced. on_connected
    // runs after each new connection, outside the sink lock (quinced: start the streamer, re-upsert).
    LazyDesktop(Connect connect, HostEvents ev, std::function<void()> on_connected = {});
    ~LazyDesktop() override { disconnect(); }
    WindowSink* connect();     // this, or nullptr when no host can be made now
    bool connected() const;    // a live host now; never connects
    void disconnect();         // destroys the host: after the streamer stopped, before it is destroyed

    void upsert(const WinDesc& d) override { with([&](WindowSink& h) { h.upsert(d); }); }
    void destroy(uint64_t id) override { with([&](WindowSink& h) { h.destroy(id); }); }
    bool present(uint64_t id, int w_px, int h_px, int stride, const uint8_t* bgra, Rect dirty) override {
        bool shown = false;
        with([&](WindowSink& h) { shown = h.present(id, w_px, h_px, stride, bgra, dirty); });
        return shown;
    }
    float ui_scale() const override { return scale_.load(); }
    void set_ui_scale(float k) override { scale_.store(k); with([&](WindowSink& h) { h.set_ui_scale(k); }); }
    void set_state(uint64_t id, WinState s) override { with([&](WindowSink& h) { h.set_state(id, s); }); }
    void move_by_user(uint64_t id) override { with([&](WindowSink& h) { h.move_by_user(id); }); }
    void activate(uint64_t id, const std::string& t) override { with([&](WindowSink& h) { h.activate(id, t); }); }
    void set_clipboard_text(const std::string& s) override { with([&](WindowSink& h) { h.set_clipboard_text(s); }); }
    void inhibit_shortcuts(bool on) override { with([&](WindowSink& h) { h.inhibit_shortcuts(on); }); }
    Stats stats(uint64_t id) const override {
        Stats s;
        with([&](WindowSink& h) { s = h.stats(id); });
        return s;
    }

private:
    void drop_host();
    template <class F> void with(F f) const {   // shared: sink calls never block (window_sink.hpp)
        std::shared_lock<std::shared_mutex> l(mu_);
        if (host_) f(*host_);
    }
    Connect connect_;
    HostEvents ev_;
    std::function<void()> on_connected_;
    std::mutex connect_mu_;                  // one connect() or disconnect() at a time
    mutable std::shared_mutex mu_;           // host_: shared for sink calls, exclusive to swap it
    std::unique_ptr<WindowSink> host_;
    std::shared_ptr<std::atomic<bool>> lost_ = std::make_shared<std::atomic<bool>>(false);
    std::atomic<float> scale_{1.0f};
};

} // namespace wsm::desktop
