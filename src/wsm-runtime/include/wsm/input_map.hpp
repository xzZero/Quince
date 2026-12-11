#pragma once
// Windows input to the guest's QEMU input events (TD-26).
#include <windows.h>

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
// positive y = up, as WM_MOUSEHWHEEL and WM_MOUSEWHEEL report them.
struct WheelSteps { int x = 0, y = 0; };
inline WheelSteps wheel_steps(float& rem_x, float& rem_y, float dx, float dy) {
    rem_x += dx;
    rem_y += dy;
    const WheelSteps s{static_cast<int>(rem_x), static_cast<int>(rem_y)};
    rem_x -= static_cast<float>(s.x);
    rem_y -= static_cast<float>(s.y);
    return s;
}

// B-6 [input] scrollDirection: the QEMU wheel button for n whole notches (n != 0) on one axis.
// QEMU's usb-tablet reports wheel-up as a positive HID wheel, and macOS's natural scrolling (its
// default) reverses that, so the default windows mode sends the opposite vertical button and the
// wheel scrolls as on Windows. The usb-tablet drops wheel-left/right (hw/input/hid.c, no AC Pan
// in its report), so horizontal is never reversed in macOS and stays as it is. Shift+wheel is a
// vertical wheel with Shift, so it follows the vertical choice.
// shortcut: x is not flipped; revisit if L-601's fix makes horizontal reach macOS.
inline const char* wheel_button(bool vertical, int n, bool natural) {
    if (!vertical) return n > 0 ? "wheel-right" : "wheel-left";
    return (n > 0) == natural ? "wheel-up" : "wheel-down";
}

// The QEMU key code for a Windows virtual key; empty for keys the guest does not get.
inline std::string vk_to_qcode(uint32_t vk) {
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk - 'A' + 'a'));
    if (vk >= '0' && vk <= '9') return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return "f" + std::to_string(vk - VK_F1 + 1);   // F13-F24: P6 N3
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "kp_" + std::to_string(vk - VK_NUMPAD0);
    switch (vk) {
        case VK_RETURN: return "ret";       case VK_TAB: return "tab";
        case VK_SPACE: return "spc";        case VK_BACK: return "backspace";
        case VK_ESCAPE: return "esc";       case VK_DELETE: return "delete";
        case VK_INSERT: return "insert";    case VK_HOME: return "home";
        case VK_END: return "end";          case VK_PRIOR: return "pgup";
        case VK_NEXT: return "pgdn";        case VK_LEFT: return "left";
        case VK_RIGHT: return "right";      case VK_UP: return "up";
        case VK_DOWN: return "down";        case VK_CAPITAL: return "caps_lock";
        // Windows Ctrl acts as Command and the Windows key as Control, so the usual
        // shortcuts (Ctrl+C, Ctrl+S, Ctrl+Z ...) do what a Windows user expects.
        case VK_CONTROL: case VK_LCONTROL: return "meta_l";
        case VK_RCONTROL: return "meta_r";
        case VK_LWIN: return "ctrl";        case VK_RWIN: return "ctrl_r";
        case VK_SHIFT: case VK_LSHIFT: return "shift";
        case VK_RSHIFT: return "shift_r";
        case VK_MENU: case VK_LMENU: return "alt";
        case VK_RMENU: return "alt_r";
        case VK_OEM_1: return "semicolon";  case VK_OEM_PLUS: return "equal";
        case VK_OEM_COMMA: return "comma";  case VK_OEM_MINUS: return "minus";
        case VK_OEM_PERIOD: return "dot";   case VK_OEM_2: return "slash";
        case VK_OEM_3: return "grave_accent"; case VK_OEM_4: return "bracket_left";
        case VK_OEM_5: return "backslash";  case VK_OEM_6: return "bracket_right";
        case VK_OEM_7: return "apostrophe"; case VK_OEM_102: return "less";
        case VK_MULTIPLY: return "kp_multiply"; case VK_ADD: return "kp_add";
        case VK_SUBTRACT: return "kp_subtract"; case VK_DECIMAL: return "kp_decimal";
        case VK_DIVIDE: return "kp_divide";
        // P6 N3: media, menu and lock keys.
        case VK_VOLUME_MUTE: return "audiomute";       case VK_VOLUME_DOWN: return "volumedown";
        case VK_VOLUME_UP: return "volumeup";          case VK_MEDIA_PLAY_PAUSE: return "audioplay";
        case VK_MEDIA_NEXT_TRACK: return "audionext";  case VK_MEDIA_PREV_TRACK: return "audioprev";
        case VK_APPS: return "menu";                   case VK_SNAPSHOT: return "print";
        case VK_SCROLL: return "scroll_lock";          case VK_PAUSE: return "pause";
        case VK_NUMLOCK: return "num_lock";
        default: return {};
    }
}

