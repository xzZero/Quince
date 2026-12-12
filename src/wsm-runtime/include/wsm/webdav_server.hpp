#pragma once
// WebDavServer — Linux folders shared with the macOS runtime.
//
// A small WebDAV (class 1+2) server on 127.0.0.1. Inside the runtime QEMU's user network reaches
// the host's loopback at 10.0.2.2, and macOS mounts the share with its own mount_webdav at
// ~/Windows: ~/Windows/<name> is each share (Quince-share by default). Every request must carry a
// random token as the first path segment; nothing else on the host can guess it. macOS's
// AppleDouble ("._*") and .DS_Store files are accepted and dropped, so they never litter Linux.
// The shares and their modes come from set_policy (TD-06). Every lookup is an openat2 below the
// share's root fd that refuses symlinks and "..", and every change an *at call on such a parent
// fd, so a symlink in a share never leads out of it or into a protected path.
#include "wsm/share_policy.hpp"

#include <sys/stat.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace wsm::runtime {

// COPY's source check on the opened fd (L-106): a regular file, the one `seen` (dev, ino) the path
// check saw, and not hard-linked unless links_ok. The name may be swapped (MOVE) between the two.
bool copy_source_ok(int fd, const struct stat& seen, bool links_ok);

class WebDavServer {
public:
    WebDavServer(uint16_t port, std::string token);
    ~WebDavServer();

    bool start(std::string& err);
    void stop();
    void set_enabled(bool on) { enabled_.store(on); }   // off: every request gets 403
    bool enabled() const { return enabled_.load(); }
    // [automount] allowHardLinks (L-106): off, a regular file with more than one link is never
    // served, copied or listed (it may be a protected file under another name). Applies at once.
    void set_allow_hard_links(bool on) { allow_hard_links_.store(on); }
    bool allow_hard_links() const { return allow_hard_links_.load(); }
    // Asked on every request, so a change in Settings applies at once. Without a policy nothing
    // is shared.
    void set_policy(std::function<std::vector<Share>()> provider);
    // Paths never served, for reads or writes, whatever the policy (share_protected_paths).
    // They are canonicalised once per request, so a later move or symlink counts; a fd whose
    // path (handle_final_path) equals or lies under one gets 403.
    void set_protected_paths(std::vector<std::filesystem::path> paths);
    std::vector<std::filesystem::path> protected_paths() const;
    // Tests only: called after a request's path checks and before its file I/O, to swap a
    // folder for a symlink deterministically (review item 1).
    void set_test_hook(std::function<void(const std::string& method)> hook) { test_hook_ = std::move(hook); }
    // The bound port (after start(); port 0 asks for an ephemeral one).
    uint16_t port() const { return port_; }
    // The shares served now (the policy's answer): what ~/Windows/<name> maps to.
    std::vector<Share> shares() const;
    // What macOS mounts.
    std::string guest_url() const { return "http://10.0.2.2:" + std::to_string(port_) + "/" + token_ + "/"; }

private:
    void accept_loop();
    void serve(int sock);

    uint16_t port_;
    std::string token_;
    int listen_ = -1, wake_ = -1;
    std::atomic<bool> running_{false}, enabled_{true}, allow_hard_links_{false};
    std::thread acceptor_;
    std::mutex clients_mu_;                  // the open client sockets; stop() shuts them down
    std::condition_variable clients_cv_;     // and waits until their threads are gone
    std::set<int> clients_;
    mutable std::mutex policy_mu_;
    std::function<std::vector<Share>()> policy_;
    std::vector<std::filesystem::path> protected_;
    std::function<void(const std::string&)> test_hook_;
};

} // namespace wsm::runtime
