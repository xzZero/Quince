#pragma once
#include "wsm/guest_app_path.hpp"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {
inline uint32_t recovery_script_cksum(const std::string& text) {
    uint32_t crc = 0;
    auto byte = [&](uint8_t value) {
        crc ^= static_cast<uint32_t>(value) << 24;
        for (int i = 0; i < 8; ++i) crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04c11db7u : 0);
    };
    for (unsigned char c : text) byte(c);
    for (size_t n = text.size(); n; n >>= 8) byte(static_cast<uint8_t>(n));
    return ~crc;
}

// wsm_crc < file prints the file's POSIX CRC and length ("<crc> <bytes>"), as
// recovery_script_cksum computes them. Uses only Bash 3.2 builtins: Recovery may omit both base64
// and cksum executables.
inline constexpr const char* kWsmCrcFn =
        "wsm_crc(){\n"
        "local LC_ALL=C c b i n=0 v=0 l;\n"
        "while IFS= read -r -n 1 c; do\n"
        "if [ -z \"$c\" ]; then b=10; else printf -v b '%d' \"'$c\"; fi;\n"
        "v=$((v^(b<<24)));\n"
        "for ((i=0;i<8;i++)); do v=$((((v<<1)^((v&2147483648)?79764919:0))&4294967295)); done;\n"
        "n=$((n+1)); done;\n"
        "l=$n; while [ \"$l\" -gt 0 ]; do\n"
        "v=$((v^((l&255)<<24)));\n"
        "for ((i=0;i<8;i++)); do v=$((((v<<1)^((v&2147483648)?79764919:0))&4294967295)); done;\n"
        "l=$((l>>8)); done; printf '%u %u' \"$((~v&4294967295))\" \"$n\";\n"
        "};\n";

// Keep physical input lines short and verify POSIX CRC/length before execution.
inline std::string recovery_script_transfer(const std::string& script, const std::string& path) {
    const auto destination = guest_shell_quote(path);
    // One { ... } group, so `prev && <this> && next` still stops at prev (the function definition
    // alone would end the && list).
    std::string command = "{ " + std::string(kWsmCrcFn) + "{\n";
    // Open the destination once instead of typing its path for every chunk.
    // Bound the escaped line length as well as the original payload length.
    for (size_t i = 0; i < script.size();) {
        size_t count = std::min<size_t>(320, script.size() - i);
        auto quoted = guest_shell_quote(script.substr(i, count));
        while (quoted.size() > 384) quoted = guest_shell_quote(script.substr(i, --count));
        command += "printf %s " + quoted + " &&\n";
        i += count;
    }
    command += ":\n} > " + destination + " &&\n";
    command += "set -- $(wsm_crc < " + destination + ") &&\n";
    command += "[ \"$1:$2\" = \"" + std::to_string(recovery_script_cksum(script)) + ":" + std::to_string(script.size()) + "\" ] || "
               "{ echo 'Recovery script transfer verification failed; no installer commands were executed.' >&2; false; }; }";
    return command;
}

// Colour-coded result channel. Recovery has no network and no shared disk, so a command's
// outcome is reported by painting Terminal's window: green (success), red (failure), and blue
// (P3 R1: the command was parsed and has started). The host reads it from a QMP screendump.
// Typed before every Recovery command (Terminal may have been reopened), so kept short: each
// character is a keystroke through the virtual USB keyboard.
inline constexpr const char* kRecoveryColourFns =
    "F(){ printf \"\\033[$1m\\033[2J\\033[3J\\033[H\";i=0;while [ $i -lt 40 ];do printf '%130s\\n' '';i=$((i+1));done;printf '\\033[0m';};"
    "G(){ F 42;};R(){ F 41;};A(){ F 44;};";

enum class Verdict { None, Green, Red, Ack };

inline Verdict read_verdict(const std::vector<uint8_t>& px, int w, int h) {
    size_t green = 0, red = 0, blue = 0, total = static_cast<size_t>(w) * h;
    if (w <= 0 || h <= 0 || px.size() < total * 3) return Verdict::None;
    for (size_t i = 0; i < total; i += 3) {
        int r = px[i * 3], g = px[i * 3 + 1], b = px[i * 3 + 2];
        // Relative, so any Terminal theme works (Tahoe's Recovery paints a muted 108,170,113).
        if (g > 120 && g > r + 40 && g > b + 40) ++green;
        else if (r > 140 && r > g + 50 && r > b + 50) ++red;
        // Tahoe's muted blue is 109,150,179: only ~29 above green (A2-8 T2).
        else if (b > 120 && b > r + 40 && b > g + 20) ++blue;
    }
    double gf = green / (total / 3.0), rf = red / (total / 3.0), bf = blue / (total / 3.0);
    if (gf > 0.04 && gf > rf) return Verdict::Green;
    if (rf > 0.04) return Verdict::Red;
    if (bf > 0.04) return Verdict::Ack;
    return Verdict::None;
}

