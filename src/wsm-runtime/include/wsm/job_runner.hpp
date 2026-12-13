#pragma once
// Long operations (boot macOS, launch an app, install an update, ...) run as jobs: the request
// returns at once with a job id, and the client polls GET /api/jobs?id=<n> (TD-04).
#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace wsm::runtime {

// Handed to a controlled job (start_controlled): it reports progress and reads the cancel flag.
// Cancel is only accepted while the job has said it can stop safely (set_cancellable(true)).
class JobControl {
public:
    void progress(int percent, const std::string& stage);
    void set_cancellable(bool can);
    bool cancelled() const;

private:
    friend class JobRunner;
    struct Shared;
    JobControl(std::shared_ptr<Shared> s, uint64_t id) : s_(std::move(s)), id_(id) {}
    std::shared_ptr<Shared> s_;
    uint64_t id_;
};

class JobRunner {
public:
    using Work = std::function<nlohmann::json()>;
    JobRunner();

    // Starts work on its own thread. While a job of the same kind still runs, returns that
    // job's id instead of starting a second one. Ids start at 1.
    // serial: the job changes VM, disk or setup state and joins the one serial lane. While a
    // serial job of another kind runs, nothing starts and 0 is returned (callers answer 409).
    uint64_t start(const std::string& kind, Work work, bool serial = false);
    // The same, for a job that reports progress: its status adds "percent", "stage" and
    // "cancellable", and cancel() may stop it.
    using ControlledWork = std::function<nlohmann::json(JobControl&)>;
    uint64_t start_controlled(const std::string& kind, ControlledWork work, bool serial = false);
    enum class Cancel { Ok, Unknown, NotCancellable };
    // Sets the job's cancel flag; the job decides when to stop. NotCancellable for a finished
    // job, a plain job, or one that has not allowed it at this point.
    Cancel cancel(uint64_t id);
    // True while a serial job runs; setup refuses to begin then.
    bool serial_busy() const;
    // True while a job of this kind runs.
    bool running(const std::string& kind) const;
    // True while any job runs (quinced keeps the VM awake, P2-JOBS).
    bool any_running() const;
    // True while a job of any other kind runs (auto-update: nothing but the update job itself).
    bool any_running_except(const std::string& kind) const;
    // {"id","kind","state":"running"|"done"|"failed"} plus "result" (done) or "error" (failed).
    // nullopt for an unknown id; the last 64 finished jobs are kept.
    std::optional<nlohmann::json> status(uint64_t id) const;

private:
    using State = JobControl::Shared;
    uint64_t start_impl(const std::string& kind, ControlledWork work, bool serial, bool controlled);
    std::shared_ptr<State> state_;  // shared with the job threads, which may outlive the runner
};

} // namespace wsm::runtime
