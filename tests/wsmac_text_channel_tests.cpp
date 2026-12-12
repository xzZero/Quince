// P6 N2b: the text channel's pure parts (text_channel.hpp) and the watcher's transient check.
#include "wsm/stream_dirty.hpp"
#include "wsm/text_channel.hpp"

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

namespace wsm::runtime { bool valid_utf8(std::string_view); }

static size_t code_points(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

static int chunks() {
    const std::string text = "\xe6\x97\xa5\xe6\x9c\xac" + std::string(300, 'a');   // 日本 + 300 a
    const auto c = text_chunks(text);
    CHECK(c.size() == 2);
    for (const auto& s : c) CHECK(valid_utf8(s) && code_points(s) <= 256);
    CHECK(c[0] + c[1] == text);
    const auto e = text_chunks("\xc3\xb6\xc3\xb6\xc3\xb6", 2);   // a cut never splits a character
    CHECK(e.size() == 2 && e[0] == "\xc3\xb6\xc3\xb6" && e[1] == "\xc3\xb6");
    CHECK(text_chunks("").empty());
    return 0;
}

static int keys_after_text_wait() {
    InputHold h;
    CHECK(!h.hold("x"));   // nothing pending: not held
    h.begin_text();
    CHECK(h.hold("a"));
    h.end_text();
    CHECK(h.release() == std::vector<std::string>{"a"});
    CHECK(!h.hold("y") && h.release().empty());
    // Two texts pending: the keys between them go out when the first ends, the later ones after the second.
    h.begin_text();
    CHECK(h.hold("b"));
    h.begin_text();
    CHECK(h.hold("c"));
    h.end_text();
    CHECK(h.release() == std::vector<std::string>{"b"});
    CHECK(h.hold("d"));
    h.end_text();
    CHECK((h.release() == std::vector<std::string>{"c", "d"}));
    return 0;
}

static int paste_releases_held_modifiers() {
    const auto k = paste_keys({"shift", "alt_r"});
    using P = std::pair<std::string, bool>;
    CHECK(k.size() == 8);
    CHECK(k[0] == P("shift", false) && k[1] == P("alt_r", false));
    CHECK(k[2] == P("meta_l", true) && k[3] == P("v", true) && k[4] == P("v", false) && k[5] == P("meta_l", false));
    CHECK(k[6] == P("shift", true) && k[7] == P("alt_r", true));
    CHECK(paste_keys({}).size() == 4);
    CHECK(is_modifier_qcode("alt_r") && is_modifier_qcode("shift") && !is_modifier_qcode("caps_lock") && !is_modifier_qcode("v"));
    return 0;
}

static int helper_script_marks_transient() {
    const std::string s = kTextHelperScript;
    CHECK(s.find("org.nspasteboard.TransientType") != std::string::npos);
    CHECK(s.find("org.nspasteboard.ConcealedType") != std::string::npos);
    CHECK(s.find("finally { restore(); }") != std::string::npos);   // stdin EOF (and any error): restored
    CHECK(s.find("else out(\"err\")") != std::string::npos);
    const std::string cmd = text_helper_command();
    CHECK(cmd.find("stat -f %Su /dev/console)\" = wsm &&") != std::string::npos);
    CHECK(cmd.find("count=" + std::to_string(s.size()) + " ") != std::string::npos);
    return 0;
}

static int watcher_skips_transient() {
    for (bool quiet : {false, true}) {
        const std::string w = window_script(quiet, true);   // textInput on
        const auto t = w.find("org.nspasteboard.TransientType"), k = w.find("pbKey = key");
        CHECK(t != std::string::npos && k != std::string::npos && t < k);
        CHECK(window_script(quiet).find("TransientType") == std::string::npos);   // off: as before N2b (review M1)
    }
    return 0;
}

int main() {
    if (chunks() || keys_after_text_wait() || paste_releases_held_modifiers() || helper_script_marks_transient() ||
        watcher_skips_transient())
        return 1;
    std::cout << "ok\n";
    return 0;
}
