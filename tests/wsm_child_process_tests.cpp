#include "wsm/child_processes.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono;
using namespace std::chrono_literals;
using namespace wsm::runtime;
using std::string;
namespace fs = std::filesystem;
constexpr auto npos = string::npos;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL line " << __LINE__ << ": " #c "\n"; ++failures; } } while (0)

static string read_all(int fd) {
    string s;
    char buf[4096];
    for (ssize_t n; (n = read(fd, buf, sizeof buf)) != 0;) {
        if (n < 0) { if (errno == EINTR) continue; break; }
        s.append(buf, static_cast<size_t>(n));
    }
    close(fd);
    return s;
}
static string read_line(int fd) {
    string s;
    for (char c; read(fd, &c, 1) == 1 && c != '\n';) s += c;
    return s;
}
static unsigned long long sigign_mask(const string& status) {
    const auto at = status.find("SigIgn:\t");
    return at == npos ? ~0ull : std::stoull(status.substr(at + 8, 16), nullptr, 16);
}
static bool gone(pid_t pid) {   // no such process, or a zombie waiting for init
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    string line;
    if (!std::getline(stat, line)) return true;
    const auto close_paren = line.rfind(')');
    return close_paren != npos && line.size() > close_paren + 2 && line[close_paren + 2] == 'Z';
}
static string self_exe() { return std::filesystem::read_symlink("/proc/self/exe").string(); }

