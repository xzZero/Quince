#pragma once
// How host tools reach the guest's sshd: the system ssh, the guest key, the pinned host key file
// and the port, the hardened ssh options, and guest_exec, the one guest-command helper.
#include "wsm/child_processes.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/product.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/tcp_owner.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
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
};

// known_hosts is P1 E3's pinned file; setup forgets it when the VM is re-created (TD-12).
inline GuestSsh guest_ssh_for_root(const std::string& root) {
    GuestSsh g;
    g.ssh_exe = find_ssh_tool("ssh", ssh_tool_directories());
    g.key = ssh_private_key_path(root);
    g.known_hosts = guest_known_hosts(root);
    g.port = runtime_ssh_port(root);
    g.qemu_exe = runtime_qemu_executable(root);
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

namespace detail {
// guest_exec's body: output (stdout, plus stderr when merge_stderr) goes to sink as it arrives;
// an empty sink sends stdout to /dev/null.
inline int guest_run(const GuestSsh& g, const std::string& remote, uint32_t timeout_ms,
                     const std::function<void(std::string_view)>& sink, const std::string* stdin_text, bool merge_stderr) {
    // shortcut: QEMU could lose the port between this check and ssh's connect (TOCTOU); closing that needs ssh to use a pre-connected fd.
    if (!guest_host_key_pinned(g.known_hosts)) {
        const auto owner = wsm::core::tcp_listener_owner(static_cast<uint16_t>(g.port));
        if (!owner || !process_runs_executable(*owner, g.qemu_exe)) {
            std::cerr << "[ssh] SSH port " << g.port << " is not served by Quince's QEMU; refusing the first connection\n";
            return -1;
        }
    }
    std::vector<std::string> argv = {g.ssh_exe.string(), "-T"};
    if (!stdin_text) argv.push_back("-n");
    const auto opts = guest_ssh_options(g);
    argv.insert(argv.end(), opts.begin(), opts.end());
    argv.insert(argv.end(), {"--", "wsm@127.0.0.1", remote});

    int out_fd = -1, in_fd = -1;
    // spawn_owned_ssh / spawn_owned_ssh_stdin with both pipes at once (stdin text and output together).
    const pid_t pid = detail::spawn_ssh(argv, sink ? &out_fd : nullptr, stdin_text ? &in_fd : nullptr, merge_stderr);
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
    if (!rc) { kill_owned(pid, std::chrono::milliseconds(200)); return -1; }
    return *rc;
}
} // namespace detail

// ssh -T [-n] <guest_ssh_options(g)> -- wsm@127.0.0.1 <remote>. stdin_text == nullptr: -n (stdin
// /dev/null); otherwise the text is written to ssh's stdin. *out gets stdout (stderr is dropped).
// Returns the exit code, or -1 on timeout (the ssh is killed), spawn failure, or a refused first
// connection: before the host key is pinned, the port must be served by Quince's QEMU, so
// accept-new never pins a key offered by another program squatting on the port (Important 10).
inline int guest_exec(const GuestSsh& g, const std::string& remote, uint32_t timeout_ms,
                      std::string* out = nullptr, const std::string* stdin_text = nullptr) {
    if (out) out->clear();
    std::function<void(std::string_view)> sink;
    if (out) sink = [out](std::string_view d) { out->append(d); };
    return detail::guest_run(g, remote, timeout_ms, sink, stdin_text, false);
}

// guest_exec, with each stdout or stderr line (CR removed, cut at kMaxGuestLine) handed to on_line
// on the calling thread as it arrives. Same exit codes as guest_exec.
inline int guest_exec_lines(const GuestSsh& g, const std::string& remote, uint32_t timeout_ms,
                            const std::function<void(const std::string& line)>& on_line,
                            const std::string* stdin_text = nullptr) {
    GuestLines lines(on_line);
    const int rc = detail::guest_run(g, remote, timeout_ms, [&](std::string_view d) { lines.feed(d); }, stdin_text, true);
    lines.finish();
    return rc;
}

} // namespace wsm::runtime
