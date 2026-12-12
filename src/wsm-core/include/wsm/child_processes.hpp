#pragma once
// Owned child processes: POSIX process groups in place of WSMac's job object.
//
// Before fork, spawn_owned builds everything the child needs: argv, envp (environ, then the `env`
// overrides, then every `unset_env` name removed; the child's whole environment is that envp), the
// cwd string and the fd numbers. APPIMAGE, APPDIR, ARGV0 and OWD are always removed (L-806). plan() reads environ without a lock: quinced does no setenv/putenv
// after startup (pass per-child values in `env` instead). Between fork and execve the child calls only async-signal-safe
// functions (quinced is multi-threaded). In the child, in order:
//   1. setpgid(0, 0) when own_process_group;
//   2. prctl(PR_SET_PDEATHSIG, SIGKILL) plus the getppid() check when die_with_parent;
//   3. SIG_DFL for signals 1 to NSIG-1, SIG_IGN for SIGINT when ignore_sigint, then an empty signal
//      mask (dispositions first: the parent blocks every signal across fork, so no parent handler
//      ever runs in the child);
//   4. dup2 the pipes and every stdio[i] >= 0 onto fd i. stdin is /dev/null unless stdin_write or
//      stdio[0] is set; stdout/stderr are the stdout_read pipe, stdio[1]/stdio[2], or inherited.
//      The caller keeps ownership of the stdio fds. Sources are first copied to fds >= 3, so a pipe or
//      stdio fd numbered 0-2 (the caller had 0/1/2 closed) is not clobbered by another dup2;
//   5. close_range(3, ~0U, 0) (except the CLOEXEC pipe that reports an exec failure);
//   6. chdir when cwd is set;
//   7. execve(argv[0]): absolute paths only; a relative argv[0] returns -1 (EINVAL) before any fork.
// Conflicts are errors: stdio[0] with stdin_write, or stdio[1]/stdio[2] with stdout_read, return -1
// with errno = EINVAL before any fork. A failed chdir or execve returns -1 with the child's errno.
//
// Thread rule: PDEATHSIG fires when the *thread* that forked exits. A child that must outlive a
// short-lived thread is spawned with die_with_parent = false; it stays tracked, so
// stop_child_processes still ends it. Children waited on by the forking thread are unaffected.
//
// One reaper: a pid is reaped only by wait_owned, called by the thread that owns the child (or by
// kill_owned, which calls it). stop_child_processes only signals. A pid leaves the tracked set in
// the same locked step that reaps it, and is signalled only while tracked, so a recycled id is
// never signalled. wait_owned waits on a pidfd (or polls waitid when pidfd_open fails), then reaps
// with waitpid(WNOHANG): nothing blocks while children_mutex is held.
//
// A QEMU started by `reims-ctl start` is not in quinced's groups after reims-ctl exits: it survives
// a quinced crash, and a KillMode=mixed stop reaches it through the cgroup.
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace wsm::runtime {

struct SpawnOptions {
    int* stdout_read = nullptr;   // out: read end, stdout+stderr of the child
    int* stdin_write = nullptr;   // out: write end; else stdin is /dev/null
    std::vector<std::pair<std::string, std::string>> env;   // overrides on top of environ
    std::filesystem::path cwd;    // empty: inherit
    bool own_process_group = true;  // false: stay in the caller's group (P2 interactive sessions)
    bool die_with_parent = true;    // PR_SET_PDEATHSIG(SIGKILL); see the thread rule above
    bool ignore_sigint = false;     // child starts with SIGINT ignored (P2: ssh in pipe mode)
    std::array<int, 3> stdio = {-1, -1, -1};   // fd >= 0: dup2 onto 0, 1 or 2 in the child
    std::vector<std::string> unset_env;        // names removed after the env overrides apply (round 6, I4)
};
// The names P1's reims-ctl and ssh spawns remove (C1 run_reims, E3 guest_exec and the ssh helpers),
// so QEMU and ssh never see a display even when quinced has one (P3 W0, lane a).
inline const std::vector<std::string> kHeadlessUnsetEnv = {"WAYLAND_DISPLAY", "DISPLAY"};

namespace detail {
inline std::mutex children_mutex;
inline std::map<pid_t, bool> children;   // tracked pid -> own process group; guarded by children_mutex
inline bool children_closing = false;    // set by stop_child_processes: no new owned children

struct ExecPlan {   // everything the child touches, built before fork
    std::vector<std::string> argv_s, env_s;
    std::vector<char*> argv, envp;
    std::string cwd;
    std::array<int, 3> fds = {-1, -1, -1};
    int err_fd = -1;   // CLOEXEC write end: the child writes errno here if chdir or execve fails
    pid_t parent = 0;
    bool new_group = false, die_with_parent = false, ignore_sigint = false;
};

inline bool plan(ExecPlan& p, const std::vector<std::string>& argv,
                 const std::vector<std::pair<std::string, std::string>>& env, const std::vector<std::string>& unset) {
    if (argv.empty() || argv[0].empty() || argv[0][0] != '/') { errno = EINVAL; return false; }
    p.argv_s = argv;
    for (char** e = environ; e && *e; ++e) p.env_s.emplace_back(*e);
    const auto drop = [&](const std::string& name) {
        std::erase_if(p.env_s, [&](const std::string& s) {
            return s.size() > name.size() && s[name.size()] == '=' && s.compare(0, name.size(), name) == 0;
        });
    };
    for (const auto& [k, v] : env) { drop(k); p.env_s.push_back(k + "=" + v); }
    for (const auto& n : unset) drop(n);
    // L-806: the AppImage runtime's variables are quinced's own (APPIMAGE marks AppImage mode); no child
    // inherits them, whatever env sets.
    for (const char* n : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) drop(n);
    for (auto& s : p.argv_s) p.argv.push_back(s.data());
    p.argv.push_back(nullptr);
    for (auto& s : p.env_s) p.envp.push_back(s.data());
    p.envp.push_back(nullptr);
    return true;
}

// Runs in the forked child: async-signal-safe calls only.
[[noreturn]] inline void exec_child(const ExecPlan& p) noexcept {
    const int err = fcntl(p.err_fd, F_DUPFD_CLOEXEC, 3);   // above 0-2, so step 4 cannot overwrite it
    if (err < 0) _exit(127);
    if (p.new_group) setpgid(0, 0);
    if (p.die_with_parent) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != p.parent) _exit(127);   // the parent died before prctl
    }
    struct sigaction sa {};
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = SIG_DFL;
    for (int s = 1; s < NSIG; ++s) sigaction(s, &sa, nullptr);   // SIGKILL, SIGSTOP: EINVAL, harmless
    if (p.ignore_sigint) { sa.sa_handler = SIG_IGN; sigaction(SIGINT, &sa, nullptr); }
    sigset_t empty;
    sigemptyset(&empty);
    sigprocmask(SIG_SETMASK, &empty, nullptr);
    int tmp[3] = {-1, -1, -1};   // via fds >= 3 first, so a source fd in 0-2 is not clobbered by another dup2
    for (int i = 0; i < 3; ++i)
        if (p.fds[i] >= 0 && (tmp[i] = fcntl(p.fds[i], F_DUPFD, 3)) < 0) goto fail;
    for (int i = 0; i < 3; ++i)
        if (tmp[i] >= 0 && dup2(tmp[i], i) < 0) goto fail;
    if (err > 3) close_range(3, static_cast<unsigned>(err) - 1, 0);
    close_range(static_cast<unsigned>(err) + 1, ~0U, 0);
    if (!p.cwd.empty() && chdir(p.cwd.c_str()) != 0) goto fail;
    execve(p.argv[0], p.argv.data(), p.envp.data());
fail:
    const int e = errno;
    if (write(err, &e, sizeof e) < 0) {}
    _exit(127);
}

