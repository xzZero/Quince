// P6 input mapping (TD-26): wheel notches with fractions kept (N1) and evdev key codes to
// QEMU key codes (N3). KB-1: the [keyboard] presets, per-key overrides and translateShortcuts,
// and the setup and Recovery typing path that keeps its own fixed mapping (L-18, L-19).
// P3 W3: Wayland input (evdev codes, axis_value120 notches) replaces the Win32 virtual keys.
#include "wsm/input_map.hpp"
#include "wsm/qmp_unix.hpp"

#include <linux/input-event-codes.h>

#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

static int wheel() {
    float rx = 0, ry = 0;
    auto s = wheel_steps(rx, ry, 0.4f, 0.4f);  CHECK(s.x == 0 && s.y == 0);
    s = wheel_steps(rx, ry, 0.7f, -1.5f);      CHECK(s.x == 1 && s.y == -1);
    CHECK(std::abs(rx - 0.1f) < 1e-4 && std::abs(ry + 0.1f) < 1e-4);
    s = wheel_steps(rx, ry, -3.6f, 2.6f);      CHECK(s.x == -3 && s.y == 2);   // several notches, both signs
    CHECK(std::abs(rx + 0.5f) < 1e-4 && std::abs(ry - 0.5f) < 1e-4);
    // W3: axis_value120 events of 60 and 60 (a high-resolution wheel; the host sends value120 / 120
    // per frame) add up to one notch.
    rx = ry = 0;
    s = wheel_steps(rx, ry, 0, 60 / 120.0f);   CHECK(s.y == 0);
    s = wheel_steps(rx, ry, 0, 60 / 120.0f);   CHECK(s.y == 1 && std::abs(ry) < 1e-4);
    return 0;
}

// The QEMU wheel button per notch sign; positive n = wheel away from the user (up). macOS's
// natural scrolling reverses the usb-tablet's vertical wheel, so the default sends the opposite
// button; natural keeps it. Horizontal never changes (L-601).
static int scroll_direction() {
    auto b = [](bool vertical, int n, bool natural) { return std::string(wheel_button(vertical, n, natural)); };
    CHECK(b(true, 1, false) == "wheel-down" && b(true, -3, false) == "wheel-up");
    CHECK(b(true, 1, true) == "wheel-up" && b(true, -3, true) == "wheel-down");
    for (bool natural : {false, true})
        CHECK(b(false, 2, natural) == "wheel-right" && b(false, -1, natural) == "wheel-left");
    // N1b: the usb-tablet has no AC Pan, so a horizontal step goes as Shift + the vertical button;
    // right scrolls the way down does in each mode.
    for (bool natural : {false, true}) {
        const WheelPress r = horizontal_wheel(1, natural), l = horizontal_wheel(-1, natural);
        CHECK(r.shift && l.shift);
        CHECK(std::string(r.button) == wheel_button(true, -1, natural) && std::string(l.button) == wheel_button(true, 1, natural));
    }
    CHECK(std::string(horizontal_wheel(1, false).button) == "wheel-up" && std::string(horizontal_wheel(-1, true).button) == "wheel-up");
    return 0;
}

