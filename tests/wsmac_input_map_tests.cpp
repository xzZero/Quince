// P6 input mapping (TD-26): wheel notches with fractions kept (N1) and Windows virtual keys to
// QEMU key codes (N3). KB-1: the [keyboard] presets, per-key overrides and translateShortcuts,
// and the setup and Recovery typing path that keeps its own fixed mapping (L-18, L-19).
#include "wsm/input_map.hpp"
#include "wsm/qmp_unix.hpp"

#include <windows.h>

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
    return 0;
}

// B-6 [input] scrollDirection: the QEMU wheel button per notch sign. Windows positive y = wheel
// away from the user. macOS's natural scrolling reverses the usb-tablet's vertical wheel, so
// windows mode sends the opposite button; natural keeps today's. Horizontal never changes: the
// usb-tablet drops wheel-left/right, so nothing horizontal reaches macOS to be reversed (L-601).
static int scroll_direction() {
    auto b = [](bool vertical, int n, bool natural) { return std::string(wheel_button(vertical, n, natural)); };
    CHECK(b(true, 1, false) == "wheel-down" && b(true, -3, false) == "wheel-up");     // windows (default)
    CHECK(b(true, 1, true) == "wheel-up" && b(true, -3, true) == "wheel-down");       // natural: as before B-6
    for (bool natural : {false, true})
        CHECK(b(false, 2, natural) == "wheel-right" && b(false, -1, natural) == "wheel-left");
    return 0;
}

static int keys() {
    // Unchanged mappings (Ctrl acts as Command, the Windows key as Control).
    CHECK(vk_to_qcode(VK_RETURN) == "ret");
    CHECK(vk_to_qcode(VK_LCONTROL) == "meta_l");
    CHECK(vk_to_qcode(VK_LWIN) == "ctrl");
    CHECK(vk_to_qcode('A') == "a" && vk_to_qcode('7') == "7" && vk_to_qcode(VK_F12) == "f12");
    CHECK(vk_to_qcode(VK_OEM_3) == "grave_accent" && vk_to_qcode(VK_NUMPAD5) == "kp_5");
    // N3: F13-F24, media, menu and lock keys.
    CHECK(vk_to_qcode(VK_F13) == "f13" && vk_to_qcode(VK_F18) == "f18" && vk_to_qcode(VK_F24) == "f24");
    CHECK(vk_to_qcode(VK_VOLUME_MUTE) == "audiomute");
    CHECK(vk_to_qcode(VK_VOLUME_DOWN) == "volumedown");
    CHECK(vk_to_qcode(VK_VOLUME_UP) == "volumeup");
    CHECK(vk_to_qcode(VK_MEDIA_PLAY_PAUSE) == "audioplay");
    CHECK(vk_to_qcode(VK_MEDIA_NEXT_TRACK) == "audionext");
    CHECK(vk_to_qcode(VK_MEDIA_PREV_TRACK) == "audioprev");
    CHECK(vk_to_qcode(VK_APPS) == "menu");
    CHECK(vk_to_qcode(VK_SNAPSHOT) == "print");
    CHECK(vk_to_qcode(VK_SCROLL) == "scroll_lock");
    CHECK(vk_to_qcode(VK_PAUSE) == "pause");
    CHECK(vk_to_qcode(VK_NUMLOCK) == "num_lock");
    CHECK(vk_to_qcode(VK_BROWSER_BACK).empty());   // still unmapped
    return 0;
}

// The QEMU events as "+q" (down) and "-q" (up), for compact table checks.
static std::string events(const std::vector<QKey>& ev) {
    std::string out;
    for (const auto& e : ev) out += (out.empty() ? "" : " ") + std::string(e.down ? "+" : "-") + e.qcode;
    return out;
}