// KB-1 [keyboard] in .wsmacconfig: what the Ctrl, Windows, Alt and Caps Lock keys send to macOS.
// windows-style (the default) is vk_to_qcode above; mac-style is a Mac keyboard's layout.
enum class MacKey : uint8_t { Preset, Command, Control, Option, CapsLock, Escape, None };

// The keys with a setting, in this order: KeyboardMap::keys and keyboard_target use the index.
inline constexpr const char* kKeyboardKeys[7] = {"leftCtrl", "rightCtrl", "leftWin", "rightWin", "leftAlt", "rightAlt", "capsLock"};

struct KeyboardMap {
    bool mac_style = false;                // preset: false = windows-style, true = mac-style
    std::array<MacKey, 7> keys{};          // per-key overrides; Preset = the preset's choice
    bool translate_shortcuts = false;      // Ctrl (sending Control) plus C V X Z A S F W T N Q sends Command
    bool capture_system_keys = false;      // the compositor's hook takes Alt+Tab, Win+... from Windows
};

// Index of a key name in kKeyboardKeys (case as written there); -1 for any other name.
inline int keyboard_key_index(std::string_view name) {
    for (int i = 0; i < 7; ++i)
        if (name == kKeyboardKeys[i]) return i;
    return -1;
}

// "default" (or empty) is Preset; nullopt for anything else unknown.
inline std::optional<MacKey> mac_key_from_name(std::string_view v) {
    if (v.empty() || v == "default") return MacKey::Preset;
    if (v == "command") return MacKey::Command;
    if (v == "control") return MacKey::Control;
    if (v == "option") return MacKey::Option;
    if (v == "capsLock") return MacKey::CapsLock;
    if (v == "escape") return MacKey::Escape;
    if (v == "none") return MacKey::None;
    return std::nullopt;
}

inline const char* mac_key_name(MacKey k) {
    switch (k) {
        case MacKey::Command: return "command";   case MacKey::Control: return "control";
        case MacKey::Option: return "option";     case MacKey::CapsLock: return "capsLock";
        case MacKey::Escape: return "escape";     case MacKey::None: return "none";
        default: return "default";
    }
}

// What key i sends after the preset and its override.
inline MacKey keyboard_target(const KeyboardMap& m, int i) {
    static constexpr MacKey win[7] = {MacKey::Command, MacKey::Command, MacKey::Control, MacKey::Control,
                                      MacKey::Option, MacKey::Option, MacKey::CapsLock};
    static constexpr MacKey mac[7] = {MacKey::Control, MacKey::Control, MacKey::Command, MacKey::Command,
                                      MacKey::Option, MacKey::Option, MacKey::CapsLock};
    if (i < 0 || i >= 7) return MacKey::None;
    return m.keys[i] != MacKey::Preset ? m.keys[i] : (m.mac_style ? mac : win)[i];
}

