#pragma once
// The headless guest link (I8): a probe loop that turns "the guest's sshd answers" into up/down
// edges for any number of subscribers (quinced's share mounter now, P3's window streamer later),
// and the connect-edge work it drives: the ~/Linux WebDAV mount, the "Linux *" home links and
// the guest helpers (wsmac-guest-setup.sh with the interop token).
#include "wsm/guest_ssh.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace wsm::runtime {

// A double-quoted zsh word for a guest path: a leading $HOME stays live, everything else is
// literal ("$HOMEx.txt" inside a file name keeps its name).
inline std::string dq_home(const std::string& p) {
    std::string o = "\"";
    size_t i = 0;
    if (p.compare(0, 5, "$HOME") == 0 && (p.size() == 5 || p[5] == '/')) { o += "$HOME"; i = 5; }
    for (; i < p.size(); ++i) {
        const char c = p[i];
        if (c == '"' || c == '\\' || c == '$' || c == '`') o += '\\';
        o += c;
    }
    return o + "\"";
}

// Probes the guest every period while started. Replaces WindowStreamer's watch edges until P3.
class GuestLink {
public:
    // ssh: the current guest connection, nullopt when there is none to probe (no key, no ssh).
    // probe: 0 = up (real: guest_probe); the two-argument form also gives ssh's stderr, which a down
    // edge logs (L-115).
    GuestLink(std::function<std::optional<GuestSsh>()> ssh, std::function<int(const GuestSsh&)> probe,
              std::chrono::milliseconds period = std::chrono::seconds(5));
    GuestLink(std::function<std::optional<GuestSsh>()> ssh, std::function<int(const GuestSsh&, std::string* err)> probe,
              std::chrono::milliseconds period = std::chrono::seconds(5));
    ~GuestLink();
    GuestLink(const GuestLink&) = delete;
    GuestLink& operator=(const GuestLink&) = delete;

    // cb runs on the link thread, in subscription order, once per change. Any number, any time.
    uint64_t subscribe(std::function<void(bool connected)> cb);
    // Returns only after that callback has finished, if it was running (unless called from it).
    void unsubscribe(uint64_t token);
    void start();
    // Returns within period + 1 s. A probe still running is left to end on its own timeout
    // (guest_probe: 10 s, then guest_exec kills its ssh); its result is dropped.
    void stop();
    bool connected() const { return connected_; }
    int64_t quiet_ms() const;   // ms since the last edge or note_activity()
    void note_activity();       // a guest command ran (A5a's guest_command)

private:
    void run();
    void edge(bool up, int rc, const std::string& err);

    std::function<std::optional<GuestSsh>()> ssh_;
    std::function<int(const GuestSsh&, std::string*)> probe_;
    std::chrono::milliseconds period_;
    std::atomic<bool> connected_{false};
    std::atomic<int64_t> last_activity_ms_;

    // Shared with the probe threads, which may outlive this object (stop() does not wait for them).
    struct Wake {
        std::mutex mu;
        std::condition_variable cv;
        bool stopping = false;
    };
    std::shared_ptr<Wake> wake_ = std::make_shared<Wake>();
    std::mutex thread_mu_;   // start/stop
    std::thread thread_;
    std::atomic<std::thread::id> link_id_{};

    std::mutex subs_mu_;   // guards subs_ and next_token_
    std::map<uint64_t, std::function<void(bool)>> subs_;   // token order = subscription order
    uint64_t next_token_ = 1;
    std::mutex running_mu_;   // held while one callback runs
};

namespace detail {
// The last 2 KiB of a stream from a line start: a cut line could hold part of a token too short
// to redact, so it is dropped, also when it goes on in later chunks.
struct LineTail {
    std::string text;
    bool skip_to_nl = false;   // emptied mid-line: the rest of that line is dropped when it arrives
    void append(std::string_view d);
};
} // namespace detail

// guest_exec(g, "true", 10000); 0 = up. Never notes activity. err, if set, gets the last 2 KiB of
// ssh's stderr (L-115: a changed host key shows there).
int guest_probe(const GuestSsh& g, std::string* err = nullptr);

// zsh commands for the home links once ~/Linux is mounted (WSMac L-116): made from the paths the host
// knows, without listing the network volume (macOS' privacy rules refuse that to SSH, and an
// unmatched zsh glob aborted the whole line). Each step stands alone. links: {name, target under
// $HOME/Linux}, an empty target when no share covers that host folder; such a link is removed
// only when it points into ~/Linux (or the old ~/Windows). The /Volumes/<share> links are wsmac-guest-setup.sh's alone.
std::string home_links_script(const std::vector<std::pair<std::string, std::string>>& links);

// The guest commands of a mount, in order: on mounts the share at ~/Linux (I11) and adds the
// "Linux *" home links; off unmounts. desk, docs and down are guest paths ("" = no link). The
// /Volumes/<share> links are wsmac-guest-setup.sh's, run after these.
std::vector<std::string> share_mount_commands(bool on, const std::string& url, const std::string& desk,
                                              const std::string& docs, const std::string& down);

// The connect-edge work: one "/bin/sh -s" guest command whose stdin holds every
// share_mount_commands line (the share URL with its token is never in argv), then the guest setup
// (helpers, /Volumes/<share> links, interop token) from asset_dir()/guest/agent. on is ANDed with
// [automount] enabled. A URL with a quote or backslash is refused.
// spawn: a tracked spawner for both ssh calls (WindowStreamer, P3 W2), else detail::spawn_ssh.
// Returns false only when the guest setup was sent and failed or timed out (ShareMounter tries again).
bool mount_guest_share(const std::string& root, const GuestSsh& g, const std::string& url, bool on, const GuestSpawn* spawn = nullptr);

// One worker with a latest-state queue: flapping edges never mount concurrently, and only the
// newest state runs once the worker is free. A mount (on) that returns false runs again after each
// of retry_delays in turn, unless a newer request comes first: a first boot of the Sonoma golden
// blocks every sudo for ~12 min, so the guest setup times out until then. The default adds up to
// 15.5 min.
class ShareMounter {
public:
    ShareMounter(std::function<bool(bool on)> mount, std::function<bool()> skip /* provisioner.busy() */,
                 std::vector<std::chrono::milliseconds> retry_delays = {std::chrono::seconds(30), std::chrono::seconds(60),
                                                                        std::chrono::seconds(120), std::chrono::seconds(240),
                                                                        std::chrono::seconds(240), std::chrono::seconds(240)});
    ~ShareMounter();
    ShareMounter(const ShareMounter&) = delete;
    ShareMounter& operator=(const ShareMounter&) = delete;
    void request(bool connected);   // coalesces; while skip() is true the request waits
    void stop();
    // quinced's shutdown: stop without waiting for a mount in flight (its ssh is killed by
    // stop_child_processes). The worker keeps using this object, so only when the process ends next.
    void abandon();

private:
    void run();
    std::function<bool(bool)> mount_;
    std::function<bool()> skip_;
    std::vector<std::chrono::milliseconds> retry_delays_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::optional<bool> pending_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace wsm::runtime
