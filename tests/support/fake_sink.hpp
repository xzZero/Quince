#pragma once
// P3 W1: a WindowSink that records every call as one line, for the streamer tests (W2 to W7).
#include <wsm/window_sink.hpp>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace wsm::desktop {

class FakeSink final : public WindowSink {
public:
    bool present_result = true;   // what present() answers
    std::atomic<float> scale{1.0f};   // set_ui_scale runs on the streamer's threads

    void upsert(const WinDesc& d) override {
        log("upsert " + std::to_string(d.id) + " " + d.app_id + " " + std::to_string(d.w_pt) + "x" + std::to_string(d.h_pt));
        std::lock_guard<std::mutex> l(mu_);
        descs_[d.id] = d;
    }
    void destroy(uint64_t id) override { log("destroy " + std::to_string(id)); }
    bool present(uint64_t id, int w_px, int h_px, int, const uint8_t*, Rect r) override {
        log("present " + std::to_string(id) + " " + std::to_string(w_px) + "x" + std::to_string(h_px) + " dirty " +
            std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.w) + "x" + std::to_string(r.h));
        std::lock_guard<std::mutex> l(mu_);
        (present_result ? stats_[id].presented : stats_[id].skipped)++;
        return present_result;
    }
    float ui_scale() const override { return scale; }
    void set_ui_scale(float k) override { scale = k; log("scale " + std::to_string(int(k * 100))); }
    void set_state(uint64_t id, WinState s) override {
        static const char* const names[] = {"normal", "minimized", "maximized", "fullscreen"};
        log("state " + std::to_string(id) + " " + names[static_cast<int>(s)]);
    }
    void move_by_user(uint64_t id) override { log("move " + std::to_string(id)); }
    void activate(uint64_t id, const std::string& token) override { log("activate " + std::to_string(id) + " " + token); }
    void set_clipboard_text(const std::string& utf8) override { log("clipboard " + utf8); }
    void inhibit_shortcuts(bool on) override { log(on ? "inhibit on" : "inhibit off"); }
    Stats stats(uint64_t id) const override {
        std::lock_guard<std::mutex> l(mu_);
        auto it = stats_.find(id);
        return it == stats_.end() ? Stats{} : it->second;
    }

    std::vector<std::string> calls() const { std::lock_guard<std::mutex> l(mu_); return calls_; }
    void clear() { std::lock_guard<std::mutex> l(mu_); calls_.clear(); }
    // W2: the last WinDesc upserted for id (title, popup, parent), and stats() answers.
    WinDesc desc(uint64_t id) const { std::lock_guard<std::mutex> l(mu_); auto it = descs_.find(id); return it == descs_.end() ? WinDesc{} : it->second; }
    void set_stats(uint64_t id, Stats s) { std::lock_guard<std::mutex> l(mu_); stats_[id] = s; }

private:
    void log(std::string s) { std::lock_guard<std::mutex> l(mu_); calls_.push_back(std::move(s)); }
    mutable std::mutex mu_;
    std::vector<std::string> calls_;
    std::map<uint64_t, Stats> stats_;
    std::map<uint64_t, WinDesc> descs_;
};

} // namespace wsm::desktop