static int keys() {
    // The table gives physical keys: the Mac-side swap happens only in KeyMapper.
    CHECK(evdev_to_qcode(KEY_ENTER) == "ret");
    CHECK(evdev_to_qcode(KEY_LEFTCTRL) == "ctrl" && evdev_to_qcode(KEY_RIGHTCTRL) == "ctrl_r");
    CHECK(evdev_to_qcode(KEY_LEFTMETA) == "meta_l" && evdev_to_qcode(KEY_RIGHTMETA) == "meta_r");
    CHECK(evdev_to_qcode(KEY_LEFTALT) == "alt" && evdev_to_qcode(KEY_RIGHTALT) == "alt_r");
    CHECK(evdev_to_qcode(KEY_LEFTSHIFT) == "shift" && evdev_to_qcode(KEY_RIGHTSHIFT) == "shift_r");
    CHECK(evdev_to_qcode(KEY_A) == "a" && evdev_to_qcode(KEY_Z) == "z" && evdev_to_qcode(KEY_7) == "7" &&
          evdev_to_qcode(KEY_0) == "0" && evdev_to_qcode(KEY_F12) == "f12" && evdev_to_qcode(KEY_F1) == "f1");
    CHECK(evdev_to_qcode(KEY_GRAVE) == "grave_accent" && evdev_to_qcode(KEY_KP5) == "kp_5" && evdev_to_qcode(KEY_KP0) == "kp_0");
    CHECK(evdev_to_qcode(KEY_SPACE) == "spc" && evdev_to_qcode(KEY_TAB) == "tab" && evdev_to_qcode(KEY_BACKSPACE) == "backspace");
    CHECK(evdev_to_qcode(KEY_ESC) == "esc" && evdev_to_qcode(KEY_DELETE) == "delete" && evdev_to_qcode(KEY_INSERT) == "insert");
    CHECK(evdev_to_qcode(KEY_HOME) == "home" && evdev_to_qcode(KEY_END) == "end");
    CHECK(evdev_to_qcode(KEY_PAGEUP) == "pgup" && evdev_to_qcode(KEY_PAGEDOWN) == "pgdn");
    CHECK(evdev_to_qcode(KEY_LEFT) == "left" && evdev_to_qcode(KEY_RIGHT) == "right" &&
          evdev_to_qcode(KEY_UP) == "up" && evdev_to_qcode(KEY_DOWN) == "down");
    CHECK(evdev_to_qcode(KEY_CAPSLOCK) == "caps_lock");
    CHECK(evdev_to_qcode(KEY_SEMICOLON) == "semicolon" && evdev_to_qcode(KEY_EQUAL) == "equal" &&
          evdev_to_qcode(KEY_COMMA) == "comma" && evdev_to_qcode(KEY_MINUS) == "minus" && evdev_to_qcode(KEY_DOT) == "dot" &&
          evdev_to_qcode(KEY_SLASH) == "slash" && evdev_to_qcode(KEY_LEFTBRACE) == "bracket_left" &&
          evdev_to_qcode(KEY_BACKSLASH) == "backslash" && evdev_to_qcode(KEY_RIGHTBRACE) == "bracket_right" &&
          evdev_to_qcode(KEY_APOSTROPHE) == "apostrophe");
    CHECK(evdev_to_qcode(KEY_102ND) == "less");
    CHECK(evdev_to_qcode(KEY_KPASTERISK) == "kp_multiply" && evdev_to_qcode(KEY_KPPLUS) == "kp_add" &&
          evdev_to_qcode(KEY_KPMINUS) == "kp_subtract" && evdev_to_qcode(KEY_KPDOT) == "kp_decimal" &&
          evdev_to_qcode(KEY_KPSLASH) == "kp_divide");
    // N3: F13-F24, media, menu and lock keys.
    CHECK(evdev_to_qcode(KEY_F13) == "f13" && evdev_to_qcode(KEY_F18) == "f18" && evdev_to_qcode(KEY_F24) == "f24");
    CHECK(evdev_to_qcode(KEY_MUTE) == "audiomute");
    CHECK(evdev_to_qcode(KEY_VOLUMEDOWN) == "volumedown");
    CHECK(evdev_to_qcode(KEY_VOLUMEUP) == "volumeup");
    CHECK(evdev_to_qcode(KEY_PLAYPAUSE) == "audioplay");
    CHECK(evdev_to_qcode(KEY_NEXTSONG) == "audionext");
    CHECK(evdev_to_qcode(KEY_PREVIOUSSONG) == "audioprev");
    CHECK(evdev_to_qcode(KEY_COMPOSE) == "menu");
    CHECK(evdev_to_qcode(KEY_SYSRQ) == "print");
    CHECK(evdev_to_qcode(KEY_SCROLLLOCK) == "scroll_lock");
    CHECK(evdev_to_qcode(KEY_PAUSE) == "pause");
    CHECK(evdev_to_qcode(KEY_NUMLOCK) == "num_lock");
    CHECK(evdev_to_qcode(KEY_BACK).empty() && evdev_to_qcode(0).empty() && evdev_to_qcode(0xFFFF).empty());   // unmapped
    // The keys with a setting.
    CHECK(keyboard_key_of_evdev(KEY_LEFTCTRL) == 0 && keyboard_key_of_evdev(KEY_RIGHTCTRL) == 1);
    CHECK(keyboard_key_of_evdev(KEY_LEFTMETA) == 2 && keyboard_key_of_evdev(KEY_RIGHTMETA) == 3);
    CHECK(keyboard_key_of_evdev(KEY_LEFTALT) == 4 && keyboard_key_of_evdev(KEY_RIGHTALT) == 5 && keyboard_key_of_evdev(KEY_CAPSLOCK) == 6);
    CHECK(keyboard_key_of_evdev(KEY_A) == -1 && keyboard_key_of_evdev(KEY_LEFTSHIFT) == -1);
    return 0;
}

