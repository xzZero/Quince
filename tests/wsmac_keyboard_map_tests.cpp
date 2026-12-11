// KB-1 [keyboard]: the pure KeyboardMap part (moved out of wsmac_input_map_tests, whose VK and
// KeyMapper checks stay there for P3). Building this file without <windows.h> is the compile check.
#include "wsm/keyboard_map.hpp"

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

static int presets() {
    const KeyboardMap win;
    CHECK(!win.mac_style && !win.translate_shortcuts && !win.capture_system_keys);
    return 0;
}

static int overrides() {
    // Names in .wsmacconfig: the keys and what they send.
    CHECK(keyboard_key_index("leftCtrl") == 0 && keyboard_key_index("rightCtrl") == 1);
    CHECK(keyboard_key_index("leftSuper") == 2 && keyboard_key_index("rightSuper") == 3);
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
    CHECK(keyboard_target(m, 0) == MacKey::Control && keyboard_target(m, 1) == MacKey::Command);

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

int main() {
    if (presets()) return 1;
    if (overrides()) return 1;
    std::cout << "wsmac_keyboard_map_tests passed\n";
    return 0;
}
