#pragma once
// How host tools reach the guest's sshd: the system ssh, the guest key, the pinned host key file
// and the port, the hardened ssh options, and guest_exec, the one guest-command helper.
#include "wsm/child_processes.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/product.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/tcp_owner.hpp"
#include "wsm/wsmac_config.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

struct GuestSsh {
    std::filesystem::path ssh_exe;      // empty: ssh not found
    std::filesystem::path key;          // empty: no guest key
    std::filesystem::path known_hosts;  // pinned guest host key, under kGuestHostKeyAlias
    int port = wsm::product::kSshDefaultPort;
    std::filesystem::path qemu_exe;     // Quince's QEMU, which must serve `port` before the key is pinned
    // The stored wsm password, or empty. Set only while [user] passwordlessSudo is off (or macOS may still
    // lack its NOPASSWD file, guest_sudo_needs_password): every guest_run command then reads it from its
    // first stdin line, so Quince's own sudo works (guest_sudo_wrap). Never in argv.
    std::string sudo_password;
};

// The stored wsm password when it fits on one stdin line, else "" (none yet: setup, an imported disk).
inline std::string guest_sudo_password(const std::string& root) {
    std::string password, error;
    if (!read_runtime_password(root, password, error) || password.find_first_of(std::string("\n\0", 2)) != std::string::npos)
        return {};
    return password;
}

// Quince's own commands need the password for sudo: [user] passwordlessSudo is off, or it was off at the
// last guest setup and macOS may not have its NOPASSWD file back yet (the marker; deploy_guest_setup).
// With the switch on (the default) nothing is sent, so no wsm process can read the password.
inline bool guest_sudo_needs_password(const std::string& root) {
    std::error_code ec;
    return !load_wsmac_config(wsmac_config_path()).user_passwordless_sudo || std::filesystem::exists(sudo_password_marker(root), ec);
}

// known_hosts is P1 E3's pinned file; setup forgets it when the VM is re-created (TD-12).
inline GuestSsh guest_ssh_for_root(const std::string& root) {
    GuestSsh g;
    g.ssh_exe = find_ssh_tool("ssh", ssh_tool_directories());
    g.key = ssh_private_key_path(root);
    g.known_hosts = guest_known_hosts(root);
    g.port = runtime_ssh_port(root);
    g.qemu_exe = runtime_qemu_executable(root);
    if (guest_sudo_needs_password(root)) g.sudo_password = guest_sudo_password(root);
    return g;
}

// Hardening, key and port, then the pinned host key. No -T or -t: callers add one.
inline std::vector<std::string> guest_ssh_options(const GuestSsh& g, bool strict = false) {
    auto a = ssh_hardening_args();
    a.insert(a.end(), {"-i", ssh_percent_escape(g.key.string()), "-p", std::to_string(g.port)});
    const auto trust = ssh_trust_args(g.known_hosts, strict);
    a.insert(a.end(), trust.begin(), trust.end());
    return a;
}

// True when known_hosts holds a key for the alias (HashKnownHosts=no keeps it readable).
inline bool guest_host_key_pinned(const std::filesystem::path& known_hosts) {
    const std::string alias = wsm::product::kGuestHostKeyAlias;
    std::ifstream in(known_hosts);
    for (std::string line; std::getline(in, line);)
        if (line.rfind(alias + " ", 0) == 0 || line.rfind("[" + alias + "]:", 0) == 0) return true;
    return false;
}

// Security review I1: a guest output line is kept to this many bytes; the rest of it is dropped,
// so a guest that never sends a newline cannot grow quinced's memory.
inline constexpr size_t kMaxGuestLine = 64 * 1024;

