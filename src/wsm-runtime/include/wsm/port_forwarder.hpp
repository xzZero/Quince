#pragma once
// Automatic localhost forwarding (P2 E2): one watcher ssh session reports the guest user's TCP
// listeners (port_watch_command), and each reported port gets its own
// "ssh -N -L 127.0.0.1:p:localhost:p". Ports are detected, not configured: after a VM restart the
// forwards come back once the guest listens again. Never touches the guest activity clock.
//
// Thread rule (I15): every spawn, wait and kill runs on the forwarder's own loop thread, which
// lives from start() to stop(); stop() kills and reaps every child before that thread exits, so
// the children's PDEATHSIG (tied to the forking thread) never fires early.
#include "wsm/guest_ssh.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/wsmac_config.hpp"

#include <sys/types.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace wsm::runtime {

// The host ports a guest listener never gets: privileged ports, Quince's API and WebDAV ports (the
// constants and this run's api_port()/webdav_port()), the guest SSH ports, and WSMac's and WSM's
// API ports (17521, 17421) so a side-by-side install keeps them.
bool reserved_port(uint16_t p);

class PortForwarder {
public:
    // Starts argv and returns its pid, or -1. When stdout_read is non-null it receives the read
    // end of the child's stdout. The real one is P1's spawn_owned_ssh.
    using Spawn = std::function<pid_t(const std::vector<std::string>& argv, int* stdout_read)>;

    PortForwarder(std::function<std::optional<GuestSsh>()> ssh, Spawn spawn, std::function<bool()> guest_connected,
                  std::function<WsmacConfig()> config, std::function<void(const std::string&)> log,
                  std::function<bool(uint16_t)> port_free = [](uint16_t p) { return tcp_port_free(p); });
    ~PortForwarder();
    PortForwarder(const PortForwarder&) = delete;
    PortForwarder& operator=(const PortForwarder&) = delete;

    static constexpr size_t kMaxForwards = 64;   // M1, L-204: a guest cannot make quinced start unbounded ssh children
    static constexpr size_t kMaxNewPerReport = 4;   // stays under sshd's MaxStartups (10:30:100)
    static constexpr size_t kMaxReportPorts = 1024;   // a longer report is dropped whole (no quadratic diff, no log flood)

    void start();
    void stop();   // SIGTERM to every child, SIGKILL after 1 s, reaps all and joins; safe to call twice

    std::vector<uint16_t> forwarded() const;
    bool active() const { return !forwarded().empty(); }

private:
    void loop();
    bool wait_stop(int ms);   // true when stop() was called
    void watch(const GuestSsh& g, const WsmacConfig& cfg);
    void on_report(const GuestSsh& g, const std::vector<uint16_t>& reported, const WsmacConfig& cfg);
    void kill_forwards(pid_t watcher = -1);

    std::function<std::optional<GuestSsh>()> ssh_;
    Spawn spawn_;
    std::function<bool()> guest_connected_;
    std::function<WsmacConfig()> config_;
    std::function<void(const std::string&)> log_;
    std::function<bool(uint16_t)> port_free_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::map<uint16_t, pid_t> forwards_;    // guarded by mu_
    std::set<uint16_t> skipped_, failed_;   // loop thread only: not retried or re-logged until unreported
    bool flood_logged_ = false;             // loop thread only: an over-long report was logged (once per connection)
    std::thread thread_;
};

} // namespace wsm::runtime