// A mapping must leave a key that sends Command (macOS is unusable without one).
inline bool keyboard_has_command(const KeyboardMap& m) {
    for (int i = 0; i < 7; ++i)
        if (keyboard_target(m, i) == MacKey::Command) return true;
    return false;
}

// The key with a setting for a Windows virtual key; -1 for every other key. The compositor gives
// left and right Ctrl and Alt apart; plain VK_CONTROL and VK_MENU count as the left key.
inline int keyboard_key_of_vk(uint32_t vk) {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: return 0;
        case VK_RCONTROL: return 1;
        case VK_LWIN: return 2;
        case VK_RWIN: return 3;
        case VK_MENU: case VK_LMENU: return 4;
        case VK_RMENU: return 5;
        case VK_CAPITAL: return 6;
        default: return -1;
    }
}

// The QEMU key code for vk with this mapping; empty for keys macOS does not get. Right-hand keys
// send the right-hand Mac key (Caps Lock counts as left).
inline std::string map_vk_to_qcode(const KeyboardMap& m, uint32_t vk) {
    const int i = keyboard_key_of_vk(vk);
    if (i < 0) return vk_to_qcode(vk);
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

// One QEMU key event; vk is the Windows key whose release ends it (the runtime's held-key check).
struct QKey { std::string qcode; bool down; uint32_t vk = 0; };

// One Windows key event to the QEMU key events macOS gets, with translateShortcuts: a shortcut
// key pressed while a Ctrl key that sends Control is held goes as Command plus the key (Control
// up first), and its release puts the held Ctrl back. Remembers which presses it translated, so
// only their releases release Command. Not thread-safe; the runtime calls it under its key lock.
class KeyMapper {
public:
    KeyboardMap map;

    // held(vk): is this Windows key down now (GetAsyncKeyState in the runtime).
    std::vector<QKey> key(uint32_t vk, bool down, const std::function<bool(uint32_t)>& held) {
        const std::string q = map_vk_to_qcode(map, vk);
        if (q.empty()) return {};
        const bool shortcut = vk < 256 && std::string_view("CVXZASFWTNQ").find(static_cast<char>(vk)) != std::string_view::npos;
        if (!shortcut) return {{q, down, vk}};
        std::vector<QKey> ctrls;   // the held Ctrl keys that send Control now
        const uint32_t ctrl_vk[2] = {VK_LCONTROL, VK_RCONTROL};
        for (int i = 0; i < 2; ++i)
            if (keyboard_target(map, i) == MacKey::Control && held(ctrl_vk[i])) ctrls.push_back({i ? "ctrl_r" : "ctrl", true, ctrl_vk[i]});
        if (down) {
            // AltGr is Right Alt plus a fake Left Ctrl: AltGr+Q types @ on a German layout.
            translated_[vk] = map.translate_shortcuts && !ctrls.empty() && !held(VK_RMENU);
            if (!translated_[vk]) return {{q, true, vk}};
            std::vector<QKey> out;
            for (const auto& c : ctrls) out.push_back({c.qcode, false, c.vk});
            out.push_back({"meta_l", true, vk});
            out.push_back({q, true, vk});
            return out;
        }
        if (!translated_[vk]) return {{q, false, vk}};
        translated_[vk] = false;
        std::vector<QKey> out{{q, false, vk}};
        bool command_held = false;   // a real Command key went down meanwhile: it keeps Command down
        for (uint32_t k : {VK_LCONTROL, VK_RCONTROL, VK_LWIN, VK_RWIN, VK_LMENU, VK_RMENU, VK_CAPITAL})
            if (keyboard_target(map, keyboard_key_of_vk(k)) == MacKey::Command && held(k)) command_held = true;
        if (!command_held) out.push_back({"meta_l", false, vk});
        out.insert(out.end(), ctrls.begin(), ctrls.end());
        return out;
    }
    // Every key went up (focus lost): nothing is translated any more.
    void reset() { translated_.reset(); }

private:
    std::bitset<256> translated_;
};

}
