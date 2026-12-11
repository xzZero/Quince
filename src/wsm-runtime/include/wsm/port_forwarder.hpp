#pragma once
// Automatic localhost forwarding (P2 E2): one watcher ssh session reports the guest user's TCP
// listeners (port_watch_command), and each reported port gets its own
// "ssh -N -L 127.0.0.1:p:localhost:p". Ports are detected, not configured: after a VM restart the
// forwards come back once the guest listens again. Never touches the guest activity clock.
#include "wsm/guest_ssh.hpp"
#include "wsm/wsmac_config.hpp"

#include <windows.h>

#include <condition_variable>
#include <filesystem>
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

class PortForwarder {
public:
    // Starts argv (argv[0] is ssh.exe) and returns its process handle, or nullptr. When
    // stdout_read is non-null it receives the read end of the child's stdout.
    using Spawn = std::function<HANDLE(const std::vector<std::wstring>& argv, HANDLE* stdout_read)>;

    PortForwarder(std::function<std::optional<GuestSsh>()> ssh, Spawn spawn, std::function<bool()> guest_connected,
                  std::function<WsmacConfig()> config, std::function<void(const std::string&)> log,
                  std::function<bool(uint16_t)> host_port_free);
    ~PortForwarder();
    PortForwarder(const PortForwarder&) = delete;
    PortForwarder& operator=(const PortForwarder&) = delete;

    static constexpr size_t kMaxForwards = 64;   // M1: a guest cannot make wsmacd start unbounded ssh.exe children

    void start();
    void stop();   // kills every child and joins; safe to call twice

    std::vector<uint16_t> forwarded() const;
    bool active() const { return !forwarded().empty(); }

private:
    void loop();
    bool wait_stop(DWORD ms);   // true when stop() was called
    void watch(const GuestSsh& g, const WsmacConfig& cfg);
    void on_report(const GuestSsh& g, const std::vector<uint16_t>& reported, const WsmacConfig& cfg);
    void kill_forwards();

    std::function<std::optional<GuestSsh>()> ssh_;
    Spawn spawn_;
    std::function<bool()> guest_connected_;
    std::function<WsmacConfig()> config_;
    std::function<void(const std::string&)> log_;
    std::function<bool(uint16_t)> host_port_free_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::map<uint16_t, HANDLE> forwards_;   // guarded by mu_
    std::set<uint16_t> skipped_, failed_;   // loop thread only: not retried until unreported
    std::thread thread_;
};

// The wsmacd Spawn: the child joins wsmacd's job (child_processes.hpp), so Quit kills it, and it
// inherits only its own std handles (NUL, or a pipe for stdout_read).
HANDLE spawn_owned_ssh(const std::vector<std::wstring>& argv, HANDLE* stdout_read);
// The same, with stdout and stderr on NUL and stdin from a pipe: *stdin_write is its write end.
HANDLE spawn_owned_ssh_stdin(const std::vector<std::wstring>& argv, HANDLE* stdin_write);
// Both: stdin from a pipe (*stdin_write) and stdout to a pipe (*stdout_read); stderr on NUL.
HANDLE spawn_owned_ssh_io(const std::vector<std::wstring>& argv, HANDLE* stdout_read, HANDLE* stdin_write);
// The same, also in job (assigned while suspended, so nothing it starts escapes the job), and
// started in work_dir (empty: wsmacd's own working folder).
HANDLE spawn_owned_io_in_job(const std::vector<std::wstring>& argv, HANDLE* stdout_read, HANDLE* stdin_write, HANDLE job,
                             const std::filesystem::path& work_dir = {});

} // namespace wsm::runtime
