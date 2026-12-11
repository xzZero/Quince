// P5 H1: wsmac-bench's pure parts (summaries, gain rule, diagnostics and setup-log parsers).
#include "wsmac_bench/stats.hpp"

#include <iostream>
#include <sstream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsmac::bench;
using json = nlohmann::json;

int main() {
    auto s = summarize({5, 1, 3, 2, 4});
    CHECK(s.n == 5 && s.min == 1 && s.p50 == 3 && s.max == 5 && s.mean == 3 && s.p95 == 5);
    CHECK(summarize({}).n == 0 && summarize({}).max == 0);
    CHECK(summarize({7}).p99 == 7);
    CHECK(noise_band({100, 104, 110}) > 0.09 && noise_band({100, 101, 102}) == 0.05 && noise_band({100}) == 0.05);
    CHECK(compare(100, 80, 0.05, true) == Verdict::Gain && compare(100, 97, 0.05, true) == Verdict::NoGain &&
          compare(100, 120, 0.05, true) == Verdict::Regression);
    CHECK(compare(30, 40, 0.05, false) == Verdict::Gain && compare(30, 20, 0.05, false) == Verdict::Regression);   // fps: higher is better

    // launch_result_needs_matching_bundle
    auto w = json::parse(R"([{"bundle":"com.apple.Terminal","presented":0},{"bundle":"com.apple.calculator","presented":3}])");
    CHECK(!launch_ms(w, "com.apple.Terminal", 900));
    CHECK(*launch_ms(w, "com.apple.calculator", 900) == 900);
    CHECK(*launch_ms(json{{"windows", w}}, "com.apple.calculator", 5) == 5);
    CHECK(!launch_ms(json::object(), "com.apple.calculator", 5));

    // stale_latency_sample_rejected
    CHECK(!fresh_latency(json{{"input_samples", 7}, {"input_to_frame_ms", 30}}, json{{"input_samples", 7}, {"input_to_frame_ms", 30}}));
    CHECK(*fresh_latency(json{{"input_samples", 7}}, json{{"input_samples", 8}, {"input_to_frame_ms", 41}}) == 41);
    CHECK(!fresh_latency(json{{"input_samples", 7}}, json{{"input_samples", 8}}));

    std::istringstream log("10:00:00 [preparing] Preparing\n10:05:00 [downloading] Getting macOS\n10:35:00 [ready] Done\n");
    auto ph = setup_phase_seconds(log);
    CHECK(ph["preparing"] == 300 && ph["downloading"] == 1800 && !ph.count("ready"));
    // Only the last setup counts; plain lines and [sleeps] are skipped; midnight wraps.
    std::istringstream two("09:00:00 [preparing] old\n09:10:00 [failed] x\n23:50:00 [preparing] Preparing\n"
                           "23:55:00 note without a state\n23:58:00 [installing] Installing — 40%\n"
                           "00:08:00 [installing] Installing — 90%\n00:10:00 [sleeps] provisioner.cpp:430 12s\n"
                           "00:20:00 [ready] Done\r\n");
    auto ph2 = setup_phase_seconds(two);
    CHECK(ph2["preparing"] == 480 && ph2["installing"] == 1320 && ph2.size() == 2);
    std::istringstream none("");
    CHECK(setup_phase_seconds(none).empty());
    std::cout << "wsmac_bench_tests passed\n";
    return 0;
}