// The line typed for one Recovery command. Bash runs nothing until the whole ( ... ) && G || R
// list is parsed, so A (blue) as its first statement proves no keystroke was lost: a dropped quote
// leaves Bash at a "> " continuation prompt and the screen never turns blue (L-18).
inline std::string ack_wrapped(std::string_view cmd, std::string_view failure_log = {}) {
    const std::string failure = failure_log.empty() ? "R" :
        "{ R; printf '\\033[H'; tail -n 20 '" + std::string(failure_log) + "'; }";
    return std::string(kRecoveryColourFns) + " printf '\\033[0m'; printf '\\033[2J\\033[3J\\033[H';\n( A; " +
           std::string(cmd) + "\n) && G || " + failure;
}

// How a typed Recovery command went: type() clears the screen and types the line, interrupt()
// sends Ctrl+C, acked() waits (up to its own timeout) for any verdict colour.
struct RecoveryTyping {
    std::function<bool()> type;
    std::function<bool()> interrupt;
    std::function<bool()> acked;
};
enum class TypeResult { Accepted, Retyped, Refused, SendFailed };

// No ack: Ctrl+C (ends a continuation prompt), then retype once. A second miss is a refusal.
inline TypeResult type_with_ack(const RecoveryTyping& io) {
    if (!io.type()) return TypeResult::SendFailed;
    if (io.acked()) return TypeResult::Accepted;
    io.interrupt();
    if (!io.type()) return TypeResult::SendFailed;
    return io.acked() ? TypeResult::Retyped : TypeResult::Refused;
}

// Sets S to <volumes>/WSMPAYLOAD/<name> on the WSMPAYLOAD stick; succeeds only when it found it.
// No other volume is searched (security review L6). Sequoia's Recovery (15.6.1, V2 T2) attaches the
// FAT stick but mounts it neither by itself nor with `diskutil mount`; `mount -t msdos` (which
// loads msdosfs.kext) does, so the stick is then mounted read-only at <mount_dir> by its label. A
// second call finds it mounted there already.
inline std::string stick_find_command(std::string_view name, std::string_view volumes,
                                      std::string_view mount_dir = "/tmp/wsmstick") {
    const std::string n(name), m = guest_shell_quote(std::string(mount_dir));
    return "{ S=$(ls " + std::string(volumes) + "/WSMPAYLOAD/" + n + " 2>/dev/null); [ -n \"$S\" ] || { "
           "D=$(diskutil info WSMPAYLOAD 2>/dev/null | sed -n 's/^ *Device Node: *//p'); "
           "[ -n \"$D\" ] && mkdir -p " + m + " && mount -t msdos -o rdonly \"$D\" " + m + " 2>/dev/null; "
           "S=$(ls " + m + "/" + n + " 2>/dev/null); }; [ -n \"$S\" ]; }";
}

// Copies <name> from the setup stick to <dest>; fails when no stick holds it. The script itself
// is never typed (P3 R1), only this line. The copy must have the CRC and length of `expected`,
// the bytes the host put on the stick, as a typed script must (security review L6); otherwise
// <dest> is removed and the command fails.
inline std::string stick_copy_command(std::string_view name, std::string_view volumes, std::string_view dest,
                                      const std::string& expected, std::string_view mount_dir = "/tmp/wsmstick") {
    const std::string d = guest_shell_quote(std::string(dest));
    return "{ " + std::string(kWsmCrcFn) + stick_find_command(name, volumes, mount_dir) + " && cp \"$S\" " + d + " &&\n" +
           "{ set -- $(wsm_crc < " + d + "); [ \"$1:$2\" = \"" + std::to_string(recovery_script_cksum(expected)) + ":" +
           std::to_string(expected.size()) + "\" ] || "
           "{ rm -f " + d + "; echo 'Setup stick script verification failed; no installer commands were executed.' >&2; false; }; }; }";
}
}
