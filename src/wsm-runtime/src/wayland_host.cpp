#include "wsm/wayland_host.hpp"

#include "wsm/clipboard_bridge.hpp"
#include "wsm/window_streamer.hpp"

#include "fractional-scale-v1-client-protocol.h"
#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <chrono>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

namespace wsm::desktop {

// ---- pure parts ----

ShmRing::Buf& ShmRing::Buf::operator=(Buf&& o) noexcept {
    // Swap: o frees what this held.
    std::swap(id, o.id);
    std::swap(fd, o.fd);
    std::swap(data, o.data);
    std::swap(size, o.size);
    std::swap(w, o.w);
    std::swap(h, o.h);
    std::swap(busy, o.busy);
    std::swap(retired, o.retired);
    return *this;
}

ShmRing::Buf::~Buf() {
    if (data) ::munmap(data, size);
    if (fd >= 0) ::close(fd);
    data = nullptr;
    fd = -1;
}

uint8_t* ShmRing::acquire(int w, int h) {
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return nullptr;
    if (w != w_ || h != h_) {   // busy ones stay until the compositor releases them
        std::erase_if(bufs_, [](const Buf& b) { return !b.busy; });
        for (auto& b : bufs_) b.retired = true;
        w_ = w;
        h_ = h;
    }
    int live = 0;
    for (auto& b : bufs_) {
        if (b.retired) continue;
        ++live;
        if (!b.busy) { b.busy = true; last_ = b.id; return b.data; }
    }
    if (live >= 2) return nullptr;
    Buf b;
    b.w = w;
    b.h = h;
    b.fd = ::memfd_create("quince-shm", MFD_CLOEXEC);
    if (b.fd < 0) return nullptr;
    const size_t size = size_t(w) * size_t(h) * 4;
    if (::ftruncate(b.fd, off_t(size)) != 0) return nullptr;
    void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, b.fd, 0);
    if (p == MAP_FAILED) return nullptr;
    b.data = static_cast<uint8_t*>(p);
    b.size = size;
    b.id = next_id_++;
    b.busy = true;
    last_ = b.id;
    bufs_.push_back(std::move(b));
    return bufs_.back().data;
}

void ShmRing::released(int index) {
    for (auto it = bufs_.begin(); it != bufs_.end(); ++it) {
        if (it->id != index) continue;
        it->busy = false;
        if (it->retired) bufs_.erase(it);
        return;
    }
}

const ShmRing::Buf* ShmRing::find(int index) const {
    for (auto& b : bufs_) if (b.id == index) return &b;
    return nullptr;
}

bool SurfaceQueue::offer() {
    if (pacer_.may_commit() && !waiting_) return true;
    if (waiting_) ++stats_.skipped;
    waiting_ = true;
    return false;
}

bool SurfaceQueue::frame_done() {
    pacer_.frame_done();
    bool w = waiting_;
    waiting_ = false;
    return w;
}

void SurfaceQueue::committed() {
    pacer_.committed();
    ++stats_.presented;
}

// ---- the host ----

namespace {

constexpr int kMaxPx = 16384;

// RAII owners for Wayland proxies: Own<T, destroy-fn>.
template <auto Fn> struct Destroy {
    template <class T> void operator()(T* p) const { Fn(p); }
};
template <class T, auto Fn> using Own = std::unique_ptr<T, Destroy<Fn>>;

void disconnect(wl_display* d) {
    wl_display_flush(d);
    wl_display_disconnect(d);
}

struct UniqueFd {
    int v = -1;
    UniqueFd() = default;
    explicit UniqueFd(int fd) : v(fd) {}
    UniqueFd(UniqueFd&& o) noexcept : v(std::exchange(o.v, -1)) {}
    UniqueFd& operator=(UniqueFd&& o) noexcept { std::swap(v, o.v); return *this; }
    ~UniqueFd() { if (v >= 0) ::close(v); }
};

Rect clamp(Rect r, int w, int h) {   // in int64: dirty rects come from guest data
    int64_t x0 = std::max<int64_t>(0, r.x), y0 = std::max<int64_t>(0, r.y);
    int64_t x1 = std::min<int64_t>(w, int64_t(r.x) + std::max(0, r.w)), y1 = std::min<int64_t>(h, int64_t(r.y) + std::max(0, r.h));
    return x1 > x0 && y1 > y0 ? Rect{int(x0), int(y0), int(x1 - x0), int(y1 - y0)} : Rect{};
}
Rect unite(Rect a, Rect b) {
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    int x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    return {x0, y0, std::max(a.x + a.w, b.x + b.w) - x0, std::max(a.y + a.h, b.y + b.h) - y0};
}
void copy_rows(uint8_t* dst, const uint8_t* src, int w, int h, int stride) {
    for (int y = 0; y < h; ++y) std::memcpy(dst + size_t(y) * w * 4, src + size_t(y) * stride, size_t(w) * 4);
}
const char* qemu_button(uint32_t b) {
    switch (b) {
    case BTN_LEFT: return "left";
    case BTN_RIGHT: return "right";
    case BTN_MIDDLE: return "middle";
    case BTN_SIDE: return "side";
    case BTN_EXTRA: return "extra";
    default: return nullptr;
    }
}

// Members are destroyed in reverse order: inhibitor, frame callback, role, xdg_surface, viewport,
// buffers, then the wl_surface (xdg-shell's order).
struct Surface {
    WaylandHost::Impl* host = nullptr;
    WinDesc d;
    uint64_t gen = 0;   // tells a re-created window with the same id apart
    Own<wl_surface, wl_surface_destroy> surf;
    Own<wp_fractional_scale_v1, wp_fractional_scale_v1_destroy> fs;   // P6 G2: [experimental] fractionalScale only
    double host_scale = 1.0;          // its preferred_scale (written under Impl::mu on the Wayland thread)
    // Under Impl::mu (present runs on the streamer's thread):
    ShmRing ring;
    std::map<int, Own<wl_buffer, wl_buffer_destroy>> bufs;   // ring id -> wl_buffer
    Own<wp_viewport, wp_viewport_destroy> vp;
    Own<xdg_surface, xdg_surface_destroy> xs;
    Own<xdg_toplevel, xdg_toplevel_destroy> top;
    Own<xdg_popup, xdg_popup_destroy> pop;
    Own<wl_callback, wl_callback_destroy> cb;
    Own<zwp_keyboard_shortcuts_inhibitor_v1, zwp_keyboard_shortcuts_inhibitor_v1_destroy> inhib;
    // Input region in buffer px (input_rects): wanted from the newest frame, and the one last committed.
    std::vector<Rect> input_want, input_sent;
    bool configured = false;
    bool mapped = false;              // a buffer was committed (a popup's parent must be mapped first)
    SurfaceQueue q;
    std::vector<uint8_t> spill;       // the latest frame not yet in a buffer
    bool spill_pending = false;
    int fw = 0, fh = 0;               // size of the latest frame
    Rect damage;                      // dirty since the last reserved commit
};

struct TokenReq {
    WaylandHost::Impl* host;
    uint64_t id;
    Own<xdg_activation_token_v1, xdg_activation_token_v1_destroy> tok;
};

} // namespace