// Reads the child's errno from the error pipe: 0 once execve closed it.
inline int read_exec_errno(int fd) {
    int e = 0;
    ssize_t n;
    while ((n = read(fd, &e, sizeof e)) < 0 && errno == EINTR) {}
    return n == static_cast<ssize_t>(sizeof e) ? e : 0;
}

inline void close_fds(std::initializer_list<int> fds) {
    for (int fd : fds)
        if (fd >= 0) close(fd);
}
} // namespace detail

inline std::optional<int> wait_owned(pid_t pid, std::chrono::milliseconds timeout);

inline pid_t spawn_owned(const std::vector<std::string>& argv, const SpawnOptions& o = {}) {
    if ((o.stdio[0] >= 0 && o.stdin_write) || ((o.stdio[1] >= 0 || o.stdio[2] >= 0) && o.stdout_read)) {
        errno = EINVAL;
        return -1;
    }
    detail::ExecPlan p;
    if (!detail::plan(p, argv, o.env, o.unset_env)) return -1;
    p.cwd = o.cwd.string();
    p.new_group = o.own_process_group;
    p.die_with_parent = o.die_with_parent;
    p.ignore_sigint = o.ignore_sigint;
    int null_fd = -1, out[2] = {-1, -1}, in[2] = {-1, -1}, err[2] = {-1, -1};
    if ((o.stdio[0] < 0 && !o.stdin_write && (null_fd = open("/dev/null", O_RDWR | O_CLOEXEC)) < 0) ||
        (o.stdout_read && pipe2(out, O_CLOEXEC) != 0) || (o.stdin_write && pipe2(in, O_CLOEXEC) != 0) ||
        pipe2(err, O_CLOEXEC) != 0) {
        const int e = errno;
        detail::close_fds({null_fd, out[0], out[1], in[0], in[1], err[0], err[1]});
        errno = e;
        return -1;
    }
    p.fds = o.stdio;
    if (p.fds[0] < 0) p.fds[0] = o.stdin_write ? in[0] : null_fd;
    if (o.stdout_read) p.fds[1] = p.fds[2] = out[1];
    p.err_fd = err[1];
    pid_t pid = -1;
    int fork_errno = 0;
    {
        // Under the lock, so stop_child_processes never misses a child that exists.
        std::lock_guard<std::mutex> lock(detail::children_mutex);
        if (detail::children_closing) {
            fork_errno = ECANCELED;
        } else {
            sigset_t all, old;
            sigfillset(&all);
            pthread_sigmask(SIG_SETMASK, &all, &old);
            p.parent = getpid();
            pid = fork();
            if (pid == 0) detail::exec_child(p);
            fork_errno = errno;
            pthread_sigmask(SIG_SETMASK, &old, nullptr);
            if (pid > 0) {
                if (o.own_process_group) setpgid(pid, pid);   // also here: no window where kill(-pid) misses it
                detail::children[pid] = o.own_process_group;
            }
        }
    }
    detail::close_fds({null_fd, out[1], in[0], err[1]});
    const int child_errno = pid > 0 ? detail::read_exec_errno(err[0]) : fork_errno;
    close(err[0]);
    if (pid > 0 && child_errno) wait_owned(pid, std::chrono::milliseconds::max());
    if (pid <= 0 || child_errno) {
        detail::close_fds({out[0], in[1]});
        errno = child_errno;
        return -1;
    }
    if (o.stdout_read) *o.stdout_read = out[0];
    if (o.stdin_write) *o.stdin_write = in[1];
    return pid;
}

