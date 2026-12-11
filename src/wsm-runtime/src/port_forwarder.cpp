#include "wsm/port_forwarder.hpp"

#include "wsm/child_processes.hpp"
#include "wsm/paths.hpp"
#include "wsm/port_forward.hpp"
#include "wsm/product.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>

namespace wsm::runtime {
namespace {

constexpr const char* kDestination = "wsm@127.0.0.1";
constexpr std::chrono::milliseconds kGrace{1000};

std::vector<std::string> ssh_argv(const GuestSsh& g, const std::vector<std::string>& head, const std::string& remote) {
    std::vector<std::string> argv = {g.ssh_exe.string()};
    argv.insert(argv.end(), head.begin(), head.end());
    for (auto& o : guest_ssh_options(g, /*strict=*/true)) argv.push_back(std::move(o));   // loop() waits for the pinned key
    argv.push_back("--");
    argv.push_back(kDestination);
    if (!remote.empty()) argv.push_back(remote);
    return argv;
}

} // namespace

bool reserved_port(uint16_t p) {
    using namespace wsm::product;
    return p < 1024 || p == kApiPort || p == kWebDavPort || p == wsm::core::api_port() || p == wsm::core::webdav_port() ||
           p == kSshDefaultPort || (p >= kSshRangeFirst && p <= kSshRangeLast) || p == 17521 || p == 17421;
}

PortForwarder::PortForwarder(std::function<std::optional<GuestSsh>()> ssh, Spawn spawn,
                             std::function<bool()> guest_connected, std::function<WsmacConfig()> config,
                             std::function<void(const std::string&)> log, std::function<bool(uint16_t)> port_free)
    : ssh_(std::move(ssh)), spawn_(std::move(spawn)), guest_connected_(std::move(guest_connected)),
      config_(std::move(config)), log_(std::move(log)), port_free_(std::move(port_free)) {}

PortForwarder::~PortForwarder() { stop(); }

void PortForwarder::start() {
    std::lock_guard<std::mutex> l(mu_);
    if (thread_.joinable() || stop_) return;
    thread_ = std::thread([this] { loop(); });
}

void PortForwarder::stop() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::vector<uint16_t> PortForwarder::forwarded() const {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<uint16_t> ports;
    for (const auto& [port, pid] : forwards_) ports.push_back(port);
    return ports;
}

bool PortForwarder::wait_stop(int ms) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return stop_; });
    return stop_;
}

void PortForwarder::kill_forwards(pid_t watcher) {
    std::vector<pid_t> ending;
    if (watcher > 0) ending.push_back(watcher);
    {
        std::lock_guard<std::mutex> l(mu_);
        for (const auto& [port, pid] : forwards_) ending.push_back(pid);
        forwards_.clear();
    }
    // Outside mu_, so forwarded() stays quick (L5). One shared 1 s grace, so up to 64 forwards end
    // in about one grace, not one each; kill_owned sends SIGKILL to whatever is left and reaps.
    const auto deadline = std::chrono::steady_clock::now() + kGrace;
    for (pid_t pid : ending)
        kill_owned(pid, std::max(std::chrono::milliseconds(0), std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                   deadline - std::chrono::steady_clock::now())));
    skipped_.clear();
    flood_logged_ = false;
    failed_.clear();
}

void PortForwarder::loop() {
    while (!wait_stop(0)) {
        const WsmacConfig cfg = config_();
        if (!guest_connected_() || !cfg.network_localhost_forwarding) {
            kill_forwards();
            wait_stop(500);
            continue;
        }
        const auto g = ssh_();
        // Never the first connection: guest_link pins the guest host key (guest_argv's rule).
        if (!g || g->ssh_exe.empty() || g->key.empty() || !guest_host_key_pinned(g->known_hosts)) {
            wait_stop(2000);
            continue;
        }
        watch(*g, cfg);
        if (!wait_stop(0) && guest_connected_()) wait_stop(2000);   // the watcher died: back off
    }
    kill_forwards();
}

