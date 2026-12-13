#include "wsm/job_runner.hpp"

#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>

namespace wsm::runtime {

namespace {
constexpr size_t kKeptFinished = 64;
}

struct JobControl::Shared {
    struct Job {
        std::string kind;
        bool serial = false;
        bool controlled = false;
        bool cancellable = false;
        bool cancelled = false;
        int percent = 0;
        std::string stage;
        std::string state = "running";
        nlohmann::json result;
        std::string error;
    };
    mutable std::mutex m;
    uint64_t next_id = 1;
    std::map<uint64_t, Job> jobs;
    std::deque<uint64_t> finished;  // oldest first

    void finish(uint64_t id, const char* state, nlohmann::json result, std::string error) {
        std::lock_guard<std::mutex> lock(m);
        auto it = jobs.find(id);
        if (it == jobs.end()) return;
        it->second.state = state;
        it->second.result = std::move(result);
        it->second.error = std::move(error);
        finished.push_back(id);
        while (finished.size() > kKeptFinished) {
            jobs.erase(finished.front());
            finished.pop_front();
        }
    }
};

JobRunner::JobRunner() : state_(std::make_shared<State>()) {}

void JobControl::progress(int percent, const std::string& stage) {
    std::lock_guard<std::mutex> lock(s_->m);
    if (auto it = s_->jobs.find(id_); it != s_->jobs.end()) { it->second.percent = percent; it->second.stage = stage; }
}

void JobControl::set_cancellable(bool can) {
    std::lock_guard<std::mutex> lock(s_->m);
    if (auto it = s_->jobs.find(id_); it != s_->jobs.end()) it->second.cancellable = can;
}

bool JobControl::cancelled() const {
    std::lock_guard<std::mutex> lock(s_->m);
    auto it = s_->jobs.find(id_);
    return it != s_->jobs.end() && it->second.cancelled;
}

uint64_t JobRunner::start(const std::string& kind, Work work, bool serial) {
    return start_impl(kind, [work = std::move(work)](JobControl&) { return work(); }, serial, false);
}

uint64_t JobRunner::start_controlled(const std::string& kind, ControlledWork work, bool serial) {
    return start_impl(kind, std::move(work), serial, true);
}

JobRunner::Cancel JobRunner::cancel(uint64_t id) {
    std::lock_guard<std::mutex> lock(state_->m);
    auto it = state_->jobs.find(id);
    if (it == state_->jobs.end()) return Cancel::Unknown;
    auto& job = it->second;
    if (job.state != "running" || !job.controlled || !job.cancellable) return Cancel::NotCancellable;
    job.cancelled = true;
    return Cancel::Ok;
}

uint64_t JobRunner::start_impl(const std::string& kind, ControlledWork work, bool serial, bool controlled) {
    uint64_t id = 0;
    {
        std::lock_guard<std::mutex> lock(state_->m);
        bool lane_taken = false;
        for (const auto& [existing, job] : state_->jobs) {
            if (job.state != "running") continue;
            if (job.kind == kind) return existing;
            lane_taken = lane_taken || (serial && job.serial);
        }
        if (lane_taken) return 0;
        id = state_->next_id++;
        state_->jobs[id].kind = kind;
        state_->jobs[id].serial = serial;
        state_->jobs[id].controlled = controlled;
    }
    try {
        std::thread([state = state_, id, kind, work = std::move(work)] {
            try {
                JobControl control(state, id);
                state->finish(id, "done", work(control), {});
            } catch (const std::exception& e) {
                std::cerr << "[jobs] " << kind << " failed: " << e.what() << "\n";
                state->finish(id, "failed", nullptr, e.what());
            } catch (...) {
                state->finish(id, "failed", nullptr, "Internal error.");
            }
        }).detach();
    } catch (const std::system_error& e) {
        state_->finish(id, "failed", nullptr, e.what());
    }
    return id;
}

bool JobRunner::serial_busy() const {
    std::lock_guard<std::mutex> lock(state_->m);
    for (const auto& [id, job] : state_->jobs)
        if (job.serial && job.state == "running") return true;
    return false;
}

bool JobRunner::any_running() const {
    std::lock_guard<std::mutex> lock(state_->m);
    for (const auto& [id, job] : state_->jobs)
        if (job.state == "running") return true;
    return false;
}

bool JobRunner::any_running_except(const std::string& kind) const {
    std::lock_guard<std::mutex> lock(state_->m);
    for (const auto& [id, job] : state_->jobs)
        if (job.kind != kind && job.state == "running") return true;
    return false;
}

bool JobRunner::running(const std::string& kind) const {
    std::lock_guard<std::mutex> lock(state_->m);
    for (const auto& [id, job] : state_->jobs)
        if (job.kind == kind && job.state == "running") return true;
    return false;
}

std::optional<nlohmann::json> JobRunner::status(uint64_t id) const {
    std::lock_guard<std::mutex> lock(state_->m);
    auto it = state_->jobs.find(id);
    if (it == state_->jobs.end()) return std::nullopt;
    const auto& job = it->second;
    nlohmann::json out = {{"id", id}, {"kind", job.kind}, {"state", job.state}};
    if (job.state == "done") out["result"] = job.result;
    if (job.state == "failed") out["error"] = job.error;
    if (job.controlled) {
        out["percent"] = job.percent;
        out["stage"] = job.stage;
        out["cancellable"] = job.state == "running" && job.cancellable;
    }
    return out;
}

} // namespace wsm::runtime
