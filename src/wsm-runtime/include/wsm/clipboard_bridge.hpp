#pragma once
// P3 W5: the clipboard's pure parts (replaces WSMac's Win32 ClipboardBridge, which is deleted). Text only
// (L-304). WaylandHost reads the host selection and offers the guest's text; WindowStreamer moves it
// to and from the Mac. Everything from the guest or the host is untrusted: capped, UTF-8 checked, never run.
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

inline constexpr size_t kClipboardMax = 1000000;     // WSMac's cap, both ways
inline constexpr const char* kGuestPasteCommand = "LANG=en_US.UTF-8 /usr/bin/pbcopy";   // the text goes on stdin

// The first of "text/plain;charset=utf-8", "UTF8_STRING", "text/plain" offered; nullopt when none,
// or when "x-kde-passwordManagerHint" is offered (password managers mark secrets with it).
inline std::optional<std::string> pick_text_mime(const std::vector<std::string>& offered) {
    const auto has = [&](std::string_view m) { for (const auto& o : offered) if (o == m) return true; return false; };
    if (has("x-kde-passwordManagerHint")) return std::nullopt;
    for (const char* m : {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"})
        if (has(m)) return std::string(m);
    return std::nullopt;
}

bool valid_utf8(std::string_view);   // window_streamer.cpp: no overlong forms, surrogates or > U+10FFFF

// Orders host selection reads (W5 review I1): each change takes a number on arrival; a reader hands its
// result over only while its number is still the latest, so a slow older read never overwrites a newer
// one. The callback runs under the lock: it must not block (HostEvents rule).
class SelectionSeq {
public:
    uint64_t next() { std::lock_guard<std::mutex> l(mu_); return ++n_; }
    bool run_if_latest(uint64_t seq, const std::function<void()>& f) {
        std::lock_guard<std::mutex> l(mu_);
        if (seq != n_) return false;
        f();
        return true;
    }
private:
    std::mutex mu_;
    uint64_t n_ = 0;
};

class ClipboardEcho {   // suppresses the copy that comes straight back (compared by hash and size)
public:
    bool to_guest(const std::string& text) { return note(text); }   // false: this text just came from the guest
    bool to_host(const std::string& text) { return note(text); }    // false: this text just came from the host
private:
    bool note(const std::string& t) {
        const size_t h = std::hash<std::string_view>{}(t);
        std::lock_guard<std::mutex> l(mu_);
        if (set_ && h == hash_ && t.size() == len_) return false;
        set_ = true; hash_ = h; len_ = t.size();
        return true;
    }
    std::mutex mu_;
    bool set_ = false;
    size_t hash_ = 0, len_ = 0;
};

// Reads fd (and closes it) for at most timeout_ms and cap + 1 bytes, then hands valid UTF-8 text to
// deliver. Runs on a worker thread, never the Wayland thread. The log lines carry sizes only.
inline bool deliver_selection(int fd, const std::function<void(std::string)>& deliver,
                              const std::function<void(const std::string&)>& log,
                              int timeout_ms = 2000, size_t cap = kClipboardMax) {
    std::string text;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    char buf[65536];
    bool eof = false, timeout = false;
    while (text.size() <= cap && !eof) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) { timeout = true; break; }
        pollfd p{fd, POLLIN, 0};
        const int r = ::poll(&p, 1, static_cast<int>(left));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { timeout = true; break; }
        const ssize_t n = ::read(fd, buf, std::min(sizeof buf, cap + 1 - text.size()));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) eof = true; else text.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    if (text.size() > cap) { log("clipboard: dropped " + std::to_string(text.size()) + "+ bytes"); return false; }
    if (timeout) { log("clipboard: host selection timed out"); return false; }
    if (text.empty()) return false;
    if (!valid_utf8(text)) { log("clipboard: dropped invalid UTF-8 (" + std::to_string(text.size()) + " bytes)"); return false; }
    deliver(std::move(text));
    return true;
}

// The setting (clipboard-off beside the other runtime config): on unless the file exists.
inline bool clipboard_flag_on(const std::filesystem::path& off_file) { return !std::filesystem::exists(off_file); }
// True when the file now matches `enabled`.
inline bool set_clipboard_flag(const std::filesystem::path& off_file, bool enabled) {
    std::error_code ec;
    if (enabled) std::filesystem::remove(off_file, ec);
    else {
        std::filesystem::create_directories(off_file.parent_path(), ec);
        std::ofstream(off_file) << "off\n";
    }
    return std::filesystem::exists(off_file) != enabled;
}

} // namespace wsm::runtime