static int presets() {
    // windows-style (the default) is the mapping before KB: every key as vk_to_qcode has it.
    const KeyboardMap win;
    CHECK(!win.mac_style && !win.translate_shortcuts && !win.capture_system_keys);
    for (uint32_t vk = 0; vk < 256; ++vk) CHECK(map_vk_to_qcode(win, vk) == vk_to_qcode(vk));
    CHECK(map_vk_to_qcode(win, VK_LCONTROL) == "meta_l" && map_vk_to_qcode(win, VK_RCONTROL) == "meta_r");
    CHECK(map_vk_to_qcode(win, VK_LWIN) == "ctrl" && map_vk_to_qcode(win, VK_RWIN) == "ctrl_r");
    CHECK(map_vk_to_qcode(win, VK_LMENU) == "alt" && map_vk_to_qcode(win, VK_RMENU) == "alt_r");
    CHECK(map_vk_to_qcode(win, VK_CAPITAL) == "caps_lock");
    // mac-style: a Mac layout, Ctrl is Control, the Windows key is Command, Alt is Option.
    KeyboardMap mac;
    mac.mac_style = true;
    CHECK(map_vk_to_qcode(mac, VK_LCONTROL) == "ctrl" && map_vk_to_qcode(mac, VK_CONTROL) == "ctrl");
    CHECK(map_vk_to_qcode(mac, VK_RCONTROL) == "ctrl_r");
    CHECK(map_vk_to_qcode(mac, VK_LWIN) == "meta_l" && map_vk_to_qcode(mac, VK_RWIN) == "meta_r");
    CHECK(map_vk_to_qcode(mac, VK_LMENU) == "alt" && map_vk_to_qcode(mac, VK_MENU) == "alt" && map_vk_to_qcode(mac, VK_RMENU) == "alt_r");
    CHECK(map_vk_to_qcode(mac, VK_CAPITAL) == "caps_lock");
    CHECK(map_vk_to_qcode(mac, 'C') == "c" && map_vk_to_qcode(mac, VK_RETURN) == "ret" && map_vk_to_qcode(mac, VK_LSHIFT) == "shift");
    // No translation in a preset: Ctrl+C is Control+C on mac-style.
    const auto none_held = [](uint32_t) { return false; };
    const auto ctrl_held = [](uint32_t vk) { return vk == VK_LCONTROL || vk == VK_CONTROL; };
    KeyMapper km;
    km.map = mac;
    CHECK(events(km.key('C', true, ctrl_held)) == "+c");
    CHECK(events(km.key(VK_LCONTROL, true, none_held)) == "+ctrl");
    km.map = win;
    CHECK(events(km.key(VK_LCONTROL, false, none_held)) == "-meta_l");
    CHECK(events(km.key(VK_BROWSER_BACK, true, none_held)).empty());
    km.map.keys[5] = MacKey::None;
    CHECK(events(km.key(VK_RMENU, true, none_held)).empty());   // a key set to none sends nothing
    return 0;
}

static int overrides() {
    // Names in .wsmacconfig: the keys and what they send.
    CHECK(keyboard_key_index("leftCtrl") == 0 && keyboard_key_index("rightCtrl") == 1);
    CHECK(keyboard_key_index("leftWin") == 2 && keyboard_key_index("rightWin") == 3);
    CHECK(keyboard_key_index("leftAlt") == 4 && keyboard_key_index("rightAlt") == 5 && keyboard_key_index("capsLock") == 6);
    CHECK(keyboard_key_index("LeftCtrl") == -1 && keyboard_key_index("shift") == -1 && keyboard_key_index("") == -1);
    CHECK(mac_key_from_name("command") == MacKey::Command && mac_key_from_name("control") == MacKey::Control);
    CHECK(mac_key_from_name("option") == MacKey::Option && mac_key_from_name("capsLock") == MacKey::CapsLock);
    CHECK(mac_key_from_name("escape") == MacKey::Escape && mac_key_from_name("none") == MacKey::None);
    CHECK(mac_key_from_name("default") == MacKey::Preset && mac_key_from_name("") == MacKey::Preset);
    CHECK(!mac_key_from_name("cmd") && !mac_key_from_name("Command") && !mac_key_from_name("shift"));
    for (const char* n : {"command", "control", "option", "capsLock", "escape", "none", "default"})
        CHECK(mac_key_name(*mac_key_from_name(n)) == std::string(n));

    // Each key's override wins over the preset, on its own side.
    KeyboardMap m;
    m.keys[0] = MacKey::Control;    // left Ctrl
    m.keys[3] = MacKey::Command;    // right Win
    m.keys[5] = MacKey::None;       // right Alt sends nothing
    m.keys[6] = MacKey::Escape;     // Caps Lock is Escape
    CHECK(map_vk_to_qcode(m, VK_LCONTROL) == "ctrl" && map_vk_to_qcode(m, VK_CONTROL) == "ctrl");
    CHECK(map_vk_to_qcode(m, VK_RCONTROL) == "meta_r");   // preset
    CHECK(map_vk_to_qcode(m, VK_LWIN) == "ctrl" && map_vk_to_qcode(m, VK_RWIN) == "meta_r");
    CHECK(map_vk_to_qcode(m, VK_LMENU) == "alt" && map_vk_to_qcode(m, VK_RMENU).empty());
    CHECK(map_vk_to_qcode(m, VK_CAPITAL) == "esc");
    CHECK(keyboard_target(m, 0) == MacKey::Control && keyboard_target(m, 1) == MacKey::Command);
    m.keys[6] = MacKey::Option;
    CHECK(map_vk_to_qcode(m, VK_CAPITAL) == "alt");       // the left-hand key of the target
    m.keys[1] = MacKey::CapsLock;
    CHECK(map_vk_to_qcode(m, VK_RCONTROL) == "caps_lock");
    KeyboardMap mac;
    mac.mac_style = true;
    mac.keys[4] = MacKey::Command;  // Alt as Command, Windows key as Option: the Mac key order
    mac.keys[2] = MacKey::Option;
    CHECK(map_vk_to_qcode(mac, VK_LMENU) == "meta_l" && map_vk_to_qcode(mac, VK_LWIN) == "alt");

    // The mapping must leave a Command key.
    CHECK(keyboard_has_command(KeyboardMap{}));
    KeyboardMap no_cmd;
    no_cmd.keys[0] = no_cmd.keys[1] = MacKey::Control;
    CHECK(!keyboard_has_command(no_cmd));
    no_cmd.keys[6] = MacKey::Command;   // Caps Lock as Command is enough
    CHECK(keyboard_has_command(no_cmd));
    KeyboardMap mac_no_cmd;
    mac_no_cmd.mac_style = true;
    mac_no_cmd.keys[2] = MacKey::None;
    CHECK(keyboard_has_command(mac_no_cmd));   // right Win is still Command
    mac_no_cmd.keys[3] = MacKey::Option;
    CHECK(!keyboard_has_command(mac_no_cmd));
    return 0;
}

