#include "wsm/reims_runner.hpp"

#include "wsm/child_processes.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <filesystem>
#include <optional>
#include <thread>

namespace wsm::runtime {

std::chrono::milliseconds reims_timeout(std::string_view args) {
    using namespace std::chrono_literals;
    const std::string_view verb = args.substr(0, args.find(' '));
    if (verb == "create") return 6h;
    if (verb == "start") return 10min;
    if (verb == "stop") return 3min;
    return 2min;
}

std::vector<std::string> split_reims_args(std::string_view args) {
    std::vector<std::string> out;
    std::string word;
    bool in_word = false, quoted = false;
    for (const char c : args) {
        if (c == '"') { quoted = !quoted; in_word = true; continue; }
        if (!quoted && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
            if (in_word) out.push_back(std::move(word));
            word.clear();
            in_word = false;
            continue;
        }
        word += c;
        in_word = true;
    }
    if (in_word) out.push_back(std::move(word));
    return out;
}

ReimsRun run_reims(const std::string& exe, const std::string& root, const std::string& args,
                   std::chrono::milliseconds timeout, const CancelToken* cancel,
                   const std::function<void(const std::string&)>& on_output, const std::vector<std::string>& unset_env) {
    using namespace std::chrono;
    ReimsRun run;
    std::vector<std::string> argv{exe};
    for (auto& a : split_reims_args(args)) argv.push_back(std::move(a));
    // reims-ctl keeps its VMs and downloads under XDG_DATA_HOME; quinced's own environment is never changed.
    int out = -1;
    SpawnOptions o;
    o.stdout_read = &out;
    o.env = {{"XDG_DATA_HOME", (std::filesystem::path(root) / "runtime").string()},
             {"XDG_CACHE_HOME", (std::filesystem::path(root) / "cache").string()},
             {"LC_ALL", "C"}};   // P4 plan: every spawned tool parses in the C locale
    o.cwd = root;
    o.unset_env = kHeadlessUnsetEnv;   // QEMU must never open a window on the user's display
    o.unset_env.insert(o.unset_env.end(), unset_env.begin(), unset_env.end());
    const pid_t pid = spawn_owned(argv, o);
    if (pid < 0) return run;
    run.started = true;
    // A pidfd tells reims-ctl's exit apart from the pipe's EOF: a QEMU it started may hold the pipe.
    const int pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));   // -1: checked in 100 ms steps
    const auto deadline = steady_clock::now() + std::clamp(timeout, milliseconds(0), duration_cast<milliseconds>(hours(24 * 365)));
    std::string acc;
    bool eof = false;
    const auto read_some = [&] {
        char chunk[4096];
        const ssize_t n = read(out, chunk, sizeof chunk);
        if (n > 0) {
            // No copy: `create` prints progress for hours, and the caller only scans the end.
            acc.append(chunk, static_cast<size_t>(n));
            if (on_output) on_output(acc);
        } else if (n == 0 || errno != EINTR) {
            eof = true;
        }
    };
    std::optional<int> code;
    bool exited = false;
    for (;;) {
        const auto left = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
        if (left <= 0) { run.timed_out = true; break; }
        pollfd fds[3] = {{eof ? -1 : out, POLLIN, 0}, {cancel ? cancel->fd() : -1, POLLIN, 0}, {pidfd, POLLIN, 0}};
        const int r = poll(fds, 3, static_cast<int>(std::min<long long>(left, pidfd < 0 ? 100 : INT_MAX)));
        if (r < 0 && errno != EINTR) { run.timed_out = true; break; }   // not expected; ends the run as a failure
        if (fds[0].revents) read_some();
        if (fds[1].revents & POLLIN) { run.cancelled = true; break; }
        if (pidfd >= 0 ? fds[2].revents != 0 : (code = wait_owned(pid, milliseconds(0))).has_value()) { exited = true; break; }
    }
    if (exited) {
        if (!code) code = wait_owned(pid, milliseconds::max());
        run.exit_code = code.value_or(-1);
    } else if (args.substr(0, args.find(' ')) == "start") {
        // Not the group for `start`: the QEMU it launched must outlive it. The pid is unreaped, so not recycled.
        kill(pid, SIGTERM);
        if (!wait_owned(pid, seconds(5))) { kill(pid, SIGKILL); wait_owned(pid, milliseconds::max()); }
    } else {
        kill_owned(pid);   // reims-ctl's whole group: a download or qemu-img it started ends too
        // WSMac L-120: a killed reims-util ends only once its write to a slow disk is done. Return when the
        // group is empty (a zombie counts until reaped), so nothing writes after a cancel. The pgid
        // stays reserved while any member is left, so it is not recycled while we poll.
        const auto give_up = steady_clock::now() + minutes(10);
        while (kill(-pid, 0) == 0 || errno == EPERM) {
            if (steady_clock::now() >= give_up) { run.group_left = true; break; }
            std::this_thread::sleep_for(milliseconds(50));
        }
    }
    if (pidfd >= 0) close(pidfd);
    // The rest of the output; a grandchild (QEMU) may still hold the pipe's write end: stop after 5 s.
    const auto drain_end = steady_clock::now() + seconds(5);
    while (!eof) {
        const auto left = duration_cast<milliseconds>(drain_end - steady_clock::now()).count();
        if (left <= 0) break;
        pollfd p{out, POLLIN, 0};
        const int r = poll(&p, 1, static_cast<int>(left));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        read_some();
    }
    close(out);
    run.output = std::move(acc);
    return run;
}

} // namespace wsm::runtime
