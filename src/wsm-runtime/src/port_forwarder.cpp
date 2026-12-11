#include "wsm/port_forwarder.hpp"

#include "wsm/child_processes.hpp"
#include "wsm/port_forward.hpp"
#include "wsm/product.hpp"

#include <algorithm>
#include <memory>

namespace wsm::runtime {
namespace {

constexpr const wchar_t* kDestination = L"wsm@127.0.0.1";

std::vector<std::wstring> ssh_argv(const GuestSsh& g, std::vector<std::wstring> head, const std::string& remote) {
    std::vector<std::wstring> argv = {g.ssh_exe.wstring()};
    argv.insert(argv.end(), head.begin(), head.end());
    for (auto& o : guest_ssh_options(g)) argv.push_back(std::move(o));
    argv.push_back(L"--");
    argv.push_back(kDestination);
    if (!remote.empty()) argv.emplace_back(remote.begin(), remote.end());   // ASCII watcher loop
    return argv;
}

void end_process(HANDLE h) {
    TerminateProcess(h, 1);
    WaitForSingleObject(h, 1000);
    CloseHandle(h);
}

} // namespace

PortForwarder::PortForwarder(std::function<std::optional<GuestSsh>()> ssh, Spawn spawn,
                             std::function<bool()> guest_connected, std::function<WsmacConfig()> config,
                             std::function<void(const std::string&)> log, std::function<bool(uint16_t)> host_port_free)
    : ssh_(std::move(ssh)), spawn_(std::move(spawn)), guest_connected_(std::move(guest_connected)),
      config_(std::move(config)), log_(std::move(log)), host_port_free_(std::move(host_port_free)) {}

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
    for (const auto& [port, h] : forwards_) ports.push_back(port);
    return ports;
}

bool PortForwarder::wait_stop(DWORD ms) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait_for(l, std::chrono::milliseconds(ms), [this] { return stop_; });
    return stop_;
}

void PortForwarder::kill_forwards() {
    std::map<uint16_t, HANDLE> ending;
    {
        std::lock_guard<std::mutex> l(mu_);
        ending.swap(forwards_);
    }
    // Outside mu_, so forwarded() stays quick (L5). All are terminated before any wait, so up to
    // 64 forwards end in about one wait, not one each.
    for (const auto& [port, h] : ending) TerminateProcess(h, 1);
    for (const auto& [port, h] : ending) end_process(h);
    skipped_.clear();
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
        if (!g || g->ssh_exe.empty() || g->key.empty()) {
            wait_stop(2000);
            continue;
        }
        watch(*g, cfg);
        kill_forwards();
        if (!wait_stop(0) && guest_connected_()) wait_stop(2000);   // the watcher died: back off
    }
    kill_forwards();
}

void PortForwarder::watch(const GuestSsh& g, const WsmacConfig& cfg) {
    HANDLE out = nullptr;
    HANDLE watcher = spawn_(ssh_argv(g, {L"-T"}, port_watch_command()), &out);
    if (!watcher) {
        if (out) CloseHandle(out);
        log_("port watcher did not start");
        return;
    }
    std::string buf;
    while (!wait_stop(0) && guest_connected_()) {
        DWORD avail = 0;
        if (!PeekNamedPipe(out, nullptr, 0, nullptr, &avail, nullptr)) break;   // writer gone
        if (avail == 0) {
            if (WaitForSingleObject(watcher, 0) == WAIT_OBJECT_0) break;
            {   // forwards that died (ExitOnForwardFailure, guest gone) are dropped and not retried
                std::lock_guard<std::mutex> l(mu_);
                for (auto it = forwards_.begin(); it != forwards_.end();) {
                    if (WaitForSingleObject(it->second, 0) != WAIT_OBJECT_0) { ++it; continue; }
                    CloseHandle(it->second);
                    failed_.insert(it->first);
                    log_("forward " + std::to_string(it->first) + " exited");
                    it = forwards_.erase(it);
                }
            }
            wait_stop(200);
            continue;
        }
        char chunk[4096];
        DWORD got = 0;
        if (!ReadFile(out, chunk, std::min<DWORD>(avail, sizeof(chunk)), &got, nullptr) || got == 0) break;
        buf.append(chunk, got);
        for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (const auto ports = parse_port_line(line)) on_report(g, *ports, cfg);
        }
        if (buf.size() > 65536) buf.clear();   // no newline in 64 KiB: not a watcher line
    }
    end_process(watcher);
    CloseHandle(out);
}

void PortForwarder::on_report(const GuestSsh& g, const std::vector<uint16_t>& reported, const WsmacConfig& cfg) {
    std::vector<uint16_t> excluded = cfg.network_exclude_ports;
    excluded.push_back(wsm::product::kApiPort);      // never take WSMac's own ports
    excluded.push_back(wsm::product::kWebDavPort);
    // B-5: a manual TCP rule owns its host port. Read fresh, so a rule added while macOS runs counts.
    for (const auto& r : config_().port_rules)
        if (!r.udp) excluded.push_back(r.host_port);
    const auto unreported = [&](uint16_t p) { return std::find(reported.begin(), reported.end(), p) == reported.end(); };
    for (auto* set : {&skipped_, &failed_})
        for (auto it = set->begin(); it != set->end();) it = unreported(*it) ? set->erase(it) : std::next(it);

    const PortDiff diff = diff_ports(forwarded(), reported, excluded);
    for (uint16_t p : diff.remove) {
        HANDLE h = nullptr;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (auto it = forwards_.find(p); it != forwards_.end()) {
                h = it->second;
                forwards_.erase(it);
            }
        }
        if (!h) continue;
        end_process(h);   // outside mu_ (L5)
        log_("unforward " + std::to_string(p));
    }
    for (uint16_t p : diff.add) {
        if (failed_.count(p)) continue;
        if (forwarded().size() >= kMaxForwards) {
            if (skipped_.insert(p).second) log_("skip " + std::to_string(p) + ": forward limit " + std::to_string(kMaxForwards) + " reached");
            continue;
        }
        if (!host_port_free_(p)) {
            if (skipped_.insert(p).second) log_("skip " + std::to_string(p) + ": host port in use");
            continue;
        }
        skipped_.erase(p);
        const std::wstring port = std::to_wstring(p);
        HANDLE h = spawn_(ssh_argv(g, {L"-N", L"-T", L"-o", L"ExitOnForwardFailure=yes", L"-L",
                                       L"127.0.0.1:" + port + L":localhost:" + port}, {}), nullptr);
        if (!h) {
            failed_.insert(p);
            log_("forward " + std::to_string(p) + " did not start");
            continue;
        }
        std::lock_guard<std::mutex> l(mu_);
        forwards_[p] = h;
        log_("forward " + std::to_string(p));
    }
}

HANDLE spawn_owned_ssh_io(const std::vector<std::wstring>& argv, HANDLE* stdout_read, HANDLE* stdin_write) {
    return spawn_owned(argv, stdout_read, stdin_write);
}
HANDLE spawn_owned_io_in_job(const std::vector<std::wstring>& argv, HANDLE* stdout_read, HANDLE* stdin_write, HANDLE job,
                             const std::filesystem::path& work_dir) {
    return spawn_owned(argv, stdout_read, stdin_write, job, work_dir.empty() ? nullptr : work_dir.c_str());
}

} // namespace wsm::runtime
