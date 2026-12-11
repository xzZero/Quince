#include "wsmac/cli.hpp"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iostream>
#include <optional>

namespace wsmac {
namespace {

constexpr const char* kDestination = "wsm@127.0.0.1";   // the existing guest user (G1)
constexpr uint32_t kSideCallMs = 5000;                   // stop and probe calls
constexpr auto kTermGrace = std::chrono::seconds(5);     // SIGTERM/SIGHUP: how long ssh gets

int g_sig_pipe[2] = {-1, -1};   // self-pipe: handlers write the signal number, the main loop reads it

void on_signal(int sig) {
    const int saved = errno;
    const unsigned char b = static_cast<unsigned char>(sig);
    if (write(g_sig_pipe[1], &b, 1) < 0) {}
    errno = saved;
}

bool install_handlers() {
    if (g_sig_pipe[0] < 0 && pipe2(g_sig_pipe, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    unsigned char drop[64];
    while (read(g_sig_pipe[0], drop, sizeof drop) > 0) {}   // a signal from before this session
    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    // L-227: unconditionally, also over a SIG_IGN inherited from `&` or a parent shell.
    for (int s : {SIGINT, SIGTERM, SIGHUP}) sigaction(s, &sa, nullptr);
    return true;
}

// ssh without a PTY leaves the guest command running when killed (G8): signal it by run id.
// guest_exec runs in its own process group, so a further Ctrl+C cannot kill it.
void stop_guest(const wsm::runtime::GuestSsh& g, const std::string& run_id, int sig) {
    wsm::runtime::guest_exec(g, stop_command(run_id, sig), kSideCallMs);
}

} // namespace

Mode choose_mode(bool stdin_is_tty, bool stdout_is_tty) {
    return stdin_is_tty && stdout_is_tty ? Mode::Pty : Mode::Pipe;
}

std::vector<std::string> session_argv(const wsm::runtime::GuestSsh& g, Mode mode, const std::string& remote_command) {
    std::vector<std::string> argv = {g.ssh_exe.string(), mode == Mode::Pty ? "-tt" : "-T"};
    const auto opts = wsm::runtime::guest_ssh_options(g, /*strict=*/true);
    argv.insert(argv.end(), opts.begin(), opts.end());
    // "--" ends ssh's options, so neither the destination nor the command is read as one.
    argv.insert(argv.end(), {"--", kDestination, remote_command});
    return argv;
}

int run_session(const wsm::runtime::GuestSsh& g, Mode mode, const std::string& remote_command,
                const std::string& run_id, StdFds fds, const std::function<bool()>& guest_running) {
    if (!install_handlers()) {
        std::cerr << "quince: cannot set up signal handling: " << std::strerror(errno) << "\n";
        return 255;
    }
    wsm::runtime::SpawnOptions o;
    o.own_process_group = false;   // the terminal's job: a PTY session gets the tty's signals and resizes
    o.die_with_parent = true;      // a hard-killed quince takes ssh with it
    o.ignore_sigint = true;        // pipe mode: SIGINT is quince's to turn into a guest stop
    o.stdio = {fds.in, fds.out, fds.err};   // quince never copies data, so binary pipes stay clean
    o.unset_env = wsm::runtime::kHeadlessUnsetEnv;
    // A SIGKILLed ssh -tt cannot put the tty back from raw mode, so quince does it after the reap.
    termios tty{};
    const bool restore_tty = mode == Mode::Pty && tcgetattr(fds.in, &tty) == 0;
    const pid_t ssh = wsm::runtime::spawn_owned(session_argv(g, mode, remote_command), o);
    if (ssh < 0) {
        std::cerr << "quince: cannot start " << g.ssh_exe.string() << ": " << std::strerror(errno) << "\n";
        return 255;
    }
    // Pty mode: ssh -tt puts the tty in raw mode, so Ctrl+C reaches the guest as \x03; a SIGINT that
    // still arrives (kill -INT) is handled as in pipe mode.
    int presses = 0, term_sig = 0;
    std::chrono::steady_clock::time_point term_deadline;
    std::optional<int> code;
    while (!(code = wsm::runtime::detail::reap(ssh))) {
        pollfd p{g_sig_pipe[0], POLLIN, 0};
        if (poll(&p, 1, 100) > 0) {
            unsigned char sigs[16];
            const ssize_t n = read(g_sig_pipe[0], sigs, sizeof sigs);
            for (ssize_t i = 0; i < n; ++i) {
                if (sigs[i] == SIGINT && !term_sig) {
                    if (++presses >= 3) wsm::runtime::detail::signal_owned(ssh, SIGKILL);
                    else stop_guest(g, run_id, presses == 1 ? 2 : 15);
                } else if ((sigs[i] == SIGTERM || sigs[i] == SIGHUP) && !term_sig) {
                    term_sig = sigs[i];
                    // Before the stop call, which may itself take up to kSideCallMs.
                    term_deadline = std::chrono::steady_clock::now() + kTermGrace;
                    stop_guest(g, run_id, 15);
                }
            }
        }
        if (term_sig && std::chrono::steady_clock::now() >= term_deadline) wsm::runtime::detail::signal_owned(ssh, SIGKILL);
    }
    if (restore_tty) {
        // SIGTTOU blocked: a background quince sets the mode instead of being stopped.
        sigset_t ttou, old;
        sigemptyset(&ttou);
        sigaddset(&ttou, SIGTTOU);
        pthread_sigmask(SIG_BLOCK, &ttou, &old);
        tcsetattr(fds.in, TCSANOW, &tty);
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
    }
    if (term_sig) return 128 + term_sig;
    // 255 is ssh's own failure, or a guest command that really exited 255: a probe tells them apart.
    // OpenSSH also gives 127 when the guest side died by a signal, as in a guest shutdown (L-230);
    // unreachable then means the session was cut. During a macOS shutdown sshd still takes new
    // connections for a moment, so the probe passes: quinced's view of the VM decides then.
    if ((*code == 255 || *code == 127) &&
        (wsm::runtime::guest_exec(g, "true", kSideCallMs) != 0 || (guest_running && !guest_running()))) {
        std::cerr << "quince: cannot reach the macOS guest on 127.0.0.1:" << g.port << "\n";
        return 255;
    }
    return *code;
}

} // namespace wsmac