// Splits guest output into lines without CR, each cut at kMaxGuestLine bytes.
class GuestLines {
public:
    explicit GuestLines(std::function<void(const std::string&)> on_line) : on_line_(std::move(on_line)) {}
    void feed(std::string_view data) {
        for (;;) {
            const size_t nl = data.find('\n');
            const std::string_view part = data.substr(0, nl);
            if (pending_.size() < kMaxGuestLine) pending_.append(part.substr(0, kMaxGuestLine - pending_.size()));
            if (nl == std::string_view::npos) return;
            emit();
            data.remove_prefix(nl + 1);
        }
    }
    // The last line, if it had no newline.
    void finish() {
        std::erase(pending_, '\r');
        if (!pending_.empty()) emit();
    }

private:
    void emit() {
        std::erase(pending_, '\r');
        on_line_(pending_);
        pending_.clear();
    }
    std::function<void(const std::string&)> on_line_;
    std::string pending_;
};

// The password line guest_sudo_wrap reads. The "#" makes it a comment if a shell ever reads its script
// ahead and runs the line itself: nothing runs and no error message repeats the password.
inline std::string guest_sudo_line(const GuestSsh& g) { return "#" + g.sudo_password + "\n"; }

// With a stored password, remote first reads it from stdin into QUINCE_SUDO_PW, and Quince's sudo
// wrapper (/usr/local/wsmac/sudo/sudo, from guest setup) comes first on PATH: its sudo -A asks
// quince-askpass, which prints that variable. So the existing "sudo -n ..." commands keep working
// when [user] passwordlessSudo is off. The caller sends guest_sudo_line(g) before any other stdin.
inline std::string guest_sudo_wrap(const GuestSsh& g, const std::string& remote) {
    if (g.sudo_password.empty()) return remote;
    return "IFS= read -r QUINCE_SUDO_PW; QUINCE_SUDO_PW=${QUINCE_SUDO_PW#\\#}; export QUINCE_SUDO_PW SUDO_ASKPASS=/usr/local/wsmac/libexec/quince-askpass "
           "PATH=/usr/local/wsmac/sudo:$PATH; " + remote;
}

// How a guest ssh is started: detail::spawn_ssh, or a test stub (P3 W2, WindowStreamer::set_spawn_for_tests).
using GuestSpawn = std::function<pid_t(const std::vector<std::string>& argv, int* stdout_read, int* stdin_write, bool merge_stderr)>;

