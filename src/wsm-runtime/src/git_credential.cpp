#include "wsm/git_credential.hpp"

#include "wsm/child_processes.hpp"
#include "wsm/interop.hpp"
#include "wsm/secret_file.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>

namespace wsm::runtime {

std::filesystem::path host_git_exe(const std::vector<Share>& shares) {
    const std::filesystem::path git = "/usr/bin/git";
    return trusted_binary(git.string(), shares) ? git : std::filesystem::path();
}

int run_git_credential(const std::filesystem::path& git, const char* verb, const std::string& input, std::string& output,
                       uint32_t timeout_ms, const std::filesystem::path& work_dir) {
    output.clear();
    std::error_code ec;
    if (!verb || !std::filesystem::is_regular_file(git, ec)) return -1;
    // Security review L2: a fixed private folder, and no repository search above it, so no
    // repository's .git/config (in a share, or around quinced's working folder) can name a helper.
    if (work_dir.empty() || !wsm::core::ensure_private_dir(work_dir)) return -1;
    int out[2] = {-1, -1};
    const int null_fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_fd < 0 || pipe2(out, O_CLOEXEC) != 0) {
        detail::close_fds({null_fd, out[0], out[1]});
        return -1;
    }
    int in_fd = -1;
    SpawnOptions o;
    o.stdin_write = &in_fd;
    o.stdio = {-1, out[1], null_fd};
    // No terminal prompt: quinced has none, and git must never wait for one.
    // The ceiling is the parent: git never counts its own working folder as a ceiling.
    o.env = {{"GIT_TERMINAL_PROMPT", "0"}, {"GIT_CEILING_DIRECTORIES", work_dir.parent_path().string()}};
    o.cwd = work_dir;
    const pid_t pid = spawn_owned({git.string(), "credential", verb}, o);
    detail::close_fds({null_fd, out[1]});
    if (pid < 0) {
        ::close(out[0]);
        return -1;
    }
    // git exiting before it reads its stdin must not kill quinced with SIGPIPE.
    sigset_t pipe_set, old_set;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set);
    fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL) | O_NONBLOCK);
    if (input.empty()) { ::close(in_fd); in_fd = -1; }
    int out_fd = out[0];
    size_t written = 0;
    bool timed_out = false;
    // Bounded by the deadline, not by EOF: a hung helper in git's group may hold the pipe open.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    const auto left = [&] {
        return std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
    };
    while (in_fd >= 0 || out_fd >= 0) {
        if (left() == 0) { timed_out = true; break; }
        pollfd p[2] = {{in_fd, POLLOUT, 0}, {out_fd, POLLIN, 0}};   // a negative fd is skipped
        const int n = poll(p, 2, static_cast<int>(std::min<long long>(left(), INT_MAX)));
        if (n < 0 && errno != EINTR) break;
        if (n <= 0) continue;
        if (in_fd >= 0 && p[0].revents) {
            const ssize_t w = ::write(in_fd, input.data() + written, input.size() - written);
            if (w > 0) written += static_cast<size_t>(w);
            if ((w < 0 && errno != EAGAIN && errno != EINTR) || written == input.size()) { ::close(in_fd); in_fd = -1; }   // EOF for git
        }
        if (out_fd >= 0 && p[1].revents) {
            char buf[4096];
            const ssize_t r = ::read(out_fd, buf, sizeof buf);
            if (r > 0) output.append(buf, std::min<size_t>(static_cast<size_t>(r), 65536 - std::min<size_t>(output.size(), 65536)));
            else if (r == 0 || (errno != EAGAIN && errno != EINTR)) { ::close(out_fd); out_fd = -1; }
        }
    }
    detail::close_fds({in_fd, out_fd});
    timespec zero{};
    while (sigtimedwait(&pipe_set, nullptr, &zero) > 0) {}   // drop a SIGPIPE raised by our write
    pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
    const auto rc = timed_out ? std::nullopt : wait_owned(pid, std::chrono::milliseconds(left()));
    if (!rc) {
        kill_owned(pid, std::chrono::milliseconds(200));   // the whole group: git and its helper
        output.clear();
        return 255;
    }
    return written == input.size() ? *rc : -1;
}

} // namespace wsm::runtime
