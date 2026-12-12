#pragma once
// Wayland input (evdev key codes, wheel notches) to the guest's QEMU input events (TD-26).
#include <linux/input-event-codes.h>

#include "wsm/keyboard_map.hpp"

#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// Whole wheel notches to send; the fractions stay in rem_x and rem_y for the next message
// (high-resolution wheels and touchpads send fractions of a notch). Positive x = right,
// positive y = up (the streamer negates Wayland's axis, where positive is down).
struct WheelSteps { int x = 0, y = 0; };
inline WheelSteps wheel_steps(float& rem_x, float& rem_y, float dx, float dy) {
    rem_x += dx;
    rem_y += dy;
    const WheelSteps s{static_cast<int>(rem_x), static_cast<int>(rem_y)};
    rem_x -= static_cast<float>(s.x);
    rem_y -= static_cast<float>(s.y);
    return s;
}

// The QEMU wheel button for n whole notches (n != 0) on one axis; positive n = away from the user.
// QEMU's usb-tablet reports wheel-up as a positive HID wheel, and macOS's natural scrolling (its
// default) reverses that, so the default (traditional) mode sends the opposite vertical button
// and the wheel scrolls as on Linux. The usb-tablet drops wheel-left/right (hw/input/hid.c, no AC
// Pan in its report): with [experimental] horizontalScroll on, horizontal_wheel sends them as
// Shift + vertical wheel instead (P6 N1b); off, wheel-left/right are sent and never arrive.
// shortcut: Shift + wheel is macOS's sideways scroll, not a real pan; use AC Pan if QEMU's tablet gains it.
inline const char* wheel_button(bool vertical, int n, bool natural) {
    if (!vertical) return n > 0 ? "wheel-right" : "wheel-left";
    return (n > 0) == natural ? "wheel-up" : "wheel-down";
}

// P6 N1b: a horizontal step (n > 0 = right) as Shift + the vertical button; right scrolls the
// way down does in the current mode.
struct WheelPress { const char* button; bool shift; };
inline WheelPress horizontal_wheel(int n, bool natural) { return {wheel_button(true, -n, natural), true}; }

// The QEMU key code for a Linux evdev key (the physical key, no Mac-side swap: KeyMapper does
// that); empty for keys the guest does not get.
inline std::string evdev_to_qcode(uint32_t code) {
    // Letters and digits sit in rows of consecutive codes.
    if (code >= KEY_Q && code <= KEY_P) return std::string(1, "qwertyuiop"[code - KEY_Q]);
    if (code >= KEY_A && code <= KEY_L) return std::string(1, "asdfghjkl"[code - KEY_A]);
    if (code >= KEY_Z && code <= KEY_M) return std::string(1, "zxcvbnm"[code - KEY_Z]);
    if (code >= KEY_1 && code <= KEY_0) return std::string(1, "1234567890"[code - KEY_1]);
    if (code >= KEY_F1 && code <= KEY_F10) return "f" + std::to_string(code - KEY_F1 + 1);
    if (code >= KEY_F13 && code <= KEY_F24) return "f" + std::to_string(code - KEY_F13 + 13);   // F13-F24: P6 N3
    switch (code) {
        case KEY_F11: return "f11";         case KEY_F12: return "f12";
        case KEY_KP0: return "kp_0";        case KEY_KP1: return "kp_1";
        case KEY_KP2: return "kp_2";        case KEY_KP3: return "kp_3";
        case KEY_KP4: return "kp_4";        case KEY_KP5: return "kp_5";
        case KEY_KP6: return "kp_6";        case KEY_KP7: return "kp_7";
        case KEY_KP8: return "kp_8";        case KEY_KP9: return "kp_9";
        case KEY_ENTER: return "ret";       case KEY_TAB: return "tab";
        case KEY_SPACE: return "spc";       case KEY_BACKSPACE: return "backspace";
        case KEY_ESC: return "esc";         case KEY_DELETE: return "delete";
        case KEY_INSERT: return "insert";   case KEY_HOME: return "home";
        case KEY_END: return "end";         case KEY_PAGEUP: return "pgup";
        case KEY_PAGEDOWN: return "pgdn";   case KEY_LEFT: return "left";
        case KEY_RIGHT: return "right";     case KEY_UP: return "up";
        case KEY_DOWN: return "down";       case KEY_CAPSLOCK: return "caps_lock";
        case KEY_LEFTCTRL: return "ctrl";   case KEY_RIGHTCTRL: return "ctrl_r";
        case KEY_LEFTMETA: return "meta_l"; case KEY_RIGHTMETA: return "meta_r";
        case KEY_LEFTSHIFT: return "shift"; case KEY_RIGHTSHIFT: return "shift_r";
        case KEY_LEFTALT: return "alt";     case KEY_RIGHTALT: return "alt_r";
        case KEY_SEMICOLON: return "semicolon";   case KEY_EQUAL: return "equal";
        case KEY_COMMA: return "comma";           case KEY_MINUS: return "minus";
        case KEY_DOT: return "dot";               case KEY_SLASH: return "slash";
        case KEY_GRAVE: return "grave_accent";    case KEY_LEFTBRACE: return "bracket_left";
        case KEY_BACKSLASH: return "backslash";   case KEY_RIGHTBRACE: return "bracket_right";
        case KEY_APOSTROPHE: return "apostrophe"; case KEY_102ND: return "less";
        case KEY_KPASTERISK: return "kp_multiply"; case KEY_KPPLUS: return "kp_add";
        case KEY_KPMINUS: return "kp_subtract";   case KEY_KPDOT: return "kp_decimal";
        case KEY_KPSLASH: return "kp_divide";     case KEY_KPENTER: return "kp_enter";
        // P6 N3: media, menu and lock keys.
        case KEY_MUTE: return "audiomute";        case KEY_VOLUMEDOWN: return "volumedown";
        case KEY_VOLUMEUP: return "volumeup";     case KEY_PLAYPAUSE: return "audioplay";
        case KEY_NEXTSONG: return "audionext";    case KEY_PREVIOUSSONG: return "audioprev";
        case KEY_COMPOSE: return "menu";          case KEY_SYSRQ: return "print";
        case KEY_SCROLLLOCK: return "scroll_lock"; case KEY_PAUSE: return "pause";
        case KEY_NUMLOCK: return "num_lock";
        default: return {};
    }
}