namespace detail {
// ssh -T [-n] <guest_ssh_options(g)> -- wsm@127.0.0.1 <remote>; nullopt when the first connection
// is refused: before the host key is pinned, the port must be served by Quince's QEMU.
inline std::optional<std::vector<std::string>> guest_argv(const GuestSsh& g, const std::string& remote, bool no_stdin) {
    // shortcut: QEMU could lose the port between this check and ssh's connect (TOCTOU); closing that needs ssh to use a pre-connected fd.
    if (!guest_host_key_pinned(g.known_hosts)) {
        const auto owner = wsm::core::tcp_listener_owner(static_cast<uint16_t>(g.port));
        if (!owner || !process_runs_executable(*owner, g.qemu_exe)) {
            std::cerr << "[ssh] SSH port " << g.port << " is not served by Quince's QEMU; refusing the first connection\n";
            return std::nullopt;
        }
    }
    std::vector<std::string> argv = {g.ssh_exe.string(), "-T"};
    if (no_stdin) argv.push_back("-n");
    const auto opts = guest_ssh_options(g);
    argv.insert(argv.end(), opts.begin(), opts.end());
    argv.insert(argv.end(), {"--", "wsm@127.0.0.1", remote});
    return argv;
}

// guest_exec's body: output (stdout, plus stderr when merge_stderr) goes to sink as it arrives;
// an empty sink sends stdout to /dev/null.
// timeout_rc is returned when timeout_ms ran out and ssh was killed.
inline int guest_run(const GuestSsh& g, const std::string& remote, uint32_t timeout_ms,
                     const std::function<void(std::string_view)>& sink, const std::string* stdin_text, bool merge_stderr,
                     int timeout_rc = -1, const GuestSpawn* spawn = nullptr) {
    std::string with_password;   // guest_sudo_wrap's first stdin line, then the caller's text
    if (!g.sudo_password.empty()) {
        with_password = guest_sudo_line(g) + (stdin_text ? *stdin_text : std::string());
        stdin_text = &with_password;
    }
    const auto planned = guest_argv(g, guest_sudo_wrap(g, remote), !stdin_text);
    if (!planned) return -1;
    const auto& argv = *planned;

    int out_fd = -1, in_fd = -1;
    // spawn_owned_ssh / spawn_owned_ssh_stdin with both pipes at once (stdin text and output together).
    int* const out_p = sink ? &out_fd : nullptr;
    int* const in_p = stdin_text ? &in_fd : nullptr;
    const pid_t pid = spawn ? (*spawn)(argv, out_p, in_p, merge_stderr) : detail::spawn_ssh(argv, out_p, in_p, merge_stderr);
    if (pid < 0) return -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    const auto left_ms = [&] {
        const auto d = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        return d.count() > 0 ? d : std::chrono::milliseconds(0);
    };
    // A guest that exits before reading its stdin must not kill this process with SIGPIPE.
    sigset_t pipe_set, old_set;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set);
    size_t written = 0;
    if (in_fd >= 0) {
        fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL) | O_NONBLOCK);
        if (stdin_text->empty()) { close(in_fd); in_fd = -1; }
    }
    bool timed_out = false;
    while (in_fd >= 0 || out_fd >= 0) {
        const auto left = left_ms();
        if (left.count() == 0) { timed_out = true; break; }
        pollfd p[2] = {{in_fd, POLLOUT, 0}, {out_fd, POLLIN, 0}};   // a negative fd is skipped
        const int n = poll(p, 2, static_cast<int>(std::min<long long>(left.count(), INT_MAX)));
        if (n < 0 && errno != EINTR) break;
        if (n <= 0) continue;
        if (in_fd >= 0 && p[0].revents) {
            const ssize_t w = write(in_fd, stdin_text->data() + written, stdin_text->size() - written);
            if (w > 0) written += static_cast<size_t>(w);
            if ((w < 0 && errno != EAGAIN && errno != EINTR) || written == stdin_text->size()) { close(in_fd); in_fd = -1; }
        }
        if (out_fd >= 0 && p[1].revents) {
            char buf[4096];
            const ssize_t r = read(out_fd, buf, sizeof buf);
            if (r > 0) sink(std::string_view(buf, static_cast<size_t>(r)));
            else if (r == 0 || (errno != EAGAIN && errno != EINTR)) { close(out_fd); out_fd = -1; }
        }
    }
    if (in_fd >= 0) close(in_fd);
    if (out_fd >= 0) close(out_fd);
    timespec zero{};
    while (sigtimedwait(&pipe_set, nullptr, &zero) > 0) {}   // drop a SIGPIPE raised by our write
    pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
    const auto rc = timed_out ? std::nullopt : wait_owned(pid, left_ms());
    // A short grace keeps the overrun past timeout_ms to about 200 ms (ssh exits promptly on SIGTERM).
    if (!rc) { kill_owned(pid, std::chrono::milliseconds(200)); return timeout_rc; }
    // A guest that stopped reading early may have run a truncated script: never give its exit code.
    if (stdin_text && written != stdin_text->size()) return -1;
    return *rc;
}
} // namespace detail

// ssh -T [-n] <guest_ssh_options(g)> -- wsm@127.0.0.1 <remote>. stdin_text == nullptr: -n (stdin
// /dev/null); otherwise the text is written to ssh's stdin. *out gets stdout (stderr is dropped).
// Returns the exit code, or -1 on timeout (the ssh is killed), stdin not fully written, spawn
// failure, or a refused first connection: before the host key is pinned, the port must be served
// by Quince's QEMU, so accept-new never pins a key offered by another program squatting on the
// port (Important 10).
inline int guest_exec(const GuestSsh& g, const std::string& remote, uint32_t timeout_ms,
                      std::string* out = nullptr, const std::string* stdin_text = nullptr) {
    if (out) out->clear();
    std::function<void(std::string_view)> sink;
    if (out) sink = [out](std::string_view d) { out->append(d); };
    return detail::guest_run(g, remote, timeout_ms, sink, stdin_text, false);
}

