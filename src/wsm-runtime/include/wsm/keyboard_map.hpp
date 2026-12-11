#pragma once
// KB-1 [keyboard]: the pure KeyboardMap part of input_map.hpp (no <linux/input-event-codes.h>), which
// wsmac_config.hpp and wsmd_routes.hpp need; input_map.hpp keeps the evdev and KeyMapper parts (P3 W3).
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace wsm::runtime {

// KB-1 [keyboard] in .wsmacconfig: what the Ctrl, Super, Alt and Caps Lock keys send to macOS.
// pc-style (the default): Ctrl sends Command, Super sends Control, Alt sends Option; mac-style is a Mac keyboard's layout.
enum class MacKey : uint8_t { Preset, Command, Control, Option, CapsLock, Escape, None };

// The keys with a setting, in this order: KeyboardMap::keys and keyboard_target use the index.
inline constexpr const char* kKeyboardKeys[7] = {"leftCtrl", "rightCtrl", "leftSuper", "rightSuper", "leftAlt", "rightAlt", "capsLock"};

struct KeyboardMap {
    bool mac_style = false;                // preset: false = pc-style, true = mac-style
    std::array<MacKey, 7> keys{};          // per-key overrides; Preset = the preset's choice
    bool translate_shortcuts = false;      // Ctrl (sending Control) plus C V X Z A S F W T N Q sends Command
    bool capture_system_keys = false;      // the Wayland shortcuts inhibitor takes Alt+Tab, Super+... from the compositor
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

} // namespace wsm::runtime