static int translate() {
    // translateShortcuts on mac-style: Ctrl plus C V X Z A S F W T N Q sends Command instead.
    KeyMapper km;
    km.map.mac_style = true;
    km.map.translate_shortcuts = true;
    bool lctrl = true, rctrl = false, ralt = false, lwin = false;
    const auto held = [&](uint32_t vk) {
        return ((vk == VK_LCONTROL || vk == VK_CONTROL) && lctrl) || (vk == VK_RCONTROL && rctrl) || (vk == VK_RMENU && ralt) ||
               (vk == VK_LWIN && lwin);
    };
    for (char k : std::string("CVXZASFWTNQ")) {
        const std::string q(1, static_cast<char>(k - 'A' + 'a'));
        CHECK(events(km.key(k, true, held)) == "-ctrl +meta_l +" + q);
        CHECK(events(km.key(k, false, held)) == "-" + q + " -meta_l +ctrl");   // Ctrl still held: Control again
    }
    CHECK(events(km.key('B', true, held)) == "+b");          // not a shortcut key: Control+B
    CHECK(events(km.key('B', false, held)) == "-b");
    CHECK(events(km.key(VK_LEFT, true, held)) == "+left");   // Ctrl+arrow stays Control (Spaces)
    lctrl = false;
    CHECK(events(km.key('C', true, held)) == "+c");          // no Ctrl: a plain C, and a plain release
    CHECK(events(km.key('C', false, held)) == "-c");
    lctrl = true;
    CHECK(events(km.key('X', true, held)) == "-ctrl +meta_l +x");
    lctrl = false;                                           // Ctrl let go first: Command goes up with the X
    CHECK(events(km.key(VK_LCONTROL, false, held)) == "-ctrl");
    CHECK(events(km.key('X', false, held)) == "-x -meta_l");
    rctrl = true;
    CHECK(events(km.key('V', true, held)) == "-ctrl_r +meta_l +v");
    CHECK(events(km.key('V', false, held)) == "-v -meta_l +ctrl_r");
    rctrl = false;
    ralt = true;   // AltGr is Right Alt plus a fake Left Ctrl: AltGr+Q (@ on German) is no shortcut
    lctrl = true;
    CHECK(events(km.key('Q', true, held)) == "+q");
    CHECK(events(km.key('Q', false, held)) == "-q");
    ralt = false;
    CHECK(events(km.key('C', true, held)) == "-ctrl +meta_l +c");
    lwin = true;   // the real Command key went down meanwhile: Command stays down after the shortcut
    CHECK(events(km.key('C', false, held)) == "-c +ctrl");
    lwin = false;
    CHECK(events(km.key('A', true, held)) == "-ctrl +meta_l +a");
    km.reset();    // focus lost: the runtime let every key go; nothing is left translated
    CHECK(events(km.key('A', false, held)) == "-a");
    // Off: no translation.
    km.map.translate_shortcuts = false;
    CHECK(events(km.key('C', true, held)) == "+c");
    CHECK(events(km.key('C', false, held)) == "-c");
    // On, but Ctrl already sends Command (windows-style) or was overridden to Option: nothing to translate.
    KeyMapper w;
    w.map.translate_shortcuts = true;
    CHECK(events(w.key('C', true, held)) == "+c");
    km.map.translate_shortcuts = true;
    km.map.keys[0] = MacKey::Option;
    CHECK(events(km.key('C', true, held)) == "+c");
    // An override that makes left Ctrl Control on windows-style: translated too.
    w.map.keys[0] = MacKey::Control;
    CHECK(events(w.key('S', true, held)) == "-ctrl +meta_l +s");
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
        for (const char* banned : {"input_map", "KeyboardMap", "KeyMapper", "map_vk_to_qcode", "vk_to_qcode", "keyboard."})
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
