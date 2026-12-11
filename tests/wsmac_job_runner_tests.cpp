// JobRunner (TD-04): long operations run as jobs that clients poll.
#include "wsm/job_runner.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::JobControl;

static void Sleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static nlohmann::json wait_done(const wsm::runtime::JobRunner& jobs, uint64_t id) {
    nlohmann::json st;
    for (int i = 0; i < 200; ++i) {
        st = *jobs.status(id);
        if (st.at("state") != "running") break;
        Sleep(20);
    }
    return st;
}

// Dynamic resources J1: a controlled job reports percent, stage and whether it can be cancelled
// now; plain jobs keep their status shape.
static int progress_and_cancel() {
    using wsm::runtime::JobRunner;
    JobRunner jobs;
    std::atomic<int> step{0};

    // progress_is_reported
    const auto a = jobs.start_controlled("move", [&](JobControl& c) {
        c.set_cancellable(true);
        c.progress(40, "Copying");
        step = 1;
        while (step != 2) Sleep(5);
        return nlohmann::json{{"ok", true}};
    }, true);
    CHECK(a != 0);
    while (step != 1) Sleep(5);
    auto st = *jobs.status(a);
    CHECK(st.at("percent") == 40 && st.at("stage") == "Copying" && st.at("cancellable") == true);
    step = 2;
    CHECK(wait_done(jobs, a).at("state") == "done");

    // cancel_sets_flag
    step = 0;
    const auto b = jobs.start_controlled("move", [&](JobControl& c) {
        c.set_cancellable(true);
        step = 1;
        while (!c.cancelled()) Sleep(5);
        return nlohmann::json{{"ok", false}, {"error", "Cancelled."}};
    }, true);
    while (step != 1) Sleep(5);
    CHECK(jobs.cancel(b) == JobRunner::Cancel::Ok);
    st = wait_done(jobs, b);
    CHECK(st.at("state") == "done" && st.at("result").at("error") == "Cancelled.");
    CHECK(jobs.cancel(b) == JobRunner::Cancel::NotCancellable);   // finished
    CHECK(jobs.cancel(99999) == JobRunner::Cancel::Unknown);

    // cancel_refused_when_not_cancellable
    step = 0;
    const auto c = jobs.start_controlled("switch", [&](JobControl& ctl) {
        step = 1;
        while (step != 2) Sleep(5);
        return nlohmann::json{{"ok", !ctl.cancelled()}};
    });
    while (step != 1) Sleep(5);
    CHECK(jobs.cancel(c) == JobRunner::Cancel::NotCancellable);
    step = 2;
    CHECK(wait_done(jobs, c).at("result").at("ok") == true);

    // old_jobs_unchanged: no progress keys on a plain job, and it cannot be cancelled
    const auto d = jobs.start("plain", [] { return nlohmann::json{{"ok", true}}; });
    st = wait_done(jobs, d);
    CHECK(!st.contains("percent") && !st.contains("stage") && !st.contains("cancellable"));
    CHECK(jobs.cancel(d) == JobRunner::Cancel::NotCancellable);

    // A plain serial job still blocks a controlled serial job of another kind.
    step = 0;
    const auto e = jobs.start("vm-stop", [&] { while (step != 3) Sleep(5); return nlohmann::json{{"ok", true}}; }, true);
    CHECK(jobs.start_controlled("move", [](JobControl&) { return nlohmann::json{}; }, true) == 0);
    step = 3;
    wait_done(jobs, e);
    return 0;
}

int main() {
    using wsm::runtime::JobRunner;
    JobRunner j;
    auto a = j.start("k", [] { Sleep(300); return nlohmann::json{{"ok", true}}; });
    CHECK(a == 1);                                                // ids start at 1
    CHECK(j.start("k", [] { return nlohmann::json{}; }) == a);   // deduped while running
    CHECK((*j.status(a))["state"] == "running" && (*j.status(a))["kind"] == "k" && (*j.status(a))["id"] == a);
    Sleep(600);
    CHECK((*j.status(a))["state"] == "done" && (*j.status(a))["result"]["ok"] == true);
    auto f = j.start("f", []() -> nlohmann::json { throw std::runtime_error("boom"); });
    Sleep(100);
    CHECK((*j.status(f))["state"] == "failed" && (*j.status(f))["error"] == "boom");
    CHECK(!j.status(9999));
    auto b = j.start("k", [] { return nlohmann::json{{"n", 2}}; });      // finished kind runs again
    CHECK(b != a);
    // Only the last 64 finished jobs are kept.
    for (int i = 0; i < 70; ++i) j.start("x" + std::to_string(i), [] { return nlohmann::json::object(); });
    // 70 threads may finish slowly on a loaded machine: wait up to 10 s, not a fixed time.
    for (int i = 0; i < 200 && j.status(a); ++i) Sleep(50);
    CHECK(!j.status(a) && j.status(b + 70));
    // Serial lane (L-106): jobs that change the VM, disk or setup never overlap.
    const auto quick = [] { return nlohmann::json::object(); };
    auto p = j.start("vm-power", [] { Sleep(400); return nlohmann::json{{"ok", true}}; }, true);
    CHECK(p > 0 && j.serial_busy());
    CHECK(j.start("vm-power", quick, true) == p);   // same kind joins the running job
    CHECK(j.start("resources", quick, true) == 0);  // another mutating kind is refused
    CHECK(j.start("dialog", quick) > 0);            // a job outside the lane still runs
    Sleep(700);
    CHECK(!j.serial_busy());
    CHECK(j.start("resources", quick, true) > 0);   // lane free again
    if (progress_and_cancel() != 0) return 1;
    std::cout << "wsmac_job_runner_tests passed\n";
    return 0;
}
