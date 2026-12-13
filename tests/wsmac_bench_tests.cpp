// P5 H1: wsmac-bench's pure parts (summaries, gain rule, diagnostics and setup-log parsers).
#include "wsmac_bench/procfs.hpp"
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

    // P5 H1 (Quince): /proc and /sys parsers of quince-bench.
    auto ps = parse_proc_stat("4242 (CPU 0/KVM) S 1 2 3 4 5 6 7 8 9 10 120 30 0 0");
    CHECK(ps && ps->comm == "CPU 0/KVM" && ps->utime == 120 && ps->stime == 30);
    auto pp = parse_proc_stat("7 (a) b) R 1 2 3 4 5 6 7 8 9 10 5 6 0 0");   // proc_stat_comm_with_paren
    CHECK(pp && pp->comm == "a) b" && pp->state == 'R' && pp->utime == 5);
    CHECK(!parse_proc_stat("garbage"));
    CHECK(!parse_proc_stat("7 (a) R 1 2"));   // too few fields
    std::istringstream io("rchar: 1\nwrite_bytes: 4096\n"); CHECK(parse_proc_io_write_bytes(io) == 4096);
    std::istringstream sm("Rss: 100 kB\nAnonHugePages:        0 kB\n");
    CHECK(*parse_kb_field(sm, "AnonHugePages") == 0);
    std::istringstream st("VmRSS:\t  2048 kB\nRssAnon:\t 1024 kB\n");
    CHECK(*parse_kb_field(st, "RssAnon") == 1024);
    std::istringstream st2("VmRSS:\t  2048 kB\n");
    CHECK(!parse_kb_field(st2, "VmRS"));   // the whole key, not a prefix
    std::istringstream ds("   8       0 sda 10 0 800 5 20 0 1600 7 0 30 12\n");
    auto d = parse_diskstats(ds, "sda"); CHECK(d && d->sectors_read == 800 && d->sectors_written == 1600 && d->io_ms == 30);
    std::istringstream ds2("   8       1 sda1 10 0 800 5 20 0 1600 7 0 30 12\n");
    CHECK(!parse_diskstats(ds2, "sda"));
    CHECK(cpu_percent(100, 1.0, 100) == 100.0);
    CHECK(cpu_percent(50, 0.0, 100) == -1.0);
    CHECK(qemu_pid_matches("/w/bin/qemu-system-x86_64", "/w/bin/qemu-system-x86_64"));   // qemu_pid_must_match_exe
    CHECK(!qemu_pid_matches("/w/bin/qemu-system-x86_64 (deleted)", "/w/bin/qemu-system-x86_64"));
    CHECK(!qemu_pid_matches("/usr/bin/qemu-system-x86_64", "/w/bin/qemu-system-x86_64"));
    CHECK(!qemu_pid_matches("", ""));

    // guest_load_survives_cli_notice: the CLI's stderr shares the pipe with sysctl's stdout.
    CHECK(parse_guest_load("{ 1.23 1.10 0.98 }\n") == 1.23);
    CHECK(parse_guest_load("quince: /home/u/x is not in a shared folder; starting in ~\n{ 0.75 1.10 0.98 }\n") == 0.75);
    CHECK(parse_guest_load("quince: not running\n") == -1);
    CHECK(parse_guest_load("") == -1);

    // settle_waits_min_then_load_then_cap: a fake clock; each load sample is one 10 s poll later.
    {
        double t = 0;
        std::vector<double> loads;
        size_t i = 0;
        auto run = [&](double min_s, double max_s) {
            t = 0; i = 0;
            return settle_wait(min_s, max_s, 1.5, 10, [&] { return t; }, [&](double s) { t += s; },
                               [&] { return i < loads.size() ? loads[i++] : loads.back(); });
        };
        loads = {1.0};
        CHECK(run(300, 600) == 300);                 // settled already: the minimum still holds
        loads = {2.0, 1.8, 1.4};
        CHECK(run(300, 600) == 320);                 // waits on past the minimum until load < 1.5
        loads = {3.0};
        CHECK(run(300, 600) == 600);                 // never settles: capped
        loads = {-1};
        CHECK(run(300, 600) == 600);                 // an unknown load is not "settled"
        loads = {3.0};
        CHECK(run(0, 600) == 0 && i == 0);           // --settle 0 (default): no wait, no guest call
        CHECK(run(700, 600) == 700);                 // a minimum above the cap: the minimum wins
    }
    std::cout << "wsmac_bench_tests passed\n";
    return 0;
}