// The QEMU events as "+q" (down) and "-q" (up), for compact table checks.
static std::string events(const std::vector<QKey>& ev) {
    std::string out;
    for (const auto& e : ev) out += (out.empty() ? "" : " ") + std::string(e.down ? "+" : "-") + e.qcode;
    return out;
}

static int presets() {
    // pc-style (the default): Ctrl sends Command, Super sends Control, Alt sends Option.
    const KeyboardMap pc;
    for (uint32_t code = 0; code < 0x300; ++code)
        if (keyboard_key_of_evdev(code) < 0) CHECK(map_evdev_to_qcode(pc, code) == evdev_to_qcode(code));
    CHECK(map_evdev_to_qcode(pc, KEY_LEFTCTRL) == "meta_l" && map_evdev_to_qcode(pc, KEY_RIGHTCTRL) == "meta_r");
    CHECK(map_evdev_to_qcode(pc, KEY_LEFTMETA) == "ctrl" && map_evdev_to_qcode(pc, KEY_RIGHTMETA) == "ctrl_r");
    CHECK(map_evdev_to_qcode(pc, KEY_LEFTALT) == "alt" && map_evdev_to_qcode(pc, KEY_RIGHTALT) == "alt_r");
    CHECK(map_evdev_to_qcode(pc, KEY_CAPSLOCK) == "caps_lock");
    // mac-style: Ctrl is Control, Super is Command, Alt is Option.
    KeyboardMap mac;
    mac.mac_style = true;
    CHECK(map_evdev_to_qcode(mac, KEY_LEFTCTRL) == "ctrl" && map_evdev_to_qcode(mac, KEY_RIGHTCTRL) == "ctrl_r");
    CHECK(map_evdev_to_qcode(mac, KEY_LEFTMETA) == "meta_l" && map_evdev_to_qcode(mac, KEY_RIGHTMETA) == "meta_r");
    CHECK(map_evdev_to_qcode(mac, KEY_LEFTALT) == "alt" && map_evdev_to_qcode(mac, KEY_RIGHTALT) == "alt_r");
    CHECK(map_evdev_to_qcode(mac, KEY_CAPSLOCK) == "caps_lock");
    CHECK(map_evdev_to_qcode(mac, KEY_C) == "c" && map_evdev_to_qcode(mac, KEY_ENTER) == "ret" && map_evdev_to_qcode(mac, KEY_LEFTSHIFT) == "shift");
    // No translation in a preset: Ctrl+C is Control+C on mac-style.
    const auto none_held = [](uint32_t) { return false; };
    const auto ctrl_held = [](uint32_t code) { return code == KEY_LEFTCTRL; };
    KeyMapper km;
    km.map = mac;
    CHECK(events(km.key(KEY_C, true, ctrl_held)) == "+c");
    CHECK(events(km.key(KEY_LEFTCTRL, true, none_held)) == "+ctrl");
    CHECK(events(km.key(KEY_LEFTMETA, true, none_held)) == "+meta_l");
    km.map = pc;
    CHECK(events(km.key(KEY_LEFTCTRL, true, none_held)) == "+meta_l");
    CHECK(events(km.key(KEY_LEFTMETA, true, none_held)) == "+ctrl");
    CHECK(events(km.key(KEY_LEFTCTRL, false, none_held)) == "-meta_l");
    CHECK(events(km.key(KEY_BACK, true, none_held)).empty());
    km.map.keys[5] = MacKey::None;
    CHECK(events(km.key(KEY_RIGHTALT, true, none_held)).empty());   // a key set to none sends nothing
    return 0;
}