// The key with a setting for an evdev code; -1 for every other key.
inline int keyboard_key_of_evdev(uint32_t code) {
    switch (code) {
        case KEY_LEFTCTRL: return 0;
        case KEY_RIGHTCTRL: return 1;
        case KEY_LEFTMETA: return 2;
        case KEY_RIGHTMETA: return 3;
        case KEY_LEFTALT: return 4;
        case KEY_RIGHTALT: return 5;
        case KEY_CAPSLOCK: return 6;
        default: return -1;
    }
}

// The QEMU key code for code with this mapping; empty for keys macOS does not get. Right-hand keys
// send the right-hand Mac key (Caps Lock counts as left).
inline std::string map_evdev_to_qcode(const KeyboardMap& m, uint32_t code) {
    const int i = keyboard_key_of_evdev(code);
    if (i < 0) return evdev_to_qcode(code);
    const bool right = i % 2 == 1 && i < 6;
    switch (keyboard_target(m, i)) {
        case MacKey::Command: return right ? "meta_r" : "meta_l";
        case MacKey::Control: return right ? "ctrl_r" : "ctrl";
        case MacKey::Option: return right ? "alt_r" : "alt";
        case MacKey::CapsLock: return "caps_lock";
        case MacKey::Escape: return "esc";
        default: return {};
    }
}

// One QEMU key event; code is the evdev key whose release ends it (the runtime's held-key check).
struct QKey { std::string qcode; bool down; uint32_t code = 0; };

// One evdev key event to the QEMU key events macOS gets, with translateShortcuts: a shortcut
// key pressed while a Ctrl key that sends Control is held goes as Command plus the key (Control
// up first), and its release puts the held Ctrl back. Remembers which presses it translated, so
// only their releases release Command. Not thread-safe; the runtime calls it under its key lock.
class KeyMapper {
public:
    KeyboardMap map;

    // held(code): is this evdev key down now (the runtime tracks it: Wayland has no global key state).
    // qcode: the key to send instead of the positional one (N2a: a shortcut on the layout's own letter).
    std::vector<QKey> key(uint32_t code, bool down, const std::function<bool(uint32_t)>& held, const std::string& qcode = {}) {
        const std::string q = qcode.empty() ? map_evdev_to_qcode(map, code) : qcode;
        if (q.empty()) return {};
        // Only letters can be shortcut keys, and every letter's code is below 256.
        const bool shortcut = code < 256 && q.size() == 1 && std::string_view("cvxzasfwtnq").find(q[0]) != std::string_view::npos;
        if (!shortcut) return {{q, down, code}};
        std::vector<QKey> ctrls;   // the held Ctrl keys that send Control now
        const uint32_t ctrl_code[2] = {KEY_LEFTCTRL, KEY_RIGHTCTRL};
        for (int i = 0; i < 2; ++i)
            if (keyboard_target(map, i) == MacKey::Control && held(ctrl_code[i])) ctrls.push_back({i ? "ctrl_r" : "ctrl", true, ctrl_code[i]});
        if (down) {
            // AltGr is Right Alt (with a Ctrl on some layouts): AltGr+Q types @ on a German layout.
            translated_[code] = map.translate_shortcuts && !ctrls.empty() && !held(KEY_RIGHTALT);
            if (!translated_[code]) return {{q, true, code}};
            std::vector<QKey> out;
            for (const auto& c : ctrls) out.push_back({c.qcode, false, c.code});
            out.push_back({"meta_l", true, code});
            out.push_back({q, true, code});
            return out;
        }
        if (!translated_[code]) return {{q, false, code}};
        translated_[code] = false;
        std::vector<QKey> out{{q, false, code}};
        bool command_held = false;   // a real Command key went down meanwhile: it keeps Command down
        for (uint32_t k : {KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTMETA, KEY_RIGHTMETA, KEY_LEFTALT, KEY_RIGHTALT, KEY_CAPSLOCK})
            if (keyboard_target(map, keyboard_key_of_evdev(k)) == MacKey::Command && held(k)) command_held = true;
        if (!command_held) out.push_back({"meta_l", false, code});
        out.insert(out.end(), ctrls.begin(), ctrls.end());
        return out;
    }
    // Every key went up (focus lost): nothing is translated any more.
    void reset() { translated_.reset(); }

private:
    std::bitset<256> translated_;
};

}
