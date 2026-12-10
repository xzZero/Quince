#pragma once
// P5 W1: where setup sleeps. Provisioner::pause_ms adds the time it actually slept under its
// caller's source line; at the end of a setup the top entries go to the setup log.
#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace wsm::runtime {

class SleepLedger {
public:
    void add(uint32_t line, uint32_t ms) {
        std::lock_guard<std::mutex> l(mu_);
        totals_[line] += ms;
    }
    // Totals per line, largest first; equal totals by line, ascending.
    std::vector<std::pair<uint32_t, uint64_t>> top(size_t n) const {
        std::vector<std::pair<uint32_t, uint64_t>> v;
        {
            std::lock_guard<std::mutex> l(mu_);
            v.assign(totals_.begin(), totals_.end());
        }
        std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (v.size() > n) v.resize(n);
        return v;
    }
    void clear() {
        std::lock_guard<std::mutex> l(mu_);
        totals_.clear();
    }

private:
    mutable std::mutex mu_;
    std::map<uint32_t, uint64_t> totals_;   // ordered by line, so stable_sort keeps ties ascending
};

// "[sleeps] provisioner.cpp:673 15s, provisioner.cpp:430 2s" (one decimal under 10 s); empty
// when nothing slept.
inline std::string sleep_ledger_line(const std::vector<std::pair<uint32_t, uint64_t>>& top) {
    if (top.empty()) return {};
    std::string out = "[sleeps]";
    for (size_t i = 0; i < top.size(); ++i) {
        const uint64_t ms = top[i].second;
        std::string secs = ms >= 10000 ? std::to_string((ms + 500) / 1000)
                                       : std::to_string(ms / 1000) + "." + std::to_string((ms % 1000) / 100);
        out += (i ? ", " : " ") + std::string("provisioner.cpp:") + std::to_string(top[i].first) + " " + secs + "s";
    }
    return out;
}

} // namespace wsm::runtime