void PortForwarder::watch(const GuestSsh& g, const WsmacConfig& cfg) {
    int out = -1;
    const pid_t watcher = spawn_(ssh_argv(g, {"-T"}, port_watch_command()), &out);
    if (watcher <= 0) {
        if (out >= 0) close(out);
        log_("port watcher did not start");
        return;
    }
    std::string buf;
    while (!wait_stop(0) && guest_connected_()) {
        {   // forwards that died (ExitOnForwardFailure, guest gone) are reaped, dropped and not retried
            std::vector<uint16_t> dead;
            {
                std::lock_guard<std::mutex> l(mu_);
                for (auto it = forwards_.begin(); it != forwards_.end();) {
                    if (!wait_owned(it->second, std::chrono::milliseconds(0))) { ++it; continue; }
                    dead.push_back(it->first);
                    it = forwards_.erase(it);
                }
            }
            for (uint16_t p : dead) {
                failed_.insert(p);
                log_("forward " + std::to_string(p) + " exited");
            }
        }
        pollfd pfd{out, POLLIN, 0};
        const int r = poll(&pfd, 1, 200);
        if (r < 0 && errno != EINTR) break;
        if (r <= 0) continue;
        char chunk[4096];
        const ssize_t got = read(out, chunk, sizeof chunk);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;   // the watcher is gone
        buf.append(chunk, static_cast<size_t>(got));
        for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (const auto ports = parse_port_line(line)) on_report(g, *ports, cfg);
        }
        if (buf.size() > 65536) buf.clear();   // no newline in 64 KiB: not a watcher line
    }
    close(out);
    kill_forwards(watcher);
}

void PortForwarder::on_report(const GuestSsh& g, const std::vector<uint16_t>& reported, const WsmacConfig& cfg) {
    if (reported.size() > kMaxReportPorts) {
        if (!flood_logged_) log_("dropped a port report: over " + std::to_string(kMaxReportPorts) + " ports");
        flood_logged_ = true;
        return;
    }
    std::vector<uint16_t> excluded = cfg.network_exclude_ports;
    // B-5: a manual TCP rule owns its host port. Read fresh, so a rule added while macOS runs counts.
    for (const auto& r : config_().port_rules)
        if (!r.udp) excluded.push_back(r.host_port);
    const auto unreported = [&](uint16_t p) { return std::find(reported.begin(), reported.end(), p) == reported.end(); };
    for (auto* set : {&skipped_, &failed_})
        for (auto it = set->begin(); it != set->end();) it = unreported(*it) ? set->erase(it) : std::next(it);
    // Each skip is logged once, until the guest stops reporting that port.
    const auto skip = [&](uint16_t p, const char* why) {
        if (skipped_.insert(p).second) log_("skip " + std::to_string(p) + ": " + why);
    };

    const PortDiff diff = diff_ports(forwarded(), reported, excluded);
    for (uint16_t p : diff.remove) {
        pid_t pid = -1;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (auto it = forwards_.find(p); it != forwards_.end()) {
                pid = it->second;
                forwards_.erase(it);
            }
        }
        if (pid <= 0) continue;
        kill_owned(pid, kGrace);   // outside mu_ (L5)
        log_("unforward " + std::to_string(p));
    }
    size_t started = 0;
    for (uint16_t p : diff.add) {
        if (failed_.count(p)) continue;
        if (reserved_port(p) || p == g.port) { skip(p, "reserved"); continue; }
        if (forwarded().size() >= kMaxForwards) { skip(p, "limit"); continue; }
        if (started >= kMaxNewPerReport) continue;   // the next report (2 s) starts the next ones
        if (!port_free_(p)) { skip(p, "host port in use"); continue; }
        skipped_.erase(p);
        const std::string port = std::to_string(p);
        const pid_t pid = spawn_(ssh_argv(g, {"-N", "-o", "ExitOnForwardFailure=yes", "-L",
                                              "127.0.0.1:" + port + ":localhost:" + port}, {}), nullptr);
        ++started;
        if (pid <= 0) {
            failed_.insert(p);
            log_("forward " + port + " did not start");
            continue;
        }
        std::lock_guard<std::mutex> l(mu_);
        forwards_[p] = pid;
        log_("forward " + port);
    }
}

} // namespace wsm::runtime
