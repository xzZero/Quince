// P3 W5: the clipboard both ways, with fakes only: pipes, FakeSink, wsmac_fake_ssh. No compositor, no session clipboard.
#include "wsm/clipboard_bridge.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/window_streamer.hpp"

#include "support/fake_sink.hpp"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace wsm::runtime;
using wsm::desktop::FakeSink;

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; ++failures; } \
} while (0)

namespace {

fs::path temp_root(const std::string& tag) {
    const char* t = std::getenv("TMPDIR");
    fs::path p = fs::path(t && *t ? t : ".") / ("quince-clip-" + tag + "-" + std::to_string(getpid()));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

template <class F> bool wait_until(F f, int ms) {
    for (int i = 0; i < ms / 10; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

GuestLink idle_link() { return GuestLink([] { return std::optional<GuestSsh>(); }, [](const GuestSsh&) { return 1; }); }

std::string b64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < in.size(); i += 3) {
        const uint32_t v = uint8_t(in[i]) << 16 | (i + 1 < in.size() ? uint8_t(in[i + 1]) << 8 : 0) | (i + 2 < in.size() ? uint8_t(in[i + 2]) : 0);
        o += t[v >> 18]; o += t[(v >> 12) & 63];
        o += i + 1 < in.size() ? t[(v >> 6) & 63] : '='; o += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return o;
}

// A pipe whose write end gets `n` bytes of c from a thread; returns the read end.
int fed_pipe(size_t n, std::thread& writer, char c = 'a') {
    int fds[2];
    if (::pipe(fds) != 0) return -1;
    writer = std::thread([w = fds[1], n, c] {
        const std::string chunk(65536, c);
        for (size_t left = n; left;) {
            const ssize_t k = ::write(w, chunk.data(), std::min(left, chunk.size()));
            if (k <= 0) break;
            left -= size_t(k);
        }
        ::close(w);
    });
    return fds[0];
}

bool has_call(const FakeSink& s, const std::string& prefix) {
    for (const auto& c : s.calls()) if (c.rfind(prefix, 0) == 0) return true;
    return false;
}

} // namespace

void test_pure() {
    CHECK(pick_text_mime({"text/html", "text/plain;charset=utf-8"}) == std::string("text/plain;charset=utf-8"));
    CHECK(pick_text_mime({"text/plain", "UTF8_STRING"}) == std::string("UTF8_STRING"));
    CHECK(!pick_text_mime({"image/png"}));
    CHECK(!pick_text_mime({"text/plain", "x-kde-passwordManagerHint"}));   // password_hint_skipped
    CHECK(valid_utf8("\xc3\xa9"));
    CHECK(!valid_utf8("\xc3"));
    CHECK(!valid_utf8("\xed\xa0\x80"));   // a surrogate
    ClipboardEcho e;   // clipboard_echo
    CHECK(e.to_host("a"));
    CHECK(!e.to_guest("a"));
    CHECK(e.to_guest("b"));
}

void test_cap_host() {   // clipboard_cap_host
    std::string logged;
    int delivered = 0;
    const auto log = [&](const std::string& m) { logged += m; };
    const auto deliver = [&](std::string) { ++delivered; };
    std::thread w;
    CHECK(!deliver_selection(fed_pipe(kClipboardMax + 1, w, 'S'), deliver, log));
    w.join();
    CHECK(delivered == 0);
    CHECK(logged == "clipboard: dropped 1000001+ bytes");   // sizes only, never the content
    logged.clear();
    CHECK(deliver_selection(fed_pipe(kClipboardMax, w), deliver, log));
    w.join();
    CHECK(delivered == 1 && logged.empty());
    // invalid UTF-8 and a writer that never finishes (the 2 s limit, here 100 ms) are dropped too.
    int fds[2];
    CHECK(::pipe(fds) == 0);
    CHECK(::write(fds[1], "\xed\xa0\x80", 3) == 3);
    ::close(fds[1]);
    CHECK(!deliver_selection(fds[0], deliver, log));
    CHECK(::pipe(fds) == 0);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!deliver_selection(fds[0], deliver, log, 100));
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    ::close(fds[1]);
    CHECK(delivered == 1);
}

GuestSsh fake_ssh(const fs::path& root) {
    std::ofstream(root / "known_hosts") << "quince-guest ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIExampleOnlyNotAKey\n";
    GuestSsh g;
    g.ssh_exe = WSMAC_FAKE_SSH;
    g.key = root / "id_ed25519";
    g.known_hosts = root / "known_hosts";
    g.port = 54299;
    return g;
}

void test_guest_to_host() {   // clipboard_cap_guest and the C line path
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("g2h");
    WindowStreamer ws(sink, root.string(), [] { return std::optional<GuestSsh>(); }, link);
    ws.handle_watch_line("S 64 48");
    CHECK(parse_watch_line("C " + b64(std::string(kClipboardMax + 1, 'a'))).kind == WatchEvent::Bad);
    ws.handle_watch_line("C " + b64(std::string(kClipboardMax + 1, 'a')));
    CHECK(!has_call(sink, "clipboard"));
    ws.handle_watch_line("C " + b64("h\xc3\xa9llo"));
    CHECK(has_call(sink, "clipboard h\xc3\xa9llo"));
    sink.clear();
    ws.handle_watch_line("C " + b64("h\xc3\xa9llo"));   // the same text again: an echo
    CHECK(!has_call(sink, "clipboard"));
    ws.set_clipboard_enabled(false);   // off: the guest's next C line is dropped
    ws.handle_watch_line("C " + b64("second"));
    CHECK(!has_call(sink, "clipboard"));
    ws.set_clipboard_enabled(true);
    ws.handle_watch_line("C " + b64("third"));
    CHECK(has_call(sink, "clipboard third"));
    ws.stop();
    fs::remove_all(root);
}

void test_host_to_guest() {   // the paste through wsmac_fake_ssh
    FakeSink sink;
    GuestLink link = idle_link();
    const auto root = temp_root("h2g");
    const GuestSsh g = fake_ssh(root);
    const auto log = root / "ssh.log";
    ::setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
    WindowStreamer ws(sink, root.string(), [g] { return std::optional<GuestSsh>(g); }, link);
    ws.handle_watch_line("S 64 48");
    const std::string text = "p4ss 'w\"rd' $(x)\nh\xc3\xa9llo";
    ws.set_guest_clipboard(text);
    const auto read_log = [&] { std::ifstream f(log); std::stringstream s; s << f.rdbuf(); return s.str(); };
    CHECK(wait_until([&] { return read_log().find("--end--") != std::string::npos; }, 5000));
    const std::string out = read_log();
    const size_t in = out.find("--stdin--\n"), end = out.find("--end--");
    CHECK(in != std::string::npos && end != std::string::npos);
    CHECK(out.substr(0, in).find("pbcopy") != std::string::npos);
    CHECK(out.substr(0, in).find("p4ss") == std::string::npos);   // never in argv
    CHECK(out.substr(in + 10, end - in - 10) == text);   // byte-exact
    // Off, invalid UTF-8 and an echo send nothing more.
    fs::remove(log);
    ws.set_clipboard_enabled(false);
    ws.set_guest_clipboard("not while off");
    ws.set_clipboard_enabled(true);
    ws.set_guest_clipboard("\xed\xa0\x80");
    ws.set_guest_clipboard(text);   // the same text again
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!fs::exists(log));
    ::unsetenv("WSMAC_FAKE_SSH_LOG");
    ws.stop();
    fs::remove_all(root);
}