int main(int argc, char** argv) {
    if (argc > 1 && string(argv[1]) == "--spawn-and-die") {   // helper for the PDEATHSIG case
        const pid_t s = spawn_owned({"/bin/sleep", "60"});
        std::printf("%d\n", static_cast<int>(s));
        std::fflush(stdout);
        pause();
        return 0;
    }

    int out = -1;
    {   // stdout pipe and exit code
        pid_t p = spawn_owned({"/bin/sh", "-c", "echo hi; exit 3"}, {.stdout_read = &out});
        CHECK(p > 0 && read_all(out) == "hi\n" && wait_owned(p, 5s) == 3);
    }
    {   // stderr goes to the same pipe; signal death is 128+signal
        pid_t p = spawn_owned({"/bin/sh", "-c", "echo err >&2; kill -KILL $$"}, {.stdout_read = &out});
        CHECK(p > 0 && read_all(out) == "err\n" && wait_owned(p, 5s) == 128 + SIGKILL);
    }
    CHECK(spawn_owned({"sh", "-c", "true"}) == -1);   // relative argv[0] refused
    errno = 0;
    CHECK(spawn_owned({"/nonexistent/binary"}) == -1 && errno == ENOENT);   // exec failure is reported
    {   // stdin pipe, cwd, env override
        int in = -1;
        pid_t p = spawn_owned({"/bin/sh", "-c", "read x; echo \"$x $FOO $(pwd)\""},
                              {.stdout_read = &out, .stdin_write = &in, .env = {{"FOO", "bar"}}, .cwd = "/"});
        CHECK(p > 0 && write(in, "line\n", 5) == 5);
        close(in);
        CHECK(read_all(out) == "line bar /\n" && wait_owned(p, 5s) == 0);
    }
    {   // stdin defaults to /dev/null
        pid_t p = spawn_owned({"/bin/sh", "-c", "cat; echo end"}, {.stdout_read = &out});
        CHECK(read_all(out) == "end\n" && wait_owned(p, 5s) == 0);
    }
    {   // spawn_unset_env
        setenv("WAYLAND_DISPLAY", "wayland-0", 1); setenv("DISPLAY", ":0", 1);
        pid_t ue = spawn_owned({"/bin/sh", "-c", "tr '\\0' '\\n' < /proc/self/environ"},
                               {.stdout_read = &out, .env = {{"KEEP", "1"}}, .unset_env = kHeadlessUnsetEnv});
        auto envs = read_all(out); wait_owned(ue, 5s);
        CHECK(envs.find("WAYLAND_DISPLAY=") == npos && ("\n" + envs).find("\nDISPLAY=") == npos && envs.find("KEEP=1") != npos);
        unsetenv("WAYLAND_DISPLAY"); unsetenv("DISPLAY");
    }
    {   // L-806: the AppImage runtime's variables never reach a child, owned or detached, even through env.
        for (const char* n : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) setenv(n, "/x/Quince.AppImage", 1);
        pid_t ai = spawn_owned({"/bin/sh", "-c", "tr '\\0' '\\n' < /proc/self/environ"}, {.stdout_read = &out, .env = {{"OWD", "/y"}}});
        const auto envs = "\n" + read_all(out); wait_owned(ai, 5s);
        for (const char* n : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) CHECK(envs.find("\n" + std::string(n) + "=") == npos);
        CHECK(envs.find("\nPATH=") != npos);
        const auto seen = fs::temp_directory_path() / ("wsm-l806-" + std::to_string(getpid()));
        CHECK(spawn_detached({"/bin/sh", "-c", "env > \"$0\".tmp && mv \"$0\".tmp \"$0\"", seen.string()}) > 0);
        for (int i = 0; i < 500 && !fs::exists(seen); ++i) std::this_thread::sleep_for(10ms);
        std::ifstream in(seen);
        const std::string denv = "\n" + std::string(std::istreambuf_iterator<char>(in), {});
        fs::remove(seen);
        CHECK(denv.find("\nPATH=") != npos && denv.find("APPIMAGE=") == npos && denv.find("\nAPPDIR=") == npos);
        for (const char* n : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) unsetenv(n);
    }
    {   // child_signal_state_reset
        sigset_t stop; sigemptyset(&stop); for (int s : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&stop, s);
        pthread_sigmask(SIG_BLOCK, &stop, nullptr); signal(SIGPIPE, SIG_IGN);   // as quinced runs
        pid_t st = spawn_owned({"/bin/sh", "-c", "grep -E '^Sig(Blk|Ign):' /proc/self/status"}, {.stdout_read = &out});
        auto status = read_all(out); wait_owned(st, 5s);
        CHECK(status.find("SigBlk:\t0000000000000000") != npos);
        CHECK((sigign_mask(status) & ((1ull << (SIGPIPE-1)) | (1ull << (SIGINT-1)) | (1ull << (SIGTERM-1)) | (1ull << (SIGHUP-1)))) == 0);
    }
    {   // ignore_sigint
        pid_t ig = spawn_owned({"/bin/sh", "-c", "grep ^SigIgn: /proc/self/status"}, {.stdout_read = &out, .ignore_sigint = true});
        CHECK(sigign_mask(read_all(out)) & (1ull << (SIGINT-1)));
        wait_owned(ig, 5s);
    }
    {   // own process group by default; the caller's group with own_process_group = false
        pid_t g = spawn_owned({"/bin/sleep", "60"});
        CHECK(g > 0 && getpgid(g) == g);
        kill_owned(g);
        pid_t same = spawn_owned({"/bin/sleep", "60"}, {.own_process_group = false});
        CHECK(same > 0 && getpgid(same) == getpgrp());
        kill_owned(same);
        CHECK(kill(same, 0) == -1);
    }
    {   // timeout leaves it running; kill_owned_sigterm_fast
        pid_t s = spawn_owned({"/bin/sleep", "60"});
        CHECK(!wait_owned(s, 100ms));
        CHECK(kill(s, 0) == 0);
        auto t0 = steady_clock::now(); kill_owned(s, 5s);
        CHECK(steady_clock::now() - t0 < 1s && kill(s, 0) == -1);
    }
    {   // kill_owned escalates to SIGKILL after the grace when SIGTERM is ignored
        pid_t s = spawn_owned({"/bin/sh", "-c", "trap '' TERM; echo ready; while :; do sleep 1; done"}, {.stdout_read = &out});
        CHECK(read_line(out) == "ready");
        auto t0 = steady_clock::now(); kill_owned(s, 300ms);
        CHECK(steady_clock::now() - t0 < 3s && kill(s, 0) == -1);
        close(out);
    }
    {   // kill_owned: a grandchild that ignores SIGTERM dies with the group once the leader has exited
        pid_t s = spawn_owned({"/bin/sh", "-c", "(trap '' TERM; exec /bin/sleep 60) & echo $!; wait"}, {.stdout_read = &out});
        const pid_t grandchild = static_cast<pid_t>(std::atoi(read_line(out).c_str()));
        close(out);
        CHECK(grandchild > 0 && kill(grandchild, 0) == 0);
        std::this_thread::sleep_for(100ms);   // the subshell's trap is set before exec sleep
        auto t0 = steady_clock::now(); kill_owned(s, 5s);
        CHECK(steady_clock::now() - t0 < 1s && kill(s, 0) == -1);
        const auto deadline = steady_clock::now() + 2s;
        while (!gone(grandchild) && steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
        CHECK(gone(grandchild));
    }
    {   // wait_owned without a pidfd (EMFILE): still waits, still times out, still reaps
        pid_t quick = spawn_owned({"/bin/sh", "-c", "sleep 0.2; exit 7"});
        pid_t slow = spawn_owned({"/bin/sleep", "60"});
        rlimit old{};
        getrlimit(RLIMIT_NOFILE, &old);
        rlimit low = old;
        low.rlim_cur = 64;
        setrlimit(RLIMIT_NOFILE, &low);
        std::vector<int> filler;
        for (int fd; (fd = open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0;) filler.push_back(fd);
        CHECK(syscall(SYS_pidfd_open, quick, 0) == -1 && errno == EMFILE);
        CHECK(wait_owned(quick, 5s) == 7);
        CHECK(!wait_owned(slow, 100ms) && kill(slow, 0) == 0);
        kill_owned(slow, 5s);
        for (int fd : filler) close(fd);
        setrlimit(RLIMIT_NOFILE, &old);
        CHECK(kill(quick, 0) == -1 && kill(slow, 0) == -1);   // both reaped: no zombies left
    }
    {   // fds without O_CLOEXEC are not inherited
        // no O_CLOEXEC on purpose; fd 200, since ls itself opens the lowest free fd for the directory
        const int keep = 200, opened = open("/dev/null", O_RDONLY);
        CHECK(dup2(opened, keep) == keep); close(opened);
        pid_t l = spawn_owned({"/bin/sh", "-c", "ls /proc/self/fd"}, {.stdout_read = &out});
        CHECK(("\n" + read_all(out)).find("\n" + std::to_string(keep) + "\n") == npos);
        wait_owned(l, 5s);
        close(keep);
    }
    {   // stdio: a caller pipe as stdout; the caller keeps its fd
        int pp[2]; CHECK(pipe2(pp, O_CLOEXEC) == 0);
        pid_t sp = spawn_owned({"/bin/sh", "-c", "echo via-stdio"}, {.stdio = {-1, pp[1], -1}});
        CHECK(fcntl(pp[1], F_GETFD) != -1);
        close(pp[1]); CHECK(read_all(pp[0]) == "via-stdio\n" && wait_owned(sp, 5s) == 0);
    }
    {   // stdio conflicts are EINVAL, before any fork
        int w = -1, rd[2]; CHECK(pipe2(rd, O_CLOEXEC) == 0);
        errno = 0; CHECK(spawn_owned({"/bin/true"}, {.stdin_write = &w, .stdio = {rd[0], -1, -1}}) == -1 && errno == EINVAL);
        errno = 0; CHECK(spawn_owned({"/bin/true"}, {.stdout_read = &out, .stdio = {-1, -1, rd[1]}}) == -1 && errno == EINVAL);
        CHECK(w == -1);
        close(rd[0]); close(rd[1]);
    }
    {   // spawn_owned_ssh and spawn_owned_ssh_stdin, with the fake ssh
        const string log = std::filesystem::path(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : ".") /
                           ("fake-ssh-" + std::to_string(getpid()) + ".log");
        std::filesystem::remove(log);
        setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
        setenv("WSMAC_FAKE_SSH_STDOUT", "out\n", 1);
        setenv("WSMAC_FAKE_SSH_STDERR", "Warning: Permanently added 'host'\n", 1);   // never on the stdout pipe
        setenv("WSMAC_FAKE_SSH_RC", "4", 1);
        setenv("WSMAC_FAKE_SSH_PROBE_RC", "5", 1);
        setenv("DISPLAY", ":0", 1);
        int probe = open("/dev/null", O_RDONLY);
        setenv("WSMAC_FAKE_SSH_PROBE_FD", std::to_string(probe).c_str(), 1);
        pid_t a = spawn_owned_ssh({WSMAC_FAKE_SSH, "-n", "host", "env"}, &out);
        CHECK(a > 0 && read_all(out) == "out\n" && wait_owned(a, 5s) == 5);   // -n: PROBE_RC
        int in = -1;
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "300", 1);   // keeps b alive while its fds are checked
        pid_t b = spawn_owned_ssh_stdin({WSMAC_FAKE_SSH, "host"}, &in);
        const auto fd_target = [&](int fd) {
            std::error_code ec;
            return std::filesystem::read_symlink("/proc/" + std::to_string(b) + "/fd/" + std::to_string(fd), ec).string();
        };
        CHECK(fd_target(1) == "/dev/null" && fd_target(2) == "/dev/null");   // stdout and stderr: /dev/null
        CHECK(b > 0 && write(in, "payload", 7) == 7);
        close(in);
        CHECK(wait_owned(b, 5s) == 4);
        std::ifstream f(log);
        const string logged((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(logged.find("arg:-n\narg:host\narg:env\n--end--\nprobe:closed\n") != npos);
        CHECK(logged.find("arg:host\n--stdin--\npayload--end--\nprobe:closed\n") != npos);
        pid_t e = spawn_owned_ssh({"/bin/sh", "-c", "echo ${DISPLAY-none}"}, &out);   // ssh spawns drop DISPLAY
        CHECK(read_all(out) == "none\n" && wait_owned(e, 5s) == 0);
        for (const char* n : {"WSMAC_FAKE_SSH_LOG", "WSMAC_FAKE_SSH_STDOUT", "WSMAC_FAKE_SSH_RC", "WSMAC_FAKE_SSH_PROBE_RC",
                              "WSMAC_FAKE_SSH_PROBE_FD", "WSMAC_FAKE_SSH_STDERR",
                              "WSMAC_FAKE_SSH_SLEEP_MS", "DISPLAY"}) unsetenv(n);
        close(probe);
        std::filesystem::remove(log);
    }
    {   // orphan check: the helper spawns /bin/sleep 60 owned and is SIGKILLed; PDEATHSIG ends the sleep
        pid_t helper = spawn_owned({self_exe(), "--spawn-and-die"}, {.stdout_read = &out});
        const pid_t orphan = static_cast<pid_t>(std::atoi(read_line(out).c_str()));
        close(out);
        CHECK(orphan > 0 && kill(orphan, 0) == 0);
        kill(helper, SIGKILL);
        CHECK(wait_owned(helper, 5s) == 128 + SIGKILL);
        const auto deadline = steady_clock::now() + 2s;
        while (!gone(orphan) && steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
        CHECK(gone(orphan));
    }
    {   // spawn_detached: a new session, not tracked, survives stop_child_processes
        pid_t d = spawn_detached({"/bin/sleep", "60"});
        CHECK(d > 0 && getsid(d) != getsid(0));
        CHECK(spawn_detached({"bin/sleep", "60"}) == -1);
        // cwd: the daemon does not keep the caller's directory busy (A4 hardening)
        pid_t rooted = spawn_detached({"/bin/sleep", "60"}, "/");
        CHECK(rooted > 0 && std::filesystem::read_symlink("/proc/" + std::to_string(rooted) + "/cwd") == "/");
        kill(rooted, SIGKILL);
        errno = 0;
        CHECK(spawn_detached({"/bin/sleep", "60"}, "/nonexistent-quince-dir") == -1 && errno == ENOENT);
        // the thread rule: die_with_parent = false outlives the short thread; it stays tracked
        pid_t kept = 0;
        std::thread([&] { kept = spawn_owned({"/bin/sleep", "60"}, {.die_with_parent = false}); }).join();
        std::this_thread::sleep_for(200ms); CHECK(kept > 0 && kill(kept, 0) == 0);
        pid_t owned = spawn_owned({"/bin/sleep", "60"});
        stop_child_processes();
        CHECK(wait_owned(kept, 6s).has_value() && kill(kept, 0) == -1);
        CHECK(wait_owned(owned, 6s).has_value() && kill(owned, 0) == -1);
        CHECK(kill(d, 0) == 0);   // the unrelated process survives
        errno = 0;
        CHECK(spawn_owned({"/bin/sleep", "60"}) == -1 && errno == ECANCELED);   // relaunch is blocked
        kill(d, SIGKILL);
    }
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "Owned children: groups, PDEATHSIG, signal reset, stdio, stop; unrelated processes survive.\n";
    return 0;
}