// Members are destroyed in reverse order: windows and tokens first, then globals, the display last.
struct WaylandHost::Impl {
    HostEvents ev;
    Own<wl_display, disconnect> dpy;
    UniqueFd efd;
    Own<wl_registry, wl_registry_destroy> reg;
    Own<wl_compositor, wl_compositor_destroy> comp;
    Own<wl_shm, wl_shm_destroy> shm;
    Own<xdg_wm_base, xdg_wm_base_destroy> wm;
    uint32_t wm_ver = 0;
    Own<wp_viewporter, wp_viewporter_destroy> vpr;
    Own<wp_fractional_scale_manager_v1, wp_fractional_scale_manager_v1_destroy> fsm;   // P6 G2: bound only with fractionalScale on
    Own<xdg_activation_v1, xdg_activation_v1_destroy> act;
    Own<zwp_keyboard_shortcuts_inhibit_manager_v1, zwp_keyboard_shortcuts_inhibit_manager_v1_destroy> inhm;
    Own<wl_seat, wl_seat_destroy> seat;
    uint32_t seat_ver = 0;
    Own<wl_pointer, wl_pointer_destroy> ptr;
    Own<wl_keyboard, wl_keyboard_destroy> kbd;
    // P6 N2a: the compositor's keymap (Wayland thread). Declared after kbd: freed before it.
    Own<xkb_context, xkb_context_unref> xctx;
    Own<xkb_keymap, xkb_keymap_unref> xmap;
    Own<xkb_state, xkb_state_unref> xstate;
    Own<xkb_compose_table, xkb_compose_table_unref> xctable;
    Own<xkb_compose_state, xkb_compose_state_unref> xcompose;
    bool bad_keymap_logged = false, surrounding_logged = false;
    // zwp_text_input_v3 (bound at v1, one per seat): enabled while it is on one of our surfaces.
    Own<zwp_text_input_manager_v3, zwp_text_input_manager_v3_destroy> tim;
    Own<zwp_text_input_v3, zwp_text_input_v3_destroy> ti;
    uint64_t ti_focus = 0;
    bool ti_enabled = false;
    wsm::runtime::TextInputBatch ti_batch;
    double ptr_x = 0, ptr_y = 0;   // the last pointer point in its surface (the IME window goes near it)
    // W5 clipboard (Wayland thread only, except the workers). Declared after seat: destroyed before it.
    Own<wl_data_device_manager, wl_data_device_manager_destroy> ddm;
    Own<wl_data_device, wl_data_device_release> ddev;
    struct Offer { Own<wl_data_offer, wl_data_offer_destroy> o; std::vector<std::string> mimes; uint32_t action = 0; };
    std::map<wl_data_offer*, Offer> offers;   // every wl_data_offer the compositor introduced, until the next selection
    // W6 drag and drop (Wayland thread): the offer is taken out of `offers` on enter, so a selection change cannot destroy it.
    struct Drag { Offer offer; uint64_t win = 0; double x = 0, y = 0; bool uri = false; } drag;
    std::map<wl_data_offer*, Offer> dropping;   // a drop being read, until its worker has posted the finish
    Own<wl_data_source, wl_data_source_destroy> src;   // our selection: the guest's text
    std::string src_text;
    wsm::runtime::SelectionSeq sel_seq;   // W5 review I1: the newest host selection wins
    std::optional<std::string> pending_text;   // guest text waiting for keyboard focus (the latest wins)
    struct Worker { std::thread t; std::shared_ptr<std::atomic<bool>> done; };
    std::mutex wk_mu;
    std::vector<Worker> workers;   // clipboard pipe readers and writers: at most kMaxWorkers, reaped here, joined in ~Impl
    Own<wl_cursor_theme, wl_cursor_theme_destroy> ctheme;
    Own<wl_surface, wl_surface_destroy> csurf;
    int chx = 0, chy = 0;
    Own<wp_viewport, wp_viewport_destroy> cvp;   // P6 G2: the pointer image at its logical size (fsm only)
    int cbase = 24;                // XCURSOR_SIZE or 24, logical px
    double cscale = 1.0;           // the scale the pointer image was loaded for
    uint32_t enter_serial = 0;
    std::thread th;
    std::atomic<bool> stop{false};
    // The Display setting (W7 set_ui_scale): written on the Wayland thread, read by ui_scale() anywhere.
    std::atomic<float> scale{1.0f};

    mutable std::mutex mu;   // guards wins (written on the Wayland thread only), tasks, lost, Surface queue state
    std::list<TokenReq> tokens;   // Wayland thread only
    std::map<uint64_t, std::unique_ptr<Surface>> wins;
    std::vector<std::function<void()>> tasks;
    bool lost = false;
    uint64_t next_gen = 1;

    // Wayland thread only.
    uint64_t ptr_focus = 0, kbd_focus = 0;
    uint32_t last_serial = 0, press_serial = 0;
    double ax[2] = {0, 0}, a120[2] = {0, 0};
    bool has120[2] = {false, false};
    bool inhibit = false;

    ~Impl();
    void post(std::function<void()> f);
    void wake() { uint64_t one = 1; if (::write(efd.v, &one, sizeof one) < 0) {} }   // a full counter still wakes
    Surface* get(uint64_t id) { auto it = wins.find(id); return it == wins.end() ? nullptr : it->second.get(); }
    int lp(int pt) const { return int(std::clamp<long long>(std::llround(std::clamp(pt, 1, kMaxPx) * double(scale.load())), 1, kMaxPx)); }
    bool ready(const Surface& s);
    void run();
    void drop_windows();
    void do_upsert(const WinDesc& d);
    void do_destroy(uint64_t id);
    xdg_positioner* positioner(const WinDesc& d, const Surface& parent);
    void commit_locked(Surface& s, int buf_id, Rect damage);
    void send_input_region(Surface& s, bool always);
    void rescale_all(float k);
    void try_flush(Surface& s);
    bool load_cursor(double k);   // P6 G2: the theme pointer at k (1 and no fsm: exactly as before G2)
    void set_inhibitor(Surface& s);
    void flush_scroll();
    bool spawn_worker(std::function<void()> fn);
    void offer_text(std::string text);
    void selection_changed(wl_data_offer* offer);
    Offer* find_offer(wl_data_offer* o);
    void drag_enter(uint32_t serial, wl_surface* surf, wl_fixed_t x, wl_fixed_t y, wl_data_offer* o);
    void drag_drop();
    void drop_done(wl_data_offer* raw);
};

// ---- listeners ----