void test_setting() {   // /api/settings/clipboard's state file (the route itself is built in W7)
    const auto root = temp_root("flag");
    const auto off = root / "runtime" / "config" / "clipboard-off";
    CHECK(clipboard_flag_on(off));
    CHECK(set_clipboard_flag(off, false) && !clipboard_flag_on(off));
    CHECK(set_clipboard_flag(off, true) && clipboard_flag_on(off));
    fs::remove_all(root);
}

void test_selection_order() {   // W5 review I1: a slow older read finishing after a newer one must not win
    SelectionSeq seq;
    std::string winner;
    const uint64_t older = seq.next(), newer = seq.next();
    std::thread slow([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        seq.run_if_latest(older, [&] { winner = "older"; });
    });
    CHECK(seq.run_if_latest(newer, [&] { winner = "newer"; }));
    slow.join();
    CHECK(winner == "newer");
    const uint64_t cleared = seq.next();   // a cleared selection also outdates a read in flight
    CHECK(!seq.run_if_latest(newer, [&] { winner = "stale"; }) && winner == "newer");
    CHECK(seq.run_if_latest(cleared, [] {}));
}

int main() {
    test_pure();
    test_cap_host();
    test_guest_to_host();
    test_host_to_guest();
    test_setting();
    test_selection_order();
    if (failures) { std::cerr << failures << " check(s) failed\n"; return 1; }
    std::cout << "quince_clipboard_tests passed\n";
    return 0;
}