// Double fork + setsid, stdio /dev/null, no PDEATHSIG, not tracked (xdg-open, ensure_service).
// cwd, when set, is the grandchild's working directory. Returns the grandchild's pid, or -1 with errno.
inline pid_t spawn_detached(const std::vector<std::string>& argv, const std::filesystem::path& cwd = {}) {
    detail::ExecPlan p;
    if (!detail::plan(p, argv, {}, {})) return -1;
    p.cwd = cwd.string();
    const int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    int pid_pipe[2] = {-1, -1}, err[2] = {-1, -1};   // separate pipes: a pid is never read as an errno
    if (null_fd < 0 || pipe2(pid_pipe, O_CLOEXEC) != 0 || pipe2(err, O_CLOEXEC) != 0) {
        const int e = errno;
        detail::close_fds({null_fd, pid_pipe[0], pid_pipe[1], err[0], err[1]});
        errno = e;
        return -1;
    }
    p.fds = {null_fd, null_fd, null_fd};
    p.err_fd = err[1];
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    const pid_t mid = fork();
    if (mid == 0) {
        setsid();
        const pid_t grandchild = fork();
        if (grandchild == 0) detail::exec_child(p);
        if (write(pid_pipe[1], &grandchild, sizeof grandchild) < 0) {}
        _exit(0);
    }
    const int fork_errno = errno;
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    detail::close_fds({null_fd, pid_pipe[1], err[1]});
    if (mid < 0) { detail::close_fds({pid_pipe[0], err[0]}); errno = fork_errno; return -1; }
    pid_t grandchild = -1;
    ssize_t n;
    while ((n = read(pid_pipe[0], &grandchild, sizeof grandchild)) < 0 && errno == EINTR) {}
    const bool forked = n == static_cast<ssize_t>(sizeof grandchild) && grandchild > 0;
    const int child_errno = forked ? detail::read_exec_errno(err[0]) : EAGAIN;
    detail::close_fds({pid_pipe[0], err[0]});
    while (waitpid(mid, nullptr, 0) < 0 && errno == EINTR) {}
    if (child_errno) { errno = child_errno; return -1; }
    return grandchild;
}