static int overrides() {
    // The key-name, keyboard_target and keyboard_has_command checks moved to wsmac_keyboard_map_tests (K1).

    // Each key's override wins over the preset, on its own side.
    KeyboardMap m;
    m.keys[0] = MacKey::Control;    // left Ctrl
    m.keys[3] = MacKey::Command;    // right Super
    m.keys[5] = MacKey::None;       // right Alt sends nothing
    m.keys[6] = MacKey::Escape;     // Caps Lock is Escape
    CHECK(map_evdev_to_qcode(m, KEY_LEFTCTRL) == "ctrl");
    CHECK(map_evdev_to_qcode(m, KEY_RIGHTCTRL) == "meta_r");   // preset
    CHECK(map_evdev_to_qcode(m, KEY_LEFTMETA) == "ctrl" && map_evdev_to_qcode(m, KEY_RIGHTMETA) == "meta_r");
    CHECK(map_evdev_to_qcode(m, KEY_LEFTALT) == "alt" && map_evdev_to_qcode(m, KEY_RIGHTALT).empty());
    CHECK(map_evdev_to_qcode(m, KEY_CAPSLOCK) == "esc");
    m.keys[6] = MacKey::Option;
    CHECK(map_evdev_to_qcode(m, KEY_CAPSLOCK) == "alt");       // the left-hand key of the target
    m.keys[1] = MacKey::CapsLock;
    CHECK(map_evdev_to_qcode(m, KEY_RIGHTCTRL) == "caps_lock");
    KeyboardMap mac;
    mac.mac_style = true;
    mac.keys[4] = MacKey::Command;  // Alt as Command, Super as Option: the Mac key order
    mac.keys[2] = MacKey::Option;
    CHECK(map_evdev_to_qcode(mac, KEY_LEFTALT) == "meta_l" && map_evdev_to_qcode(mac, KEY_LEFTMETA) == "alt");
    return 0;
}

static int translate() {
    // translateShortcuts on mac-style: Ctrl plus C V X Z A S F W T N Q sends Command instead.
    KeyMapper km;
    km.map.mac_style = true;
    km.map.translate_shortcuts = true;
    bool lctrl = true, rctrl = false, ralt = false, lsuper = false;
    const auto held = [&](uint32_t code) {
        return (code == KEY_LEFTCTRL && lctrl) || (code == KEY_RIGHTCTRL && rctrl) || (code == KEY_RIGHTALT && ralt) ||
               (code == KEY_LEFTMETA && lsuper);
    };
    const struct { uint32_t code; char q; } shortcuts[] = {{KEY_C, 'c'}, {KEY_V, 'v'}, {KEY_X, 'x'}, {KEY_Z, 'z'}, {KEY_A, 'a'}, {KEY_S, 's'},
                                                            {KEY_F, 'f'}, {KEY_W, 'w'}, {KEY_T, 't'}, {KEY_N, 'n'}, {KEY_Q, 'q'}};
    for (const auto& s : shortcuts) {
        const std::string q(1, s.q);
        CHECK(events(km.key(s.code, true, held)) == "-ctrl +meta_l +" + q);
        CHECK(events(km.key(s.code, false, held)) == "-" + q + " -meta_l +ctrl");   // Ctrl still held: Control again
    }
    CHECK(events(km.key(KEY_B, true, held)) == "+b");          // not a shortcut key: Control+B
    CHECK(events(km.key(KEY_B, false, held)) == "-b");
    CHECK(events(km.key(KEY_LEFT, true, held)) == "+left");    // Ctrl+arrow stays Control (Spaces)
    lctrl = false;
    CHECK(events(km.key(KEY_C, true, held)) == "+c");          // no Ctrl: a plain C, and a plain release
    CHECK(events(km.key(KEY_C, false, held)) == "-c");
    lctrl = true;
    CHECK(events(km.key(KEY_X, true, held)) == "-ctrl +meta_l +x");
    lctrl = false;                                             // Ctrl let go first: Command goes up with the X
    CHECK(events(km.key(KEY_LEFTCTRL, false, held)) == "-ctrl");
    CHECK(events(km.key(KEY_X, false, held)) == "-x -meta_l");
    rctrl = true;
    CHECK(events(km.key(KEY_V, true, held)) == "-ctrl_r +meta_l +v");
    CHECK(events(km.key(KEY_V, false, held)) == "-v -meta_l +ctrl_r");
    rctrl = false;
    ralt = true;   // AltGr (Right Alt, with a Ctrl on some layouts): AltGr+Q (@ on German) is no shortcut
    lctrl = true;
    CHECK(events(km.key(KEY_Q, true, held)) == "+q");
    CHECK(events(km.key(KEY_Q, false, held)) == "-q");
    ralt = false;
    CHECK(events(km.key(KEY_C, true, held)) == "-ctrl +meta_l +c");
    lsuper = true;   // the real Command key went down meanwhile: Command stays down after the shortcut
    CHECK(events(km.key(KEY_C, false, held)) == "-c +ctrl");
    lsuper = false;
    CHECK(events(km.key(KEY_A, true, held)) == "-ctrl +meta_l +a");
    km.reset();    // focus lost: the runtime let every key go; nothing is left translated
    CHECK(events(km.key(KEY_A, false, held)) == "-a");
    // Off: no translation.
    km.map.translate_shortcuts = false;
    CHECK(events(km.key(KEY_C, true, held)) == "+c");
    CHECK(events(km.key(KEY_C, false, held)) == "-c");
    // On, but Ctrl already sends Command (pc-style) or was overridden to Option: nothing to translate.
    KeyMapper w;
    w.map.translate_shortcuts = true;
    CHECK(events(w.key(KEY_C, true, held)) == "+c");
    km.map.translate_shortcuts = true;
    km.map.keys[0] = MacKey::Option;
    CHECK(events(km.key(KEY_C, true, held)) == "+c");
    // An override that makes left Ctrl Control on pc-style: translated too.
    w.map.keys[0] = MacKey::Control;
    CHECK(events(w.key(KEY_S, true, held)) == "-ctrl +meta_l +s");
    return 0;
}