namespace {
using Impl = WaylandHost::Impl;
Surface* of(wl_surface* s) { return s ? static_cast<Surface*>(wl_surface_get_user_data(s)) : nullptr; }

const wl_buffer_listener kBuffer = {[](void* data, wl_buffer* b) {
    auto* s = static_cast<Surface*>(data);
    std::lock_guard<std::mutex> l(s->host->mu);
    for (auto it = s->bufs.begin(); it != s->bufs.end(); ++it) {
        if (it->second.get() != b) continue;
        s->ring.released(it->first);
        if (!s->ring.find(it->first)) s->bufs.erase(it);
        break;
    }
    s->host->try_flush(*s);
}};

const wl_callback_listener kFrame = {[](void* data, wl_callback*, uint32_t) {
    auto* s = static_cast<Surface*>(data);
    s->cb.reset();
    std::lock_guard<std::mutex> l(s->host->mu);
    s->q.frame_done();
    s->host->try_flush(*s);
}};

const xdg_wm_base_listener kWm = {[](void*, xdg_wm_base* wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }};

const xdg_surface_listener kXdgSurface = {[](void* data, xdg_surface* xs, uint32_t serial) {
    auto* s = static_cast<Surface*>(data);
    xdg_surface_ack_configure(xs, serial);
    std::lock_guard<std::mutex> l(s->host->mu);
    s->configured = true;
    s->host->try_flush(*s);
}};

xdg_toplevel_listener make_toplevel_listener() {
    xdg_toplevel_listener t{};
    t.configure = [](void* data, xdg_toplevel*, int32_t w, int32_t h, wl_array* states) {
        auto* s = static_cast<Surface*>(data);
        WinState st = WinState::Normal;
        auto* v = static_cast<const uint32_t*>(states->data);
        for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
            if (v[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) st = WinState::Fullscreen;
            else if (v[i] == XDG_TOPLEVEL_STATE_MAXIMIZED && st != WinState::Fullscreen) st = WinState::Maximized;
        }
        Impl* h_ = s->host;
        if (h_->ev.configure)
            h_->ev.configure(s->d.id, w, h, st);
    };
    t.close = [](void* data, xdg_toplevel*) {
        auto* s = static_cast<Surface*>(data);
        if (s->host->ev.close) s->host->ev.close(s->d.id);
    };
    t.configure_bounds = [](void*, xdg_toplevel*, int32_t, int32_t) {};
    t.wm_capabilities = [](void*, xdg_toplevel*, wl_array*) {};
    return t;
}
const xdg_toplevel_listener kToplevel = make_toplevel_listener();

// No grab: popup_done only comes when the compositor drops the popup; the guest owns the menu's life.
const xdg_popup_listener kPopup = {
    [](void*, xdg_popup*, int32_t, int32_t, int32_t, int32_t) {},
    [](void*, xdg_popup*) {},
    [](void*, xdg_popup*, uint32_t) {},
};

const xdg_activation_token_v1_listener kToken = {[](void* data, xdg_activation_token_v1*, const char* token) {
    auto* r = static_cast<TokenReq*>(data);
    Impl* h = r->host;
    if (Surface* s = h->get(r->id); s && h->act) xdg_activation_v1_activate(h->act.get(), token, s->surf.get());
    h->tokens.remove_if([r](const TokenReq& t) { return &t == r; });   // destroys the token object
}};

// P6 G2: GNOME's scale for a window; the pointer follows the scale of the window under it.
const wp_fractional_scale_v1_listener kFractional = {[](void* data, wp_fractional_scale_v1*, uint32_t v120) {
    auto* s = static_cast<Surface*>(data);
    Impl* h = s->host;
    const double k = scale_from_v120(v120);
    { std::lock_guard<std::mutex> l(h->mu); s->host_scale = k; }
    if (h->ptr_focus == s->d.id && k != h->cscale && h->load_cursor(k) && h->ptr)
        wl_pointer_set_cursor(h->ptr.get(), h->enter_serial, h->csurf.get(), h->chx, h->chy);
}};

wl_pointer_listener make_pointer_listener() {
    wl_pointer_listener p{};
    p.enter = [](void* data, wl_pointer* ptr, uint32_t serial, wl_surface* surf, wl_fixed_t x, wl_fixed_t y) {
        auto* h = static_cast<Impl*>(data);
        Surface* s = of(surf);
        if (!s) return;
        h->ptr_focus = s->d.id;
        h->enter_serial = serial;
        if (h->fsm && s->host_scale != h->cscale) h->load_cursor(s->host_scale);
        if (h->csurf) wl_pointer_set_cursor(ptr, serial, h->csurf.get(), h->chx, h->chy);
        h->ptr_x = wl_fixed_to_double(x); h->ptr_y = wl_fixed_to_double(y);
        if (h->ev.pointer) h->ev.pointer(s->d.id, wl_fixed_to_double(x), wl_fixed_to_double(y));
    };
    p.leave = [](void* data, wl_pointer*, uint32_t, wl_surface*) {
        auto* h = static_cast<Impl*>(data);
        h->ptr_focus = 0;
        if (h->ev.pointer) h->ev.pointer(0, 0, 0);   // over none of our windows now
    };
    p.motion = [](void* data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        auto* h = static_cast<Impl*>(data);
        h->ptr_x = wl_fixed_to_double(x); h->ptr_y = wl_fixed_to_double(y);
        if (h->ptr_focus && h->ev.pointer) h->ev.pointer(h->ptr_focus, wl_fixed_to_double(x), wl_fixed_to_double(y));
    };
    p.button = [](void* data, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t state) {
        auto* h = static_cast<Impl*>(data);
        bool down = state == WL_POINTER_BUTTON_STATE_PRESSED;
        h->last_serial = serial;
        if (down) h->press_serial = serial;
        const char* name = qemu_button(button);
        if (h->ptr_focus && name && h->ev.button) h->ev.button(h->ptr_focus, name, down);
    };
    p.axis = [](void* data, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t v) {
        auto* h = static_cast<Impl*>(data);
        h->ax[axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? 0 : 1] += wl_fixed_to_double(v);
        if (h->seat_ver < WL_POINTER_FRAME_SINCE_VERSION) h->flush_scroll();
    };
    p.frame = [](void* data, wl_pointer*) { static_cast<Impl*>(data)->flush_scroll(); };
    p.axis_source = [](void*, wl_pointer*, uint32_t) {};
    p.axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {};
    p.axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {};
    p.axis_value120 = [](void* data, wl_pointer*, uint32_t axis, int32_t v120) {
        auto* h = static_cast<Impl*>(data);
        int i = axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? 0 : 1;
        h->a120[i] += v120;
        h->has120[i] = true;
    };
    return p;
}
const wl_pointer_listener kPointer = make_pointer_listener();

wl_keyboard_listener make_keyboard_listener() {
    wl_keyboard_listener k{};
    // N2a: the keymap goes into xkb, so a key carries what the host layout makes (KeyInfo). A bad
    // keymap keeps the old state.
    k.keymap = [](void* data, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size) {
        auto* h = static_cast<Impl*>(data);
        UniqueFd owned(fd);
        // L1: a file shorter than `size` would SIGBUS on read, so check it before mapping.
        struct stat sb{};
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0 || ::fstat(fd, &sb) != 0 || sb.st_size < static_cast<off_t>(size)) {
            if (!std::exchange(h->bad_keymap_logged, true)) std::fprintf(stderr, "keyboard: the compositor's keymap was not usable; keys go as positional keys\n");
            return;
        }
        void* map = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0 ? ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
        xkb_keymap* km = nullptr;
        if (map != MAP_FAILED) {
            if (!h->xctx) h->xctx.reset(xkb_context_new(XKB_CONTEXT_NO_FLAGS));
            if (h->xctx) km = xkb_keymap_new_from_buffer(h->xctx.get(), static_cast<const char*>(map), ::strnlen(static_cast<const char*>(map), size),
                                                         XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
            ::munmap(map, size);
        }
        xkb_state* st = km ? xkb_state_new(km) : nullptr;
        if (!st) {
            if (km) xkb_keymap_unref(km);
            if (!std::exchange(h->bad_keymap_logged, true)) std::fprintf(stderr, "keyboard: the compositor's keymap was not usable; keys go as positional keys\n");
            return;
        }
        h->xmap.reset(km);
        h->xstate.reset(st);
        if (!h->xctable) {   // dead keys and Compose without IBus (the locale's Compose table)
            const char* loc = std::getenv("LC_ALL");
            if (!loc || !*loc) loc = std::getenv("LC_CTYPE");
            if (!loc || !*loc) loc = std::getenv("LANG");
            h->xctable.reset(xkb_compose_table_new_from_locale(h->xctx.get(), loc && *loc ? loc : "C", XKB_COMPOSE_COMPILE_NO_FLAGS));
            if (h->xctable) h->xcompose.reset(xkb_compose_state_new(h->xctable.get(), XKB_COMPOSE_STATE_NO_FLAGS));
        }
        if (h->xcompose) xkb_compose_state_reset(h->xcompose.get());
    };
    k.enter = [](void* data, wl_keyboard*, uint32_t serial, wl_surface* surf, wl_array*) {
        auto* h = static_cast<Impl*>(data);
        Surface* s = of(surf);
        if (!s) return;
        h->kbd_focus = s->d.id;
        h->last_serial = serial;
        // Final review M2: a text held while unfocused is dropped if sharing was turned off meanwhile.
        if (h->pending_text && (!h->ev.clipboard_on || h->ev.clipboard_on())) h->offer_text(std::exchange(*h->pending_text, std::string()));
        h->pending_text.reset();
        if (h->ev.focus) h->ev.focus(s->d.id, true);
    };
    k.leave = [](void* data, wl_keyboard*, uint32_t, wl_surface*) {
        auto* h = static_cast<Impl*>(data);
        uint64_t id = h->kbd_focus;
        h->kbd_focus = 0;
        if (h->xcompose) xkb_compose_state_reset(h->xcompose.get());
        if (id && h->ev.focus) h->ev.focus(id, false);
    };
    k.key = [](void* data, wl_keyboard*, uint32_t serial, uint32_t, uint32_t key, uint32_t state) {
        auto* h = static_cast<Impl*>(data);
        h->last_serial = serial;
        if (!h->kbd_focus || !h->ev.key) return;
        const bool down = state == WL_KEYBOARD_KEY_STATE_PRESSED;
        std::string composed;
        const KeyInfo info = xkb_key_info(h->xstate.get(), h->xcompose.get(), key, down, &composed);
        if (!composed.empty() && h->ev.text) h->ev.text(h->kbd_focus, std::move(composed));
        h->ev.key(h->kbd_focus, key, down, info);
    };
    k.modifiers = [](void* data, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
        auto* h = static_cast<Impl*>(data);
        if (h->xstate) xkb_state_update_mask(h->xstate.get(), dep, lat, lock, 0, 0, group);
    };
    // macOS repeats a held key itself. shortcut: text keys do not repeat; add wl_keyboard repeat for text keys if N4 shows it matters (L-601).
    k.repeat_info = [](void*, wl_keyboard*, int32_t, int32_t) {};
    return k;
}
const wl_keyboard_listener kKeyboard = make_keyboard_listener();

// N2a: IBus results (dead keys, compose, IMEs) reach a Wayland client as zwp_text_input_v3 commits.
// Enabled only while it is on one of our surfaces and [experimental] textInput is on.
const zwp_text_input_v3_listener kTextInput = {
    [](void* data, zwp_text_input_v3* ti, wl_surface* surf) {   // enter
        auto* h = static_cast<Impl*>(data);
        Surface* s = of(surf);
        h->ti_focus = s ? s->d.id : 0;
        if (!s || !h->ev.text_input_on || !h->ev.text_input_on()) return;
        zwp_text_input_v3_enable(ti);
        zwp_text_input_v3_set_content_type(ti, ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE, ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
        const bool here = h->ptr_focus == s->d.id;
        zwp_text_input_v3_set_cursor_rectangle(ti, here ? int(h->ptr_x) : 0, here ? int(h->ptr_y) : 0, 1, 16);
        zwp_text_input_v3_commit(ti);
        h->ti_enabled = true;
    },
    [](void* data, zwp_text_input_v3* ti, wl_surface*) {   // leave
        auto* h = static_cast<Impl*>(data);
        h->ti_focus = 0;
        h->ti_batch.commit.clear();
        if (!std::exchange(h->ti_enabled, false)) return;
        zwp_text_input_v3_disable(ti);
        zwp_text_input_v3_commit(ti);
    },
    [](void*, zwp_text_input_v3*, const char*, int32_t, int32_t) {},   // preedit_string: not drawn (L-602)
    [](void* data, zwp_text_input_v3*, const char* text) { static_cast<Impl*>(data)->ti_batch.on_commit(text); },
    [](void* data, zwp_text_input_v3*, uint32_t, uint32_t) {   // delete_surrounding_text: Quince sends no surrounding text
        auto* h = static_cast<Impl*>(data);
        if (!std::exchange(h->surrounding_logged, true)) std::fprintf(stderr, "text input: delete_surrounding_text ignored (no surrounding text)\n");
    },
    [](void* data, zwp_text_input_v3*, uint32_t) {   // done
        auto* h = static_cast<Impl*>(data);
        auto t = h->ti_batch.done();
        if (t && h->ti_enabled && h->ti_focus && h->ev.text) h->ev.text(h->ti_focus, std::move(*t));
    },
};

const wl_data_offer_listener kOffer = {
    [](void* data, wl_data_offer* o, const char* mime) {
        auto* h = static_cast<Impl*>(data);
        auto it = h->offers.find(o);
        if (it != h->offers.end() && it->second.mimes.size() < 32 && std::strlen(mime) <= 128) it->second.mimes.emplace_back(mime);
    },
    [](void*, wl_data_offer*, uint32_t) {},
    [](void* data, wl_data_offer* o, uint32_t action) { if (auto* f = static_cast<Impl*>(data)->find_offer(o)) f->action = action; },
};

const wl_data_device_listener kDataDevice = {
    [](void* data, wl_data_device*, wl_data_offer* o) {
        auto* h = static_cast<Impl*>(data);
        h->offers[o].o.reset(o);
        wl_data_offer_add_listener(o, &kOffer, h);
    },
    [](void* data, wl_data_device*, uint32_t serial, wl_surface* s, wl_fixed_t x, wl_fixed_t y, wl_data_offer* o) { static_cast<Impl*>(data)->drag_enter(serial, s, x, y, o); },
    [](void* data, wl_data_device*) { static_cast<Impl*>(data)->drag = {}; },
    [](void* data, wl_data_device*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        auto& d = static_cast<Impl*>(data)->drag;
        d.x = wl_fixed_to_double(x); d.y = wl_fixed_to_double(y);
    },
    [](void* data, wl_data_device*) { static_cast<Impl*>(data)->drag_drop(); },
    [](void* data, wl_data_device*, wl_data_offer* o) { static_cast<Impl*>(data)->selection_changed(o); },
};

const wl_data_source_listener kSource = {
    [](void*, wl_data_source*, const char*) {},
    [](void* data, wl_data_source*, const char* mime, int32_t fd) {
        auto* h = static_cast<Impl*>(data);
        const std::string m = mime;
        const bool ok = m == "text/plain;charset=utf-8" || m == "UTF8_STRING" || m == "text/plain";
        // A reader that never reads must not hold the Wayland thread: write on a worker, 2 s at most.
        auto out = std::make_shared<UniqueFd>(fd);   // closed on every path, also when no worker starts
        if (!ok) return;
        if (!h->spawn_worker([out, text = h->src_text] {
                const int fd = out->v;
                ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
                size_t done = 0;
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (done < text.size()) {
                    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
                    pollfd p{fd, POLLOUT, 0};
                    if (left <= 0 || (::poll(&p, 1, int(left)) < 0 && errno != EINTR)) break;
                    if (!(p.revents & POLLOUT)) { if (p.revents) break; continue; }
                    const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
                    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                    if (n <= 0) break;
                    done += size_t(n);
                }
            })) std::fprintf(stderr, "clipboard: busy, a paste into GNOME was dropped\n");
    },
    [](void* data, wl_data_source* s) { auto* h = static_cast<Impl*>(data); if (h->src.get() == s) h->src.reset(); },
    [](void*, wl_data_source*) {},
    [](void*, wl_data_source*) {},
    [](void*, wl_data_source*, uint32_t) {},
};

const wl_seat_listener kSeat = {
    [](void* data, wl_seat* seat, uint32_t caps) {
        auto* h = static_cast<Impl*>(data);
        bool p = caps & WL_SEAT_CAPABILITY_POINTER, k = caps & WL_SEAT_CAPABILITY_KEYBOARD;
        if (p && !h->ptr) { h->ptr.reset(wl_seat_get_pointer(seat)); wl_pointer_add_listener(h->ptr.get(), &kPointer, h); }
        if (!p) h->ptr.reset();
        if (k && !h->kbd) { h->kbd.reset(wl_seat_get_keyboard(seat)); wl_keyboard_add_listener(h->kbd.get(), &kKeyboard, h); }
        if (!k) h->kbd.reset();
    },
    [](void*, wl_seat*, const char*) {},
};

template <class T> T* bind(wl_registry* reg, uint32_t name, const wl_interface* iface, uint32_t ver) {
    return static_cast<T*>(wl_registry_bind(reg, name, iface, ver));
}

const wl_registry_listener kRegistry = {
    [](void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t ver) {
        auto* h = static_cast<Impl*>(data);
        std::string i = iface;
        if (i == wl_compositor_interface.name && ver >= 4 && !h->comp)
            h->comp.reset(bind<wl_compositor>(reg, name, &wl_compositor_interface, 4));
        else if (i == wl_shm_interface.name && !h->shm)
            h->shm.reset(bind<wl_shm>(reg, name, &wl_shm_interface, 1));
        else if (i == xdg_wm_base_interface.name && !h->wm) {
            h->wm_ver = std::min(ver, 5u);
            h->wm.reset(bind<xdg_wm_base>(reg, name, &xdg_wm_base_interface, h->wm_ver));
            xdg_wm_base_add_listener(h->wm.get(), &kWm, h);
        } else if (i == wp_viewporter_interface.name && !h->vpr)
            h->vpr.reset(bind<wp_viewporter>(reg, name, &wp_viewporter_interface, 1));
        else if (i == wl_seat_interface.name && !h->seat) {
            h->seat_ver = std::min(ver, 8u);
            h->seat.reset(bind<wl_seat>(reg, name, &wl_seat_interface, h->seat_ver));
            wl_seat_add_listener(h->seat.get(), &kSeat, h);
        } else if (i == xdg_activation_v1_interface.name && !h->act)
            h->act.reset(bind<xdg_activation_v1>(reg, name, &xdg_activation_v1_interface, 1));
        else if (i == wl_data_device_manager_interface.name && ver >= 3 && !h->ddm)
            h->ddm.reset(bind<wl_data_device_manager>(reg, name, &wl_data_device_manager_interface, 3));
        // [experimental] textInput off: the manager is never bound, so the compositor and IBus see no text-input client.
        else if (i == zwp_text_input_manager_v3_interface.name && !h->tim && h->ev.text_input_on && h->ev.text_input_on())
            h->tim.reset(bind<zwp_text_input_manager_v3>(reg, name, &zwp_text_input_manager_v3_interface, 1));
        else if (i == zwp_keyboard_shortcuts_inhibit_manager_v1_interface.name && !h->inhm)
            h->inhm.reset(bind<zwp_keyboard_shortcuts_inhibit_manager_v1>(
                reg, name, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1));
        // [experimental] fractionalScale off: never bound; windows and the pointer stay as before G2.
        else if (i == wp_fractional_scale_manager_v1_interface.name && !h->fsm && h->ev.fractional_scale_on && h->ev.fractional_scale_on())
            h->fsm.reset(bind<wp_fractional_scale_manager_v1>(reg, name, &wp_fractional_scale_manager_v1_interface, 1));
    },
    [](void*, wl_registry*, uint32_t) {},
};

} // namespace

KeyInfo xkb_key_info(xkb_state* st, xkb_compose_state* cs, uint32_t evdev, bool down, std::string* composed) {
    KeyInfo k;
    if (!st) return k;   // no keymap yet: a positional key, as before N2a
    const xkb_keycode_t kc = evdev + 8;   // xkb keycodes are evdev + 8
    const auto on = [&](const char* mod) { return xkb_state_mod_name_is_active(st, mod, XKB_STATE_MODS_EFFECTIVE) > 0; };
    k.mods.shift = on(XKB_MOD_NAME_SHIFT);
    k.mods.ctrl = on(XKB_MOD_NAME_CTRL);
    k.mods.alt = on(XKB_MOD_NAME_ALT);
    k.mods.super = on(XKB_MOD_NAME_LOGO);
    k.mods.altgr = on("Mod5");   // ISO_Level3_Shift
    k.produced = xkb_state_key_get_utf32(st, kc);
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(st, kc);
    k.dead = sym >= XKB_KEY_dead_grave && sym <= XKB_KEY_dead_greek;
    const xkb_keysym_t* syms = nullptr;
    if (xkb_keymap_key_get_syms_by_level(xkb_state_get_keymap(st), kc, xkb_state_key_get_layout(st, kc), 0, &syms) > 0) k.level1_sym = syms[0];
    if (!down || !cs || k.mods.ctrl || k.mods.super || xkb_compose_state_feed(cs, sym) != XKB_COMPOSE_FEED_ACCEPTED) return k;
    switch (xkb_compose_state_get_status(cs)) {
        case XKB_COMPOSE_COMPOSING: k.dead = true; break;
        case XKB_COMPOSE_COMPOSED: {
            char buf[64];
            const int n = xkb_compose_state_get_utf8(cs, buf, sizeof buf);
            if (n > 0 && size_t(n) < sizeof buf && composed) composed->assign(buf, size_t(n));
            k.dead = true;
            xkb_compose_state_reset(cs);
            break;
        }
        case XKB_COMPOSE_CANCELLED: k.dead = true; xkb_compose_state_reset(cs); break;   // the sequence and this key are dropped
        default: break;
    }
    return k;
}

// ---- Impl ----

void Impl::flush_scroll() {
    double d[2];
    for (int i = 0; i < 2; ++i) d[i] = has120[i] ? a120[i] / 120.0 : ax[i] / 15.0;
    ax[0] = ax[1] = a120[0] = a120[1] = 0;
    has120[0] = has120[1] = false;
    if ((d[0] != 0 || d[1] != 0) && ptr_focus && ev.scroll) ev.scroll(ptr_focus, d[0], d[1]);
}

constexpr size_t kMaxWorkers = 8;

bool Impl::spawn_worker(std::function<void()> fn) {
    std::lock_guard<std::mutex> l(wk_mu);
    std::erase_if(workers, [](Worker& w) { if (!w.done->load()) return false; w.t.join(); return true; });
    if (workers.size() >= kMaxWorkers) return false;
    auto done = std::make_shared<std::atomic<bool>>(false);
    workers.push_back({std::thread([fn = std::move(fn), done] {
        sigset_t s;
        sigemptyset(&s);
        sigaddset(&s, SIGPIPE);
        ::pthread_sigmask(SIG_BLOCK, &s, nullptr);
        fn();
        done->store(true);
    }), done});
    return true;
}

// Takes the selection with the guest's text (Wayland thread, with keyboard focus).
void Impl::offer_text(std::string text) {
    if (!ddm || !ddev || !last_serial) return;
    Own<wl_data_source, wl_data_source_destroy> s(wl_data_device_manager_create_data_source(ddm.get()));
    for (const char* m : {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"}) wl_data_source_offer(s.get(), m);
    src_text = std::move(text);
    wl_data_source_add_listener(s.get(), &kSource, this);
    wl_data_device_set_selection(ddev.get(), s.get(), last_serial);
    src = std::move(s);   // the old source ends here
}

// The host selection changed (Wayland thread): read it on a worker, never here.
void Impl::selection_changed(wl_data_offer* offer) {
    const uint64_t seq = sel_seq.next();   // every change, also a cleared or non-text one, outdates the reads in flight
    std::vector<std::string> mimes;
    if (auto it = offers.find(offer); offer && it != offers.end()) mimes = it->second.mimes;
    const auto mime = wsm::runtime::pick_text_mime(mimes);
    if (offer && mime && kbd_focus && ev.host_selection && (!ev.clipboard_on || ev.clipboard_on())) {   // off: never read (W5 M4)
        int fds[2];
        if (::pipe2(fds, O_CLOEXEC) == 0) {
            UniqueFd rd(fds[0]), wr(fds[1]);
            wl_data_offer_receive(offer, mime->c_str(), wr.v);
            wr = UniqueFd();
            wl_display_flush(dpy.get());
            auto in = std::make_shared<UniqueFd>(std::move(rd));   // std::function needs a copyable lambda
            if (!spawn_worker([this, in, seq] {
                    wsm::runtime::deliver_selection(std::exchange(in->v, -1),
                        [this, seq](std::string t) { sel_seq.run_if_latest(seq, [&] { ev.host_selection(std::move(t)); }); },
                        [](const std::string& m) { std::fprintf(stderr, "%s\n", m.c_str()); });
                })) std::fprintf(stderr, "clipboard: busy, a copy from GNOME was dropped\n");
        }
    }
    offers.clear();   // destroys this offer and any other the compositor introduced
}

Impl::Offer* Impl::find_offer(wl_data_offer* o) {
    if (auto it = offers.find(o); it != offers.end()) return &it->second;
    if (drag.offer.o.get() == o) return &drag.offer;
    if (auto it = dropping.find(o); it != dropping.end()) return &it->second;
    return nullptr;
}

// A drag enters one of our windows (Wayland thread). Only text/uri-list is accepted, as a copy.
void Impl::drag_enter(uint32_t serial, wl_surface* surf, wl_fixed_t x, wl_fixed_t y, wl_data_offer* o) {
    drag = {};
    if (!o) return;
    auto node = offers.extract(o);
    if (node.empty()) return;
    drag.offer = std::move(node.mapped());
    const Surface* s = of(surf);
    drag.win = s ? s->d.id : 0;
    drag.x = wl_fixed_to_double(x); drag.y = wl_fixed_to_double(y);
    const auto& m = drag.offer.mimes;
    drag.uri = drag.win && std::find(m.begin(), m.end(), "text/uri-list") != m.end();
    if (drag.uri) {
        wl_data_offer_set_actions(o, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        wl_data_offer_accept(o, serial, "text/uri-list");
    } else {
        wl_data_offer_accept(o, serial, nullptr);
    }
}

// The drop: read the list on a worker (never here), hand the parsed paths to ev.drop, then finish the offer.
void Impl::drop_done(wl_data_offer* raw) {
    wl_data_offer_finish(raw);
    dropping.erase(raw);
}

void Impl::drag_drop() {
    Drag d = std::move(drag);
    drag = {};
    wl_data_offer* raw = d.offer.o.get();
    if (!raw || !d.uri || d.offer.action != WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY || !ev.drop) return;   // the offer dies with d
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) return;
    UniqueFd rd(fds[0]), wr(fds[1]);
    wl_data_offer_receive(raw, "text/uri-list", wr.v);
    wr = UniqueFd();
    wl_display_flush(dpy.get());
    dropping.emplace(raw, std::move(d.offer));
    auto in = std::make_shared<UniqueFd>(std::move(rd));
    const uint64_t win = d.win;
    const double x = d.x, y = d.y;
    if (!spawn_worker([this, in, raw, win, x, y] {
            wsm::runtime::deliver_selection(std::exchange(in->v, -1), [&](std::string text) {
                auto paths = wsm::runtime::parse_uri_list(text);
                if (!paths.empty()) ev.drop(win, std::move(paths), x, y);
            }, [](const std::string& m) { std::fprintf(stderr, "%s\n", m.c_str()); }, 2000, 64 * 1024);
            post([this, raw] { drop_done(raw); });
        })) {
        std::fprintf(stderr, "drop: busy, a drop was ignored\n");
        drop_done(raw);
    }
}

void Impl::post(std::function<void()> f) {
    {
        std::lock_guard<std::mutex> l(mu);
        if (lost) return;
        tasks.push_back(std::move(f));
    }
    wake();
}

bool Impl::ready(const Surface& s) {   // under mu
    if (!s.configured) return false;
    if (!s.pop) return true;
    auto it = wins.find(s.d.parent);
    return it != wins.end() && it->second->mapped;
}

// Under mu. Only when the alpha mask changed, or always (a scale change moved every surface-local px).
void Impl::send_input_region(Surface& s, bool always) {
    if ((!always && s.input_want == s.input_sent) || s.fw <= 0 || s.fh <= 0) return;
    if (s.input_want.empty()) {
        wl_surface_set_input_region(s.surf.get(), nullptr);   // all opaque: the whole surface
    } else {
        Own<wl_region, wl_region_destroy> r(wl_compositor_create_region(comp.get()));
        // Buffer px of the newest frame to surface-local logical px (the viewport's size).
        const double sx = double(lp(s.d.w_pt)) / s.fw, sy = double(lp(s.d.h_pt)) / s.fh;
        for (const Rect& q : s.input_want) {
            if (q.w <= 0 || q.h <= 0) continue;
            const int x0 = int(std::floor(q.x * sx)), y0 = int(std::floor(q.y * sy));
            wl_region_add(r.get(), x0, y0, int(std::ceil((q.x + q.w) * sx)) - x0, int(std::ceil((q.y + q.h) * sy)) - y0);
        }
        wl_surface_set_input_region(s.surf.get(), r.get());
    }
    s.input_sent = s.input_want;
}

// damage: what changed since the previous commit, taken when this commit was reserved.
void Impl::commit_locked(Surface& s, int buf_id, Rect damage) {
    const ShmRing::Buf* b = s.ring.find(buf_id);
    if (!b) return;
    std::erase_if(s.bufs, [&](const auto& kv) { return !s.ring.find(kv.first); });   // dropped on a size change
    auto& wb = s.bufs[buf_id];
    if (!wb) {   // one pool per ring buffer, never per frame
        Own<wl_shm_pool, wl_shm_pool_destroy> pool(wl_shm_create_pool(shm.get(), b->fd, int32_t(b->size)));
        wb.reset(wl_shm_pool_create_buffer(pool.get(), 0, b->w, b->h, b->w * 4, WL_SHM_FORMAT_ARGB8888));
        wl_buffer_add_listener(wb.get(), &kBuffer, &s);
    }
    wl_surface_attach(s.surf.get(), wb.get(), 0, 0);
    wl_surface_damage_buffer(s.surf.get(), damage.x, damage.y, damage.w, damage.h);
    if (!s.cb) {
        s.cb.reset(wl_surface_frame(s.surf.get()));
        wl_callback_add_listener(s.cb.get(), &kFrame, &s);
    }
    send_input_region(s, false);
    wl_surface_commit(s.surf.get());
    if (!s.mapped) {   // child popups waited for this
        s.mapped = true;
        for (auto& [id, c] : wins)
            if (c->pop && c->d.parent == s.d.id) try_flush(*c);
    }
}

void Impl::try_flush(Surface& s) {   // Wayland thread, under mu
    if (!s.spill_pending || !ready(s) || !s.q.may_commit()) return;
    uint8_t* dst = s.ring.acquire(s.fw, s.fh);
    if (!dst) return;   // retried on the next buffer release
    std::memcpy(dst, s.spill.data(), size_t(s.fw) * s.fh * 4);
    s.spill_pending = false;
    s.q.committed();
    commit_locked(s, s.ring.last(), std::exchange(s.damage, Rect{}));
}

xdg_positioner* Impl::positioner(const WinDesc& d, const Surface& parent) {
    xdg_positioner* p = xdg_wm_base_create_positioner(wm.get());
    xdg_positioner_set_size(p, lp(d.w_pt), lp(d.h_pt));
    auto at = [&](int pt, int max_pt) { return int(std::clamp<long long>(std::llround(double(pt) * scale.load()), 0, lp(max_pt) - 1)); };
    int x = at(d.x_pt, parent.d.w_pt);
    if (d.above_parent) {
        xdg_positioner_set_anchor_rect(p, x, 0, 1, 1);
        xdg_positioner_set_anchor(p, XDG_POSITIONER_ANCHOR_TOP_LEFT);
        xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_TOP_RIGHT);   // above the top edge, left edge at x
    } else {
        xdg_positioner_set_anchor_rect(p, x, at(d.y_pt, parent.d.h_pt), 1, 1);
        xdg_positioner_set_anchor(p, XDG_POSITIONER_ANCHOR_TOP_LEFT);
        xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    }
    xdg_positioner_set_constraint_adjustment(p, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X |
                                                    XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y |
                                                    XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y);
    return p;
}

// W7: the Display setting changed (Wayland thread). Every viewport, popup position and input region
// is in logical px, so each is sent again now, not only at the window's next size change or frame.
void Impl::rescale_all(float k) {
    k = std::clamp(k, 1.0f, 3.0f);
    std::lock_guard<std::mutex> l(mu);   // input_want is written by present() under mu
    if (k == scale.load()) return;
    scale.store(k);
    for (auto& [id, s] : wins) {
        wp_viewport_set_destination(s->vp.get(), lp(s->d.w_pt), lp(s->d.h_pt));
        // shortcut: an xdg_wm_base older than v3 cannot reposition a popup; it keeps its old offset until reopened.
        if (s->pop && wm_ver >= XDG_POPUP_REPOSITION_SINCE_VERSION)
            if (Surface* p = get(s->d.parent)) {
                Own<xdg_positioner, xdg_positioner_destroy> pos(positioner(s->d, *p));
                xdg_popup_reposition(s->pop.get(), pos.get(), 0);
            }
        send_input_region(*s, true);
        wl_surface_commit(s->surf.get());
    }
}

void Impl::set_inhibitor(Surface& s) {
    if (!s.top) return;
    if (inhibit && !s.inhib && inhm && seat)
        s.inhib.reset(zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(inhm.get(), s.surf.get(), seat.get()));
    else if (!inhibit)
        s.inhib.reset();
}

void Impl::do_upsert(const WinDesc& d) {
    if (Surface* s = get(d.id); s && s->pop && d.parent != s->d.parent) do_destroy(d.id);   // xdg_popup cannot change parent
    if (Surface* s = get(d.id)) {
        const WinDesc old = s->d;
        s->d = d;
        if (s->top && d.title != old.title) xdg_toplevel_set_title(s->top.get(), d.title.c_str());
        if (s->top && d.app_id != old.app_id) xdg_toplevel_set_app_id(s->top.get(), d.app_id.c_str());
        if (s->top && d.parent != old.parent) {
            Surface* p = get(d.parent);
            xdg_toplevel_set_parent(s->top.get(), p && p->top ? p->top.get() : nullptr);
        }
        if (d.w_pt != old.w_pt || d.h_pt != old.h_pt) wp_viewport_set_destination(s->vp.get(), lp(d.w_pt), lp(d.h_pt));
        bool moved = d.x_pt != old.x_pt || d.y_pt != old.y_pt || d.w_pt != old.w_pt || d.h_pt != old.h_pt || d.above_parent != old.above_parent;
        if (s->pop && moved && wm_ver >= XDG_POPUP_REPOSITION_SINCE_VERSION) {
            if (Surface* p = get(d.parent)) {
                Own<xdg_positioner, xdg_positioner_destroy> pos(positioner(d, *p));
                xdg_popup_reposition(s->pop.get(), pos.get(), 0);
            }
        }
        wl_surface_commit(s->surf.get());
        return;
    }
    Surface* parent = get(d.parent);
    // A popup whose parent is gone is dropped (its presents return false): the streamer names only
    // parents it has upserted (popup_parent), and a parent's destroy takes its popups with it.
    if (d.popup && (!parent || !parent->xs)) return;
    auto s = std::make_unique<Surface>();
    s->host = this;
    s->d = d;
    s->surf.reset(wl_compositor_create_surface(comp.get()));
    wl_surface_set_user_data(s->surf.get(), s.get());
    if (fsm) {
        s->fs.reset(wp_fractional_scale_manager_v1_get_fractional_scale(fsm.get(), s->surf.get()));
        wp_fractional_scale_v1_add_listener(s->fs.get(), &kFractional, s.get());
    }
    s->vp.reset(wp_viewporter_get_viewport(vpr.get(), s->surf.get()));
    wp_viewport_set_destination(s->vp.get(), lp(d.w_pt), lp(d.h_pt));
    s->xs.reset(xdg_wm_base_get_xdg_surface(wm.get(), s->surf.get()));
    xdg_surface_add_listener(s->xs.get(), &kXdgSurface, s.get());
    if (d.popup) {
        Own<xdg_positioner, xdg_positioner_destroy> pos(positioner(d, *parent));
        s->pop.reset(xdg_surface_get_popup(s->xs.get(), parent->xs.get(), pos.get()));
        xdg_popup_add_listener(s->pop.get(), &kPopup, s.get());
    } else {
        s->top.reset(xdg_surface_get_toplevel(s->xs.get()));
        xdg_toplevel_add_listener(s->top.get(), &kToplevel, s.get());
        xdg_toplevel_set_app_id(s->top.get(), d.app_id.c_str());
        xdg_toplevel_set_title(s->top.get(), d.title.c_str());
        if (parent && parent->top) xdg_toplevel_set_parent(s->top.get(), parent->top.get());
        set_inhibitor(*s);
    }
    wl_surface_commit(s->surf.get());   // no buffer until the first configure
    std::lock_guard<std::mutex> l(mu);
    s->gen = next_gen++;
    wins[d.id] = std::move(s);
}

static std::map<uint64_t, uint64_t> popup_parents(const std::map<uint64_t, std::unique_ptr<Surface>>& wins) {
    std::map<uint64_t, uint64_t> out;
    for (const auto& [id, s] : wins) if (s->pop) out[id] = s->d.parent;
    return out;
}

void Impl::do_destroy(uint64_t id) {   // Wayland thread
    std::vector<std::unique_ptr<Surface>> gone;   // nested popups deepest first, the window last (xdg-shell order)
    std::vector<uint64_t> order;
    {
        std::lock_guard<std::mutex> l(mu);
        order = popup_teardown(popup_parents(wins), id);
        order.push_back(id);
        for (uint64_t g : order)
            if (auto it = wins.find(g); it != wins.end()) { gone.push_back(std::move(it->second)); wins.erase(it); }
    }
    for (auto& s : gone) s.reset();
    if (std::find(order.begin(), order.end(), ptr_focus) != order.end()) ptr_focus = 0;
    // The compositor sends no keyboard leave for a destroyed surface: end the focus here (outside mu),
    // so keys held in the guest are released (bind_input), as on a leave.
    if (kbd_focus && std::find(order.begin(), order.end(), kbd_focus) != order.end()) {
        const uint64_t f = std::exchange(kbd_focus, 0);
        if (ev.focus) ev.focus(f, false);
    }
}

void Impl::drop_windows() {   // Wayland thread or after join; popups before their parents
    std::map<uint64_t, std::unique_ptr<Surface>> gone;
    {
        std::lock_guard<std::mutex> l(mu);
        gone.swap(wins);
    }
    for (uint64_t id : popup_teardown(popup_parents(gone), 0)) gone.erase(id);
    gone.clear();
    tokens.clear();
}

void Impl::run() {
    ::pthread_setname_np(::pthread_self(), "wsmac-wayland");
    wl_display* d = dpy.get();
    const int dfd = wl_display_get_fd(d);
    while (!stop) {
        std::vector<std::function<void()>> todo;
        {
            std::lock_guard<std::mutex> l(mu);
            todo.swap(tasks);
        }
        for (auto& t : todo) t();
        if (wl_display_dispatch_pending(d) < 0) break;
        bool want_out = false;
        if (wl_display_flush(d) < 0) {
            if (errno != EAGAIN) break;
            want_out = true;
        }
        if (wl_display_prepare_read(d) != 0) continue;   // events already queued
        pollfd p[2] = {{dfd, short(POLLIN | (want_out ? POLLOUT : 0)), 0}, {efd.v, POLLIN, 0}};
        if (::poll(p, 2, -1) < 0) {
            wl_display_cancel_read(d);
            if (errno == EINTR) continue;
            break;
        }
        if (p[0].revents & POLLIN) {
            if (wl_display_read_events(d) < 0) break;
        } else {
            wl_display_cancel_read(d);
            if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
        }
        if (p[1].revents & POLLIN) {
            uint64_t v;
            if (::read(efd.v, &v, sizeof v) < 0) {}
        }
    }
    if (stop) return;
    // wl_display error or hang-up: forget every window; the owner may connect() again.
    {
        std::lock_guard<std::mutex> l(mu);
        lost = true;
        tasks.clear();
    }
    drop_windows();
    ptr_focus = kbd_focus = 0;
    if (ev.display_lost) ev.display_lost();
}

Impl::~Impl() {
    if (th.joinable()) {
        stop = true;
        wake();
        th.join();
    }
    for (auto& w : workers) w.t.join();   // each ends within 2 s
    drop_windows();   // the rest goes in member order, the display last
}


std::vector<Rect> input_rects(const uint8_t* px, int w, int h, int stride) {
    for (int cell = 8;; cell *= 2) {
        std::vector<Rect> out;
        std::vector<std::pair<int, int>> prev;   // the previous cell row's runs, x0..x1
        size_t prev_first = 0;                   // its rects in out
        bool all = true;
        for (int y0 = 0; y0 < h; y0 += cell) {
            const int y1 = std::min(h, y0 + cell), cy = (y0 + y1 - 1) / 2;
            std::vector<std::pair<int, int>> runs;
            for (int x0 = 0; x0 < w; x0 += cell) {
                const int x1 = std::min(w, x0 + cell), cx = (x0 + x1 - 1) / 2;
                const bool on = px[size_t(cy) * size_t(stride) + size_t(cx) * 4 + 3] >= 16;
                all = all && on;
                if (!on) continue;
                if (!runs.empty() && runs.back().second == x0) runs.back().second = x1;
                else runs.push_back({x0, x1});
            }
            if (!runs.empty() && runs == prev) {
                for (size_t i = 0; i < runs.size(); ++i) out[prev_first + i].h = y1 - out[prev_first + i].y;
            } else {
                prev_first = out.size();
                for (const auto& [a, b] : runs) out.push_back({a, y0, b - a, y1 - y0});
            }
            prev = std::move(runs);
        }
        if (all) return {};
        if (out.empty()) return {Rect{}};
        if (out.size() <= kMaxInputRects) return out;   // one cell over the whole frame gives at most one
    }
}

std::vector<uint64_t> popup_teardown(const std::map<uint64_t, uint64_t>& parent_of, uint64_t root) {
    std::vector<uint64_t> out;
    std::set<uint64_t> seen;   // a parent loop cannot recurse forever
    std::function<void(uint64_t)> below = [&](uint64_t p) {
        for (const auto& [id, parent] : parent_of)
            if (parent == p && seen.insert(id).second) { below(id); out.push_back(id); }
    };
    if (root) below(root);
    else
        for (const auto& [id, parent] : parent_of)
            if (!parent_of.count(parent) && seen.insert(id).second) { below(id); out.push_back(id); }
    return out;
}
// ---- WaylandHost ----

WaylandHost::WaylandHost(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
WaylandHost::~WaylandHost() = default;

std::unique_ptr<WaylandHost> WaylandHost::connect(const std::string& display, HostEvents ev) {
    if (display.empty()) return nullptr;
    auto im = std::make_unique<Impl>();
    im->ev = std::move(ev);
    im->dpy.reset(wl_display_connect(display.c_str()));
    if (!im->dpy) return nullptr;
    im->reg.reset(wl_display_get_registry(im->dpy.get()));
    wl_registry_add_listener(im->reg.get(), &kRegistry, im.get());
    if (wl_display_roundtrip(im->dpy.get()) < 0 || !im->comp || !im->shm || !im->wm || !im->vpr) return nullptr;
    if (im->ddm && im->seat) {   // no data device: the clipboard stays off, the windows still work
        im->ddev.reset(wl_data_device_manager_get_data_device(im->ddm.get(), im->seat.get()));
        wl_data_device_add_listener(im->ddev.get(), &kDataDevice, im.get());
    }
    if (im->tim && im->seat) {   // N2a: only with textInput on (tim unbound otherwise); without it dead keys go through xkb compose only
        im->ti.reset(zwp_text_input_manager_v3_get_text_input(im->tim.get(), im->seat.get()));
        zwp_text_input_v3_add_listener(im->ti.get(), &kTextInput, im.get());
    }
    im->efd = UniqueFd(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (im->efd.v < 0) return nullptr;
    // The theme's "default" pointer (L-335: not macOS's cursor shape).
    const char* size_env = std::getenv("XCURSOR_SIZE");
    int size = size_env ? std::atoi(size_env) : 0;
    im->cbase = size > 0 && size <= 256 ? size : 24;
    im->load_cursor(1.0);
    Impl* raw = im.get();
    im->th = std::thread([raw] { raw->run(); });
    return std::unique_ptr<WaylandHost>(new WaylandHost(std::move(im)));
}

int cursor_buffer_px(int logical, double host_scale) {
    return int(std::clamp<long>(std::lround(logical * host_scale), 16, 256));
}

// The theme's "default" pointer (L-335: not macOS's cursor shape). With fsm it is loaded at the
// host scale and shown at its logical size through a viewport, so it is sharp at 125-200 % (G2).
// false: no theme or pointer at that size; the one shown stays.
bool WaylandHost::Impl::load_cursor(double k) {
    const bool scaled = fsm && vpr;
    if (!scaled) k = 1.0;
    Own<wl_cursor_theme, wl_cursor_theme_destroy> t(
        wl_cursor_theme_load(std::getenv("XCURSOR_THEME"), scaled ? cursor_buffer_px(cbase, k) : cbase, shm.get()));
    wl_cursor* c = t ? wl_cursor_theme_get_cursor(t.get(), "default") : nullptr;
    if (t && !c) c = wl_cursor_theme_get_cursor(t.get(), "left_ptr");
    if (!c || c->image_count == 0) return false;
    wl_cursor_image* img = c->images[0];
    if (!csurf) csurf.reset(wl_compositor_create_surface(comp.get()));
    if (scaled) {
        if (!cvp) cvp.reset(wp_viewporter_get_viewport(vpr.get(), csurf.get()));
        wp_viewport_set_destination(cvp.get(), std::max(1, int(std::lround(img->width / k))), std::max(1, int(std::lround(img->height / k))));
    }
    wl_surface_attach(csurf.get(), wl_cursor_image_get_buffer(img), 0, 0);
    wl_surface_damage_buffer(csurf.get(), 0, 0, int32_t(img->width), int32_t(img->height));
    wl_surface_commit(csurf.get());
    chx = int(std::lround(img->hotspot_x / k));   // surface-local, logical px
    chy = int(std::lround(img->hotspot_y / k));
    ctheme = std::move(t);   // after the new buffer is committed: the old theme's buffers go now
    cscale = k;
    return true;
}

void WaylandHost::upsert(const WinDesc& d) {
    impl_->post([h = impl_.get(), d] { h->do_upsert(d); });
}

void WaylandHost::destroy(uint64_t id) {
    impl_->post([h = impl_.get(), id] { h->do_destroy(id); });
}

bool WaylandHost::present(uint64_t id, int w, int h, int stride, const uint8_t* bgra, Rect dirty) {
    if (!bgra || w <= 0 || h <= 0 || w > kMaxPx || h > kMaxPx || stride < w * 4) return false;
    Impl& m = *impl_;
    std::lock_guard<std::mutex> l(m.mu);
    if (m.lost) return false;
    Surface* s = m.get(id);
    if (!s) return false;
    if (w != s->fw || h != s->fh) {
        s->fw = w;
        s->fh = h;
        s->damage = {0, 0, w, h};
    } else {
        s->damage = unite(s->damage, clamp(dirty, w, h));
    }
    if (!s->pop) s->input_want = input_rects(bgra, w, h, stride);   // popups keep the full region
    bool now = m.ready(*s) && s->q.offer();
    uint8_t* dst = now ? s->ring.acquire(w, h) : nullptr;
    if (!dst) {
        // shortcut: a frame dropped while no buffer is free (both still held) is not counted as skipped; rare.
        s->spill.resize(size_t(w) * h * 4);
        copy_rows(s->spill.data(), bgra, w, h, stride);
        s->spill_pending = true;
        return false;
    }
    // shortcut: full-frame copy under mu (a destroy may unmap the ring meanwhile); a refcounted
    // buffer and per-buffer damage age if P5 measures the cost.
    copy_rows(dst, bgra, w, h, stride);
    s->spill_pending = false;
    s->q.committed();
    // The damage belongs to this commit: a frame offered before the task runs starts from empty.
    m.tasks.push_back([hm = &m, id, gen = s->gen, buf = s->ring.last(), dmg = std::exchange(s->damage, Rect{})] {
        std::lock_guard<std::mutex> l2(hm->mu);
        if (Surface* t = hm->get(id); t && t->gen == gen) hm->commit_locked(*t, buf, dmg);
    });
    m.wake();
    return true;
}

float WaylandHost::ui_scale() const { return impl_->scale.load(); }

void WaylandHost::set_ui_scale(float k) {
    impl_->post([h = impl_.get(), k] { h->rescale_all(k); });
}

void WaylandHost::set_state(uint64_t id, WinState st) {
    impl_->post([h = impl_.get(), id, st] {
        Surface* s = h->get(id);
        if (!s || !s->top) return;
        xdg_toplevel* t = s->top.get();
        switch (st) {
        case WinState::Minimized: xdg_toplevel_set_minimized(t); break;
        case WinState::Maximized: xdg_toplevel_set_maximized(t); break;
        case WinState::Fullscreen: xdg_toplevel_set_fullscreen(t, nullptr); break;
        case WinState::Normal:
            xdg_toplevel_unset_fullscreen(t);
            xdg_toplevel_unset_maximized(t);
            break;
        }
    });
}

void WaylandHost::move_by_user(uint64_t id) {
    impl_->post([h = impl_.get(), id] {
        Surface* s = h->get(id);
        if (s && s->top && h->seat && h->press_serial) xdg_toplevel_move(s->top.get(), h->seat.get(), h->press_serial);
    });
}

void WaylandHost::activate(uint64_t id, const std::string& token) {
    impl_->post([h = impl_.get(), id, token] {
        Surface* s = h->get(id);
        if (!s || !h->act) return;
        if (!token.empty()) { xdg_activation_v1_activate(h->act.get(), token.c_str(), s->surf.get()); return; }
        TokenReq& r = h->tokens.emplace_back(TokenReq{h, id, {}});
        r.tok.reset(xdg_activation_v1_get_activation_token(h->act.get()));
        if (h->seat && h->last_serial) xdg_activation_token_v1_set_serial(r.tok.get(), h->last_serial, h->seat.get());
        if (Surface* f = h->get(h->kbd_focus)) xdg_activation_token_v1_set_surface(r.tok.get(), f->surf.get());
        xdg_activation_token_v1_add_listener(r.tok.get(), &kToken, &r);
        xdg_activation_token_v1_commit(r.tok.get());
    });
}

void WaylandHost::set_clipboard_text(const std::string& utf8) {
    if (utf8.empty() || utf8.size() > wsm::runtime::kClipboardMax) return;
    impl_->post([h = impl_.get(), utf8] {
        if (!h->ddev) return;
        if (h->kbd_focus) h->offer_text(utf8);   // GNOME only takes a selection from the focused client
        else h->pending_text = utf8;
    });
}

void WaylandHost::inhibit_shortcuts(bool on) {
    impl_->post([h = impl_.get(), on] {
        h->inhibit = on;
        for (auto& [id, s] : h->wins) h->set_inhibitor(*s);
    });
}

WindowSink::Stats WaylandHost::stats(uint64_t id) const {
    std::lock_guard<std::mutex> l(impl_->mu);
    auto it = impl_->wins.find(id);
    if (it == impl_->wins.end()) return Stats{};
    Stats st = it->second->q.stats();
    st.host_scale = it->second->host_scale;
    return st;
}

// ---- LazyDesktop (W7) ----

LazyDesktop::LazyDesktop(Connect connect, HostEvents ev, std::function<void()> on_connected)
    : connect_(std::move(connect)), ev_(std::move(ev)), on_connected_(std::move(on_connected)) {}

bool LazyDesktop::connected() const {
    std::shared_lock<std::shared_mutex> l(mu_);
    return host_ && !lost_->load();
}

void LazyDesktop::drop_host() {   // caller holds connect_mu_
    std::unique_ptr<WindowSink> old;
    {
        std::unique_lock<std::shared_mutex> l(mu_);   // waits for the sink calls in flight; none can start on it after
        old = std::move(host_);
    }
    old.reset();   // here, outside mu_: ~WaylandHost joins its threads, whose callbacks may call the streamer
}

void LazyDesktop::disconnect() {
    std::lock_guard<std::mutex> one(connect_mu_);
    drop_host();
}

WindowSink* LazyDesktop::connect() {
    std::lock_guard<std::mutex> one(connect_mu_);
    if (connected()) return this;
    drop_host();   // a lost host goes first (its Wayland thread has ended)
    // A new flag per host: a late display_lost from an old host cannot mark a new one lost.
    auto lost = std::make_shared<std::atomic<bool>>(false);
    HostEvents ev = ev_;
    ev.display_lost = [lost, owner = ev_.display_lost] {   // Wayland thread: only flags it
        lost->store(true);
        if (owner) owner();
    };
    auto host = connect_ ? connect_(std::move(ev)) : nullptr;
    if (!host) return nullptr;
    host->set_ui_scale(scale_.load());
    {
        std::unique_lock<std::shared_mutex> l(mu_);
        host_ = std::move(host);
        lost_ = lost;
    }
    if (on_connected_) on_connected_();
    return this;
}

} // namespace wsm::desktop
