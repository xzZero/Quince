#pragma once
// P6 N2a: which host keys reach macOS as positional QEMU keys and which as text. The guest
// types with ABC/US (O-1), so a key goes as text only when the host layout makes a character a
// US key in that place would not make. Pure: WaylandHost fills KeyInfo from libxkbcommon.
#include <linux/input-event-codes.h>

#include <bitset>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace wsm::runtime {

bool valid_utf8(std::string_view);   // window_streamer.cpp

// AltGr is xkb's Mod5 / level 3 (ISO_Level3_Shift), not Ctrl+Alt as on Windows.
struct KeyMods { bool shift = false, ctrl = false, alt = false, super = false, altgr = false; };

// The character a US layout types for this key (letters, digits, punctuation, space, keypad); 0 for others.
inline char32_t us_char(uint32_t evdev, bool shift) {
    auto row = [&](uint32_t first, uint32_t last, const char* lo, const char* hi) -> char32_t {
        return evdev >= first && evdev <= last ? char32_t((shift ? hi : lo)[evdev - first]) : 0;
    };
    if (char32_t c = row(KEY_Q, KEY_P, "qwertyuiop", "QWERTYUIOP")) return c;
    if (char32_t c = row(KEY_A, KEY_L, "asdfghjkl", "ASDFGHJKL")) return c;
    if (char32_t c = row(KEY_Z, KEY_M, "zxcvbnm", "ZXCVBNM")) return c;
    if (char32_t c = row(KEY_1, KEY_EQUAL, "1234567890-=", "!@#$%^&*()_+")) return c;
    if (char32_t c = row(KEY_LEFTBRACE, KEY_RIGHTBRACE, "[]", "{}")) return c;
    if (char32_t c = row(KEY_SEMICOLON, KEY_GRAVE, ";'`", ":\"~")) return c;
    if (char32_t c = row(KEY_COMMA, KEY_SLASH, ",./", "<>?")) return c;
    switch (evdev) {
        case KEY_BACKSLASH: return shift ? U'|' : U'\\';
        case KEY_SPACE: return U' ';
        // The keypad types the same with Shift (Num Lock on); Num Lock off gives no character.
        case KEY_KP7: return U'7'; case KEY_KP8: return U'8'; case KEY_KP9: return U'9';
        case KEY_KP4: return U'4'; case KEY_KP5: return U'5'; case KEY_KP6: return U'6';
        case KEY_KP1: return U'1'; case KEY_KP2: return U'2'; case KEY_KP3: return U'3';
        case KEY_KP0: return U'0'; case KEY_KPDOT: return U'.'; case KEY_KPASTERISK: return U'*';
        case KEY_KPMINUS: return U'-'; case KEY_KPPLUS: return U'+'; case KEY_KPSLASH: return U'/';
        default: return 0;
    }
}

enum class KeyRoute { Key, Text, Swallow };

// dead: an xkb dead_* keysym, or a compose sequence in progress.
inline KeyRoute route_key(uint32_t evdev, KeyMods m, char32_t produced, bool dead) {
    if (m.ctrl || m.super || (m.alt && !m.altgr)) return KeyRoute::Key;   // shortcuts and Option combinations
    if (dead) return KeyRoute::Swallow;
    if (produced < 0x20 || produced == 0x7f) return KeyRoute::Key;      // 0 included
    if (produced == us_char(evdev, m.shift)) return KeyRoute::Key;
    // Caps Lock: only the case differs, and macOS has the same Caps Lock state (the key is sent).
    if (produced < 0x80 && produced == us_char(evdev, !m.shift) && std::isalpha(int(produced))) return KeyRoute::Key;
    return KeyRoute::Text;
}

// The QEMU qcode for the layout's own letter or digit on a key (level-1 keysym; xkb's Latin
// keysyms equal their ASCII codes); empty for others, and the positional qcode is used then.
inline std::string shortcut_qcode(uint32_t level1_keysym) {
    if ((level1_keysym >= 'a' && level1_keysym <= 'z') || (level1_keysym >= '0' && level1_keysym <= '9'))
        return std::string(1, char(level1_keysym));
    return {};
}

// Releases of keys whose press went as text (or was swallowed) are dropped; every other release is sent.
class TextKeys {
public:
    void text_down(uint32_t evdev) { if (evdev < KEY_CNT) down_.set(evdev); }
    bool swallow_up(uint32_t evdev) {
        if (evdev >= KEY_CNT || !down_.test(evdev)) return false;
        down_.reset(evdev);
        return true;
    }
    void reset() { down_.reset(); }
private:
    std::bitset<KEY_CNT> down_;
};

// The zwp_text_input_v3 double buffer: commit_string is kept until done. Preedit is ignored (L-602).
struct TextInputBatch {
    std::string commit;
    void on_commit(const char* utf8) { commit = utf8 ? utf8 : ""; }
    std::optional<std::string> done() {
        std::string t = std::exchange(commit, std::string());
        if (t.empty() || !valid_utf8(t)) return std::nullopt;
        return t;
    }
};

inline std::string utf8_of(char32_t c) {
    std::string s;
    if (c < 0x80) s += char(c);
    else if (c < 0x800) { s += char(0xC0 | (c >> 6)); s += char(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += char(0xE0 | (c >> 12)); s += char(0x80 | ((c >> 6) & 0x3F)); s += char(0x80 | (c & 0x3F)); }
    else { s += char(0xF0 | (c >> 18)); s += char(0x80 | ((c >> 12) & 0x3F)); s += char(0x80 | ((c >> 6) & 0x3F)); s += char(0x80 | (c & 0x3F)); }
    return s;
}

} // namespace wsm::runtime