namespace detail {
// True once pid has exited (still a zombie: not reaped). False on timeout, or if pid is not our child.
inline bool wait_exit(pid_t pid, std::chrono::milliseconds timeout) {
    using namespace std::chrono;
    timeout = std::clamp(timeout, milliseconds(0), duration_cast<milliseconds>(hours(24 * 365)));
    const auto deadline = steady_clock::now() + timeout;
    int pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
    if (pidfd < 0 && errno == ESRCH) return false;
    for (;;) {
        const auto left = std::max<long long>(0, duration_cast<milliseconds>(deadline - steady_clock::now()).count());
        if (pidfd >= 0) {
            pollfd pfd{pidfd, POLLIN, 0};
            const int r = poll(&pfd, 1, static_cast<int>(std::min<long long>(left, INT_MAX)));
            if (r < 0 && errno == EINTR) continue;
            close(pidfd);
            if (r >= 0) return r > 0;
            pidfd = -1;   // poll failed: fall back to polling waitid below
            continue;
        }
        // No pidfd (EMFILE, ENOSYS, ...): poll without reaping; a pidfd failure is never a timeout.
        siginfo_t si{};
        if (waitid(P_PID, static_cast<id_t>(pid), &si, WEXITED | WNOHANG | WNOWAIT) != 0) {
            if (errno == EINTR) continue;
            return false;   // ECHILD: not our child
        }
        if (si.si_pid == pid) return true;
        if (left == 0) return false;
        std::this_thread::sleep_for(milliseconds(std::min<long long>(left, 10)));
    }
}

// Reaps an exited pid and untracks it in the same locked step. WNOHANG: never blocks under the lock.
inline std::optional<int> reap(pid_t pid) {
    std::lock_guard<std::mutex> lock(children_mutex);
    int status = 0;
    pid_t r;
    while ((r = waitpid(pid, &status, WNOHANG)) < 0 && errno == EINTR) {}
    if (r == 0) return std::nullopt;   // still running
    children.erase(pid);               // reaped, or ECHILD (not ours): either way never signal it again
    if (r != pid) return std::nullopt;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

// Sends sig to the tracked pid's group (or the pid when !own_process_group). False if untracked.
inline bool signal_owned(pid_t pid, int sig) {
    std::lock_guard<std::mutex> lock(children_mutex);
    const auto it = children.find(pid);
    if (it == children.end()) return false;   // reaped already: the id may be recycled
    kill(it->second ? -pid : pid, sig);
    return true;
}
} // namespace detail

// Exit code, 128+signal for a signal; nullopt on timeout (child left running) or for a pid that is
// not an unreaped child.
inline std::optional<int> wait_owned(pid_t pid, std::chrono::milliseconds timeout) {
    return detail::wait_exit(pid, timeout) ? detail::reap(pid) : std::nullopt;
}

// SIGTERM to the group (or the pid when !own_process_group), SIGKILL after grace, then reaps. Once the
// leader has exited, and before it is reaped (its zombie still pins the pgid), the group gets SIGKILL,
// so a grandchild that ignored SIGTERM dies too.
inline void kill_owned(pid_t pid, std::chrono::milliseconds grace = std::chrono::seconds(5)) {
    if (!detail::signal_owned(pid, SIGTERM)) return;
    if (!detail::wait_exit(pid, grace)) {
        detail::signal_owned(pid, SIGKILL);
        detail::wait_exit(pid, std::chrono::milliseconds::max());
    }
    detail::signal_owned(pid, SIGKILL);
    detail::reap(pid);
}

// Signal every tracked group: SIGTERM, a 5 s grace, SIGKILL. Never reaps: the final SIGKILL reaches
// every group whose leader is unreaped, exited or not. No owned spawn succeeds afterwards (ECANCELED).
inline void stop_child_processes() {
    const auto signal_all = [](int sig) {
        std::lock_guard<std::mutex> lock(detail::children_mutex);
        detail::children_closing = true;
        for (const auto& [pid, group] : detail::children) kill(group ? -pid : pid, sig);
    };
    const auto any_running = [] {
        std::lock_guard<std::mutex> lock(detail::children_mutex);
        for (const auto& [pid, group] : detail::children) {
            siginfo_t si{};
            if (waitid(P_PID, static_cast<id_t>(pid), &si, WEXITED | WNOHANG | WNOWAIT) == 0 && si.si_pid == 0) return true;
        }
        return false;
    };
    signal_all(SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (any_running() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    signal_all(SIGKILL);
}

namespace detail {
// WSMac's ssh stdio: stdout to a pipe (or /dev/null), stderr /dev/null, so ssh's warnings never
// reach a parser of stdout (PortForwarder) or the journal. merge_stderr: stderr to the stdout pipe
// too (guest_exec_lines, which hands every line to its caller).
inline pid_t spawn_ssh(const std::vector<std::string>& argv, int* stdout_read, int* stdin_write, bool merge_stderr = false) {
    const int null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    int out[2] = {-1, -1};
    if (null_fd < 0 || (stdout_read && pipe2(out, O_CLOEXEC) != 0)) {
        const int e = errno;
        close_fds({null_fd, out[0], out[1]});
        errno = e;
        return -1;
    }
    SpawnOptions o;
    o.stdin_write = stdin_write;
    o.stdio = {-1, stdout_read ? out[1] : null_fd, stdout_read && merge_stderr ? out[1] : null_fd};
    o.unset_env = kHeadlessUnsetEnv;
    const pid_t pid = spawn_owned(argv, o);
    const int e = errno;
    close_fds({null_fd, out[1]});
    if (pid < 0) close_fds({out[0]});
    else if (stdout_read) *stdout_read = out[0];
    errno = e;
    return pid;
}
} // namespace detail

// stdout to a pipe (*stdout_read), stderr to /dev/null, stdin /dev/null.
inline pid_t spawn_owned_ssh(const std::vector<std::string>& argv, int* stdout_read) {
    return detail::spawn_ssh(argv, stdout_read, nullptr);
}
// stdin from a pipe (*stdin_write), stdout and stderr to /dev/null.
inline pid_t spawn_owned_ssh_stdin(const std::vector<std::string>& argv, int* stdin_write) {
    return detail::spawn_ssh(argv, nullptr, stdin_write);
}

} // namespace wsm::runtime