// L-18, L-19: setup and Recovery type with their own fixed mapping (ascii_to_qmp_key and literal
// Command+R / Command+Shift+T in the provisioner). [keyboard] never reaches that path.
static int setup_path_fixed() {
    struct Pin { char c; bool shift; const char* q; };
    for (const Pin& p : {Pin{'a', false, "a"}, Pin{'Z', true, "z"}, Pin{'7', false, "7"}, Pin{'\n', false, "ret"},
                         Pin{'\t', false, "tab"}, Pin{' ', false, "spc"}, Pin{'|', true, "backslash"}, Pin{':', true, "semicolon"},
                         Pin{'@', true, "2"}, Pin{'-', false, "minus"}, Pin{'"', true, "apostrophe"}}) {
        wsm::core::QmpKeySpec spec{};
        CHECK(wsm::core::ascii_to_qmp_key(p.c, spec) && spec.shift == p.shift && std::string(spec.qcode) == p.q);
    }
    // No character types a Control, Command or Option key, whatever the [keyboard] settings are.
    for (int c = 0; c < 128; ++c) {
        wsm::core::QmpKeySpec spec{};
        if (!wsm::core::ascii_to_qmp_key(static_cast<char>(c), spec)) continue;
        const std::string q = spec.qcode;
        CHECK(q.find("ctrl") == std::string::npos && q.find("meta") == std::string::npos && q.find("alt") == std::string::npos);
    }
    const auto read = [](const char* rel) {
        std::ifstream in(std::string(WSM_SOURCE_DIR) + "/" + rel, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const std::string prov = read("src/wsm-runtime/src/provisioner.cpp"), qmp = read("src/wsm-core/src/qmp_unix.cpp");
    CHECK(!prov.empty() && !qmp.empty());
    for (const std::string* src : {&prov, &qmp})
        for (const char* banned : {"input_map", "KeyboardMap", "KeyMapper", "map_evdev_to_qcode", "evdev_to_qcode", "keyboard."})
            CHECK(src->find(banned) == std::string::npos);
    CHECK(prov.find("key_events(true, {\"meta_l\", \"r\"})") != std::string::npos);        // Recovery: Command+R (L-19)
    CHECK(prov.find("send_key_combo({\"shift\", \"meta_l\", \"t\"}, 100)") != std::string::npos);   // Recovery Terminal
    return 0;
}

int main() {
    if (wheel()) return 1;
    if (scroll_direction()) return 1;
    if (keys()) return 1;
    if (presets()) return 1;
    if (overrides()) return 1;
    if (translate()) return 1;
    if (setup_path_fixed()) return 1;
    std::cout << "wsmac_input_map_tests passed\n";
    return 0;
}
