#pragma once
// wsmac-bench's pure parts (P5 H1): summaries, the gain rule, and the parsers for wsmacd's
// diagnostics and the setup log. Header-only, no Win32, so the host tests cover all of it.
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <istream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace wsmac::bench {

struct Summary {
    size_t n = 0;
    double min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0, mean = 0;
};

// Nearest-rank percentiles; an empty input gives all zeros and n == 0.
inline Summary summarize(std::vector<double> samples) {
    Summary s;
    if (samples.empty()) return s;
    std::sort(samples.begin(), samples.end());
    const auto rank = [&](double p) { return samples[static_cast<size_t>(std::ceil(p * samples.size())) - 1]; };
    s.n = samples.size();
    s.min = samples.front();
    s.max = samples.back();
    s.p50 = rank(0.50);
    s.p95 = rank(0.95);
    s.p99 = rank(0.99);
    double sum = 0;
    for (double v : samples) sum += v;
    s.mean = sum / samples.size();
    return s;
}

// The P5 gain rule's noise band: max(5 %, (highest run median - lowest) / middle run median).
// Fewer than 2 runs give 5 %.
inline double noise_band(std::vector<double> run_medians) {
    if (run_medians.size() < 2) return 0.05;
    std::sort(run_medians.begin(), run_medians.end());
    const double middle = run_medians[run_medians.size() / 2];
    if (middle == 0) return 0.05;
    return std::max(0.05, (run_medians.back() - run_medians.front()) / middle);
}

enum class Verdict { Gain, NoGain, Regression };

// A gain only beyond the band; a change beyond the band the other way is a regression.
inline Verdict compare(double base_median, double after_median, double band, bool lower_is_better) {
    if (base_median == 0) return Verdict::NoGain;
    const double change = (after_median - base_median) / base_median;   // > 0: the value went up
    const double better = lower_is_better ? -change : change;
    if (better > band) return Verdict::Gain;
    if (-better > band) return Verdict::Regression;
    return Verdict::NoGain;
}

// Review Focus 1: launch time counts only when the launched app's own window (by bundle id) has
// presented a frame. windows: /api/stream/windows (an array, or {"windows":[...]}).
inline std::optional<double> launch_ms(const nlohmann::json& windows, std::string_view bundle, double elapsed_ms) {
    const nlohmann::json& list = windows.is_object() && windows.contains("windows") ? windows["windows"] : windows;
    if (!list.is_array()) return std::nullopt;
    for (const auto& w : list)
        if (w.is_object() && w.value("bundle", std::string()) == bundle && w.value("presented", 0ull) > 0) return elapsed_ms;
    return std::nullopt;
}

// Review Focus 2: /api/stream/latency keeps only its last value; a sample counts only when the
// sample counter moved since the reading before the key.
inline std::optional<double> fresh_latency(const nlohmann::json& before, const nlohmann::json& after) {
    if (!before.is_object() || !after.is_object() || !after.contains("input_to_frame_ms")) return std::nullopt;
    if (after.value("input_samples", 0ull) <= before.value("input_samples", 0ull)) return std::nullopt;
    if (!after["input_to_frame_ms"].is_number()) return std::nullopt;
    return after["input_to_frame_ms"].get<double>();
}

// Seconds spent in each setup state of the last setup in logs\provision.log. State lines are
// "HH:MM:SS [<state>] ..." with a state name of provisioner.cpp's prov_state_name; others are
// skipped. A [preparing] line after another state, or the first state line after [ready] or
// [failed], starts a new setup. Each state lasts until the next state line; a time earlier than
// the one before means midnight passed (+24 h).
inline std::map<std::string, double> setup_phase_seconds(std::istream& provision_log) {
    static const std::set<std::string> kStates = {"preparing", "downloading", "creating", "booting", "disk", "copying",
                                                  "installing", "first_boot", "finishing", "ready", "failed"};
    struct Line { std::string state; long t; };
    std::vector<Line> lines;
    std::string text;
    while (std::getline(provision_log, text)) {
        if (!text.empty() && text.back() == '\r') text.pop_back();
        int h = 0, m = 0, s = 0;
        if (text.size() < 12 || text[2] != ':' || text[5] != ':' || text[8] != ' ' || text[9] != '[') continue;
        try {
            h = std::stoi(text.substr(0, 2)); m = std::stoi(text.substr(3, 2)); s = std::stoi(text.substr(6, 2));
        } catch (...) { continue; }
        const auto end = text.find(']', 10);
        if (end == std::string::npos) continue;
        const std::string state = text.substr(10, end - 10);
        if (!kStates.count(state)) continue;
        lines.push_back({state, h * 3600L + m * 60L + s});
    }
    size_t start = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string prev = i ? lines[i - 1].state : std::string();
        if ((lines[i].state == "preparing" && prev != "preparing") || prev == "ready" || prev == "failed") start = i;
    }
    std::map<std::string, double> out;
    long day = 0;
    for (size_t i = start; i + 1 < lines.size(); ++i) {
        if (lines[i].state == "ready" || lines[i].state == "failed") break;
        long a = lines[i].t + day, b = lines[i + 1].t + day;
        if (b < a) { day += 24 * 3600; b += 24 * 3600; }
        out[lines[i].state] += static_cast<double>(b - a);
    }
    return out;
}

// The guest's 1-minute load from `sysctl -n vm.loadavg` ("{ 1.23 1.10 0.98 }"), -1 when unknown.
// The text may hold the quince CLI's own stderr lines (they share the pipe), so the first line
// that parses wins.
inline double parse_guest_load(const std::string& text) {
    std::istringstream in(text);
    double a = -1;
    for (std::string line; std::getline(in, line);)
        if (std::sscanf(line.c_str(), " { %lf", &a) == 1) return a;
    return -1;
}

// --settle (P5-bench README, "the guest settled"): wait at least min_s, then until the guest's
// 1-minute load < threshold, polling every poll_s, at most max(min_s, max_s) in all. An unknown
// load (-1) is not settled. min_s <= 0: no wait. Returns the seconds waited (env.settle_wait_s).
template <class Now, class Sleep, class Load>
double settle_wait(double min_s, double max_s, double threshold, double poll_s, Now now, Sleep sleep_s, Load load) {
    if (min_s <= 0) return 0;
    const double t0 = now();
    sleep_s(min_s);
    for (;;) {
        const double l = load(), t = now() - t0;
        if ((l >= 0 && l < threshold) || t >= max_s) return t;
        sleep_s(std::min(poll_s, max_s - t));
    }
}

} // namespace wsmac::bench
