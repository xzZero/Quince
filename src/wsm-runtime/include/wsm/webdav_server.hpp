#pragma once
// WebDavServer — Windows folders and drives, shared with the macOS runtime.
//
// A small WebDAV (class 1+2) server on 127.0.0.1. Inside the runtime QEMU's user network reaches
// the host's loopback at 10.0.2.2, and macOS mounts the share with its own mount_webdav at
// ~/Windows: ~/Windows/<name> is each share (WSMac-share by default; C for C:\ if the user
// added it). Every request must carry a random token as the first path segment; nothing else
// on the PC can guess it. macOS's AppleDouble ("._*") and .DS_Store files are accepted and
// dropped, so they never litter Windows. The shares and their modes come from set_policy (TD-06).
#include "wsm/share_policy.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wsm::runtime {

class WebDavServer {
public:
    WebDavServer(uint16_t port, std::string token);
    ~WebDavServer();

    bool start(std::string& err);
    void stop();
    void set_enabled(bool on) { enabled_.store(on); }   // off: every request gets 403
    bool enabled() const { return enabled_.load(); }
    // Asked on every request, so a change in Settings or a drive plugged in later applies at
    // once. Without a policy nothing is shared.
    void set_policy(std::function<std::vector<Share>()> provider);
    // Paths never served, for reads or writes, whatever the policy (share_protected_paths).
    // They are resolved on every request (share_path_allowed), so later junctions count.
    void set_protected_paths(std::vector<std::filesystem::path> paths);
    std::vector<std::filesystem::path> protected_paths() const;
    // Tests only: called after a request's path checks and before its file I/O, to swap a
    // folder for a junction deterministically (review item 1).
    void set_test_hook(std::function<void(const std::string& method)> hook) { test_hook_ = std::move(hook); }
    // The bound port (after start(); port 0 asks for an ephemeral one).
    uint16_t port() const { return port_; }
    // The shares served now (the policy's answer): what ~/Windows/<name> maps to.
    std::vector<Share> shares() const;
    // What macOS mounts.
    std::string guest_url() const { return "http://10.0.2.2:" + std::to_string(port_) + "/" + token_ + "/"; }

private:
    void accept_loop();
    void serve(uintptr_t sock);

    uint16_t port_;
    std::string token_;
    uintptr_t listen_ = ~static_cast<uintptr_t>(0);
    std::atomic<bool> running_{false}, enabled_{true};
    std::atomic<int> clients_{0};
    std::thread acceptor_;
    mutable std::mutex policy_mu_;
    std::function<std::vector<Share>()> policy_;
    std::vector<std::filesystem::path> protected_;
    std::function<void(const std::string&)> test_hook_;
};

} // namespace wsm::runtime
