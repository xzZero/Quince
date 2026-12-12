// P6 N2a: host keys to QEMU keys or text (text_route.hpp). Keymaps are compiled from names with
// libxkbcommon (the installed xkb data only, no compositor).
#include "wsm/text_route.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>

#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

static int routes() {
    CHECK(us_char(KEY_Q, false) == U'q' && us_char(KEY_2, true) == U'@' && us_char(KEY_GRAVE, false) == U'`');
    CHECK(us_char(KEY_APOSTROPHE, true) == U'"' && us_char(KEY_SLASH, true) == U'?' && us_char(KEY_SPACE, true) == U' ');
    CHECK(us_char(KEY_ENTER, false) == 0 && us_char(KEY_LEFTSHIFT, false) == 0);
    CHECK(route_key(KEY_Q, {}, U'q', false) == KeyRoute::Key);                     // US typing unchanged
    CHECK(route_key(KEY_Q, {.shift = true}, U'Q', false) == KeyRoute::Key);
    CHECK(route_key(KEY_Q, {}, U'Q', false) == KeyRoute::Key);                     // Caps Lock: macOS has it too
    CHECK(route_key(KEY_KP5, {}, U'5', false) == KeyRoute::Key);
    CHECK(route_key(KEY_ENTER, {}, U'\r', false) == KeyRoute::Key);
    CHECK(route_key(KEY_LEFT, {}, 0, false) == KeyRoute::Key);
    CHECK(route_key(KEY_Y, {}, U'z', false) == KeyRoute::Text);                    // German Z on the Y key
    CHECK(route_key(KEY_SEMICOLON, {}, U'ö', false) == KeyRoute::Text);
    CHECK(route_key(KEY_Q, {.altgr = true}, U'@', false) == KeyRoute::Text);       // German AltGr+Q
    CHECK(route_key(KEY_Q, {.alt = true, .altgr = true}, U'@', false) == KeyRoute::Text);
    CHECK(route_key(KEY_2, {.shift = true}, U'"', false) == KeyRoute::Text);       // German Shift+2
    CHECK(route_key(KEY_EQUAL, {}, 0, true) == KeyRoute::Swallow);                 // dead acute
    CHECK(route_key(KEY_Y, {.ctrl = true}, U'\x1a', false) == KeyRoute::Key);      // shortcuts_stay_keys
    CHECK(route_key(KEY_Y, {.super = true}, U'z', false) == KeyRoute::Key);
    CHECK(route_key(KEY_E, {.alt = true}, U'e', false) == KeyRoute::Key);
    CHECK(route_key(KEY_EQUAL, {.ctrl = true}, 0, true) == KeyRoute::Key);
    CHECK(shortcut_qcode(XKB_KEY_z) == "z" && shortcut_qcode(XKB_KEY_odiaeresis).empty());  // shortcut_uses_layout_letter
    CHECK(shortcut_qcode(XKB_KEY_7) == "7" && shortcut_qcode(XKB_KEY_Z).empty());
    TextKeys t; t.text_down(KEY_Y); CHECK(t.swallow_up(KEY_Y) && !t.swallow_up(KEY_Y));      // text_key_release_swallowed
    CHECK(!t.swallow_up(KEY_A));                                                   // key_release_always_sent_for_pressed_key
    t.text_down(KEY_MAX + 1); CHECK(!t.swallow_up(KEY_MAX + 1));
    TextInputBatch b; b.on_commit("ê"); CHECK(*b.done() == "ê" && !b.done());
    b.on_commit("\xff"); CHECK(!b.done());                                         // invalid UTF-8 dropped
    b.on_commit("a"); b.on_commit(nullptr); CHECK(!b.done());                      // the last commit_string wins
    CHECK(utf8_of(U'z') == "z" && utf8_of(U'ö') == "ö" && utf8_of(U'€') == "€" && utf8_of(U'😀') == "😀");
    return 0;
}

// German keymap end to end: KEY_Y level 1 = z, KEY_Q with AltGr = @, KEY_EQUAL = dead_acute.
static int german_keymap() {
    xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    CHECK(ctx);
    const xkb_rule_names de{"evdev", "pc105", "de", "", ""};
    xkb_keymap* km = xkb_keymap_new_from_names(ctx, &de, XKB_KEYMAP_COMPILE_NO_FLAGS);
    CHECK(km);
    xkb_state* st = xkb_state_new(km);
    const xkb_keysym_t* syms = nullptr;
    CHECK(xkb_keymap_key_get_syms_by_level(km, KEY_Y + 8, 0, 0, &syms) == 1 && syms[0] == XKB_KEY_z);
    CHECK(shortcut_qcode(syms[0]) == "z");
    CHECK(route_key(KEY_Y, {}, xkb_state_key_get_utf32(st, KEY_Y + 8), false) == KeyRoute::Text);
    xkb_state_update_key(st, KEY_RIGHTALT + 8, XKB_KEY_DOWN);
    CHECK(xkb_state_mod_name_is_active(st, "Mod5", XKB_STATE_MODS_EFFECTIVE) > 0);
    CHECK(xkb_state_key_get_utf32(st, KEY_Q + 8) == U'@');
    xkb_state_update_key(st, KEY_RIGHTALT + 8, XKB_KEY_UP);
    CHECK(xkb_state_key_get_one_sym(st, KEY_EQUAL + 8) == XKB_KEY_dead_acute);
    xkb_state_unref(st);
    xkb_keymap_unref(km);
    xkb_context_unref(ctx);
    return 0;
}

int main() {
    if (routes() || german_keymap()) return 1;
    std::cout << "wsmac_text_route_tests: all passed\n";
    return 0;
}