// guest_exec, with each stdout or stderr line (CR removed, cut at kMaxGuestLine) handed to on_line
// on the calling thread as it arrives. Same exit codes as guest_exec, except timeout_rc on a timeout.
inline int guest_exec_lines(const GuestSsh& g, const std::string& remote, uint32_t timeout_ms,
                            const std::function<void(const std::string& line)>& on_line,
                            const std::string* stdin_text = nullptr, int timeout_rc = -1) {
    GuestLines lines(on_line);
    const int rc = detail::guest_run(g, remote, timeout_ms, [&](std::string_view d) { lines.feed(d); }, stdin_text, true, timeout_rc);
    lines.finish();
    return rc;
}

// A guest path relative to the guest's home for guest_copy_to: ^[A-Za-z0-9._/-]{1,200}$ with no ".."
// segment, so it needs no quoting and stays under ~.
inline bool guest_rel_path_ok(std::string_view rel) {
    if (rel.empty() || rel.size() > 200) return false;
    for (char c : rel)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '/' || c == '-'))
            return false;
    for (size_t b = 0; b <= rel.size();) {
        const size_t e = std::min(rel.find('/', b), rel.size());
        if (rel.substr(b, e - b) == "..") return false;
        b = e + 1;
    }
    return true;
}

// Copies everything readable from src_fd to ~/<remote_rel> in the guest: ssh's stdin is src_fd
// itself (no host shell, no scp). False for a refused remote_rel, a failed ssh or a timeout.
inline bool guest_copy_to(const GuestSsh& g, int src_fd, const std::string& remote_rel, uint32_t timeout_ms) {
    if (src_fd < 0 || !guest_rel_path_ok(remote_rel)) return false;
    const size_t slash = remote_rel.rfind('/');
    const std::string remote = (slash == std::string::npos ? std::string() : "mkdir -p ~/" + remote_rel.substr(0, slash) + " && ") +
                               "cat > ~/" + remote_rel;
    const auto argv = detail::guest_argv(g, remote, false);
    if (!argv) return false;
    const int null_fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_fd < 0) return false;
    SpawnOptions o;
    o.stdio = {src_fd, null_fd, null_fd};
    o.unset_env = kHeadlessUnsetEnv;
    const pid_t pid = spawn_owned(*argv, o);
    ::close(null_fd);
    if (pid < 0) return false;
    const auto rc = wait_owned(pid, std::chrono::milliseconds(timeout_ms));
    if (!rc) { kill_owned(pid, std::chrono::milliseconds(200)); return false; }
    return *rc == 0;
}

// Copies the guest file remote_abs to local: `cat -- '<remote_abs>'` into an O_EXCL 0600 temp file
// next to local, renamed into place. False, and no file, on failure or past max_bytes.
inline bool guest_copy_from(const GuestSsh& g, const std::string& remote_abs, const std::filesystem::path& local,
                            uint64_t max_bytes, uint32_t timeout_ms, const GuestSpawn* spawn = nullptr) {
    static std::atomic<unsigned> counter{0};
    std::filesystem::path tmp = local;
    tmp += ".tmp-" + std::to_string(::getpid()) + "-" + std::to_string(++counter);
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    uint64_t total = 0;
    bool ok = true;
    // shortcut: past max_bytes the rest is read and dropped until ssh ends or timeout_ms; add an abort to guest_run if a guest ever streams that long.
    const int rc = detail::guest_run(g, "cat -- " + guest_shell_quote(remote_abs), timeout_ms, [&](std::string_view d) {
        total += d.size();
        if (!ok || total > max_bytes) { ok = false; return; }
        for (size_t done = 0; done < d.size();) {
            const ssize_t n = ::write(fd, d.data() + done, d.size() - done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { ok = false; return; }
            done += static_cast<size_t>(n);
        }
    }, nullptr, false, -1, spawn);
    ok = ::close(fd) == 0 && ok && rc == 0;
    if (!ok || ::rename(tmp.c_str(), local.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

} // namespace wsm::runtime
