#include "wsm/guest_link.hpp"

#include "wsm/guest_setup.hpp"
#include "wsm/interop_token.hpp"
#include "wsm/log_file.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/version.hpp"
#include "wsm/wsmac_config.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace wsm::runtime {
namespace {

namespace fs = std::filesystem;

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void runtime_log_line(const std::string& root, const std::string& line) {
    if (!root.empty()) append_log(fs::path(root) / "logs" / "runtime.log", line + "\n");
}

// P2 C2: WSMac's guest helpers, the /Volumes/<share> links and the interop token, sent on stdin to
// "sh -s" after each share change. Sharing off (or automount off) removes the share links.
// shortcut: runs on every mount, one ssh call; add a version check if reconnects get slow.
bool deploy_guest_setup(const std::string& root, const GuestSsh& g, const WsmacConfig& cfg, bool share_on, const GuestSpawn* spawn) {
    const fs::path assets = wsm::core::asset_dir();
    const auto files = load_guest_setup_files(assets.empty() ? fs::path() : assets / "guest" / "agent");
    const std::string token = load_or_create_interop_token(root);
    if (!files || token.empty() || g.ssh_exe.empty() || g.key.empty()) {
        runtime_log_line(root, "Guest setup skipped: helpers, interop token or ssh missing");
        return true;
    }
    std::vector<Share> shares;
    if (share_on) shares = effective_shares(load_shares(root));
    // Setup gets the stored password only with the switch off, or on again before the NOPASSWD file is back
    // (the marker): it may have to restore it. The default never sends it.
    const fs::path marker = sudo_password_marker(root);
    std::error_code ec;
    if (!cfg.user_passwordless_sudo && !fs::exists(marker, ec)) std::ofstream(marker).flush();   // before the file can go
    GuestSsh with_password = g;
    if (!cfg.user_passwordless_sudo || fs::exists(marker, ec)) with_password.sudo_password = guest_sudo_password(root);
    GuestSsh plain = g;
    plain.sudo_password.clear();
    try {
        const std::string input = guest_setup_stdin(
            *files, shares, cfg.interop_append_host_path, token, wsm::core::api_port(), wsm::kWsmVersion,
            effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, [] { return read_host_proxy(); }),
            cfg.interop_enabled && cfg.interop_git_credentials, cfg.user_passwordless_sudo);
        // The script's warnings, and on failure its last line (ssh's own error when the connection went).
        const auto run = [&](const GuestSsh& s) {
            std::string out;
            const int rc = run_guest_setup(s, input, 60000, spawn, &out);
            std::istringstream lines(out);
            std::string line, last;
            while (std::getline(lines, line)) {
                if (line.empty()) continue;
                if (line.find("warning:") != std::string::npos) runtime_log_line(root, line);
                last = line;
            }
            if (rc != 0 && !last.empty()) runtime_log_line(root, "Guest setup said: " + last.substr(0, 300));
            return rc;
        };
        int rc = run(with_password);
        // Switch on, no marker (the host root purged after an off run), the file gone: setup's own sudo is
        // refused, so it runs once more with the saved password to put the file back. No marker is set: a
        // file that is there (the probe's, or one changed by hand) never gets here, so commands stay plain.
        if (rc != 0 && with_password.sudo_password.empty() &&
            detail::guest_run(plain, "test ! -e /private/etc/sudoers.d/wsm && ! /usr/bin/sudo -n -k /usr/bin/true", 15000,
                              {}, nullptr, false, -1, spawn) == 0) {
            if (with_password.sudo_password = guest_sudo_password(root); !with_password.sudo_password.empty()) {
                runtime_log_line(root, "Guest setup: /etc/sudoers.d/wsm is gone and sudo asks for a password; trying again with the saved one");
                rc = run(with_password);
            }
        }
        runtime_log_line(root, "Guest setup (helpers, share links, interop token) exited with " + std::to_string(rc));
        // Switch on again: stop sending the password once plain sudo -n works (the file is back).
        if (rc == 0 && cfg.user_passwordless_sudo && fs::exists(marker, ec) &&
            detail::guest_run(plain, "/usr/bin/sudo -n -k /usr/bin/true", 15000, {}, nullptr, false, -1, spawn) == 0)
            fs::remove(marker, ec);
        return rc == 0;
    } catch (const std::invalid_argument& e) {
        runtime_log_line(root, std::string("Guest setup not sent: ") + e.what());
    }
    return true;   // not sent: sending it again cannot help
}

} // namespace

GuestLink::GuestLink(std::function<std::optional<GuestSsh>()> ssh, std::function<int(const GuestSsh&)> probe,
                     std::chrono::milliseconds period)
    : GuestLink(std::move(ssh), [probe = std::move(probe)](const GuestSsh& g, std::string*) { return probe(g); }, period) {}

GuestLink::GuestLink(std::function<std::optional<GuestSsh>()> ssh, std::function<int(const GuestSsh&, std::string*)> probe,
                     std::chrono::milliseconds period)
    : ssh_(std::move(ssh)), probe_(std::move(probe)), period_(period), last_activity_ms_(now_ms()) {}

GuestLink::~GuestLink() { stop(); }

uint64_t GuestLink::subscribe(std::function<void(bool connected)> cb) {
    std::lock_guard<std::mutex> lk(subs_mu_);
    const uint64_t token = next_token_++;
    subs_.emplace(token, std::move(cb));
    return token;
}

void GuestLink::unsubscribe(uint64_t token) {
    { std::lock_guard<std::mutex> lk(subs_mu_); subs_.erase(token); }
    // Wait out a callback that is running now (it may be this one); from the link thread itself
    // that callback is the caller, so there is nothing to wait for.
    if (std::this_thread::get_id() != link_id_.load()) {
        std::lock_guard<std::mutex> wait(running_mu_);
    }
}

void GuestLink::start() {
    std::lock_guard<std::mutex> lk(thread_mu_);
    if (thread_.joinable()) return;
    { std::lock_guard<std::mutex> w(wake_->mu); wake_->stopping = false; }
    thread_ = std::thread([this] { run(); });
}

void GuestLink::stop() {
    std::lock_guard<std::mutex> lk(thread_mu_);
    { std::lock_guard<std::mutex> w(wake_->mu); wake_->stopping = true; }
    wake_->cv.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) {
        thread_.join();
        link_id_ = std::thread::id();
    }
}

int64_t GuestLink::quiet_ms() const { return now_ms() - last_activity_ms_.load(); }

void GuestLink::note_activity() { last_activity_ms_ = now_ms(); }

void GuestLink::run() {
    link_id_ = std::this_thread::get_id();
    const auto wake = wake_;
    for (;;) {
        if (const auto g = ssh_()) {
            // The probe runs on its own thread so stop() never waits for a hung one.
            auto rc = std::make_shared<std::optional<int>>();
            auto err = std::make_shared<std::string>();
            std::thread([wake, rc, err, probe = probe_, g = *g] {
                std::string e;
                const int r = probe(g, &e);
                std::lock_guard<std::mutex> lk(wake->mu);
                *rc = r;
                *err = std::move(e);
                wake->cv.notify_all();
            }).detach();
            int result;
            std::string said;
            {
                std::unique_lock<std::mutex> lk(wake->mu);
                wake->cv.wait(lk, [&] { return wake->stopping || rc->has_value(); });
                if (wake->stopping) return;
                result = **rc;
                said = std::move(*err);
            }
            if ((result == 0) != connected_.load()) edge(result == 0, result, said);
        }
        std::unique_lock<std::mutex> lk(wake->mu);
        if (wake->cv.wait_for(lk, period_, [&] { return wake->stopping; })) return;
    }
}

void GuestLink::edge(bool up, int rc, const std::string& err) {
    connected_ = up;
    note_activity();
    std::string line = std::string(up ? "guest up" : "guest down") + " (probe exit " + std::to_string(rc) + ")";
    // L-115: why ssh failed (a changed host key), bounded; ssh stderr holds no secret, but redact anyway,
    // before the cut.
    detail::LineTail tail;
    tail.append(redact_log_line(err.substr(0, err.find_last_not_of(" \r\n") + 1)));   // npos + 1 == 0: all blank
    const std::string& said = tail.text;
    if (!up && !said.empty()) line += "; ssh said:\n" + said;
    runtime_log_line(wsm::core::resolve_wsm_root(), line);
    std::vector<uint64_t> tokens;
    {
        std::lock_guard<std::mutex> lk(subs_mu_);
        for (const auto& [token, cb] : subs_) tokens.push_back(token);
    }
    for (const uint64_t token : tokens) {
        std::lock_guard<std::mutex> running(running_mu_);
        std::function<void(bool)> cb;
        {
            std::lock_guard<std::mutex> lk(subs_mu_);
            const auto it = subs_.find(token);
            if (it == subs_.end()) continue;   // unsubscribed meanwhile
            cb = it->second;
        }
        cb(up);
    }
}

void detail::LineTail::append(std::string_view d) {
    if (skip_to_nl) {
        const auto nl = d.find('\n');
        if (nl == std::string_view::npos) return;
        d.remove_prefix(nl + 1);
        skip_to_nl = false;
    }
    text.append(d);
    if (text.size() <= 2048) return;
    text.erase(0, text.size() - 2048);
    const auto nl = text.find('\n');
    if (nl != std::string::npos) { text.erase(0, nl + 1); return; }
    text.clear();
    skip_to_nl = true;
}

int guest_probe(const GuestSsh& g, std::string* err) {
    if (!err) return guest_exec(g, "true", 10000);
    // stderr merged into the (empty) stdout of "true"; only the last 2 KiB (whole lines) are kept.
    detail::LineTail tail;
    const int rc = detail::guest_run(g, "true", 10000, [&tail](std::string_view d) { tail.append(d); }, nullptr, true);
    *err = std::move(tail.text);
    return rc;
}

std::string home_links_script(const std::vector<std::pair<std::string, std::string>>& links) {
    std::string s;
    for (const auto& [name, target] : links) {
        const std::string link = dq_home("$HOME/" + name);
        if (target.empty())
            s += "[ -L " + link + " ] && case \"$(readlink " + link + ")\" in \"$HOME/Linux/\"*|\"$HOME/Windows/\"*) rm -f " + link + ";; esac; ";
        else   // a real folder of that name stays
            s += "[ -e " + link + " ] && [ ! -L " + link + " ] || ln -sfn " + dq_home(target) + " " + link + "; ";
    }
    return s + "true";
}

std::vector<std::string> share_mount_commands(bool on, const std::string& url, const std::string& desk,
                                              const std::string& docs, const std::string& down) {
    std::vector<std::string> out;
    // macOS's own WebDAV client; -S: never show a dialog. Read-write because the server speaks
    // WebDAV class 2 (locks).
    if (on) {
        // Migration: earlier installs mounted the share at ~/Windows: unmount that (only a webdav mount), then remove the
        // mountpoint with rmdir, which fails on a folder that holds anything, so no file of the user is touched.
        // Only when nothing is mounted there any more, Finder's own .DS_Store (a regular file) is removed first,
        // so it cannot keep the empty folder alive; on a still-mounted share it would be the user's file.
        out.push_back("if mount | grep -q \" on $HOME/Windows (webdav\"; then umount ~/Windows; fi; "
                      "if ! mount | grep -q \" on $HOME/Windows \" && [ -d ~/Windows ] && [ ! -L ~/Windows ]; then "
                      "[ -f ~/Windows/.DS_Store ] && [ ! -L ~/Windows/.DS_Store ] && rm -f ~/Windows/.DS_Store; rmdir ~/Windows 2>/dev/null; fi; "
                      "mkdir -p ~/Linux; mount | grep -q \" on $HOME/Linux \" || /sbin/mount_webdav -S -v Quince '" + url +
                      "' ~/Linux");
        // Your Linux Desktop, Documents and Downloads next to the Mac ones: links in the home
        // folder and in Finder's sidebar, and Save dialogs start in Linux Documents once, so
        // a document saved from a Mac app is simply in Documents on Linux.
        // The /Volumes/<share> links belong to wsmac-guest-setup.sh (deploy_guest_setup, after
        // these). Home links come from the host's paths; the volume is never listed (WSMac L-116).
        out.push_back("if mount | grep -q \" on $HOME/Linux \"; then " +
                      home_links_script({{"Linux Desktop", desk}, {"Linux Documents", docs}, {"Linux Downloads", down}}) +
                      "; fi; true");
        out.push_back("if [ ! -e ~/Library/Caches/WSM/.finder-sidebar-linux ]; then "
                      "for f in \"$HOME/Linux\" \"$HOME/Linux Desktop\" \"$HOME/Linux Documents\" \"$HOME/Linux Downloads\"; do "
                      "{ [ -L \"$f\" ] || [ -e \"$f\" ]; } && /usr/bin/sfltool add-item com.apple.LSSharedFileList.FavoriteItems \"file://$f/\" >/dev/null 2>&1; done; "
                      "[ -L \"$HOME/Linux Documents\" ] && defaults write -g NSNavLastRootDirectory -string \"$HOME/Linux Documents\"; "
                      "mkdir -p ~/Library/Caches/WSM && touch ~/Library/Caches/WSM/.finder-sidebar-linux; fi; true");
    } else {
        out.push_back("for m in Linux Windows; do mount | grep -q \" on $HOME/$m (webdav\" && umount \"$HOME/$m\"; done; true");
    }
    return out;
}

bool mount_guest_share(const std::string& root, const GuestSsh& g, const std::string& url, bool on, const GuestSpawn* spawn) {
    if (url.empty() || url.find_first_of("'\"\\") != std::string::npos) return true;
    const auto cfg = load_wsmac_config(wsmac_config_path());
    // Alpha T2: [automount] enabled = false must keep ~/Linux unmounted too, not only the links.
    on = on && cfg.automount_enabled;
    std::vector<std::string> commands;
    if (on) {
        const auto shares = effective_shares(load_shares(root));
        const fs::path home = wsm::core::home_dir();
        const auto guest = [&](const char* folder) { return home.empty() ? std::string() : share_guest_path(shares, home / folder); };
        commands = share_mount_commands(true, url, guest("Desktop"), guest("Documents"), guest("Downloads"));
    } else {
        commands = share_mount_commands(false, url, {}, {}, {});
    }
    std::string script;
    for (const auto& c : commands) script += c + "\n";
    // The URL carries the share token: stdin only, never argv (ps shows argv to every user).
    const int rc = detail::guest_run(g, "/bin/sh -s", 90000, {}, &script, false, -1, spawn);   // guest_exec, through spawn
    runtime_log_line(root, std::string("Share ") + (on ? "mount" : "unmount") + " exited with " + std::to_string(rc));
    return deploy_guest_setup(root, g, cfg, on, spawn);
}

ShareMounter::ShareMounter(std::function<bool(bool on)> mount, std::function<bool()> skip,
                           std::vector<std::chrono::milliseconds> retry_delays)
    : mount_(std::move(mount)), skip_(std::move(skip)), retry_delays_(std::move(retry_delays)), thread_([this] { run(); }) {}

ShareMounter::~ShareMounter() { stop(); }

void ShareMounter::request(bool connected) {
    { std::lock_guard<std::mutex> lk(mu_); pending_ = connected; }
    cv_.notify_all();
}

void ShareMounter::stop() {
    { std::lock_guard<std::mutex> lk(mu_); stopping_ = true; }
    cv_.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
}

void ShareMounter::abandon() {
    { std::lock_guard<std::mutex> lk(mu_); stopping_ = true; }
    cv_.notify_all();
    if (thread_.joinable()) thread_.detach();
}

void ShareMounter::run() {
    std::unique_lock<std::mutex> lk(mu_);
    size_t retry = 0;   // index into retry_delays_ for the failed mount; a new request starts over
    for (;;) {
        cv_.wait(lk, [&] { return stopping_ || pending_.has_value(); });
        if (stopping_) return;
        lk.unlock();
        const bool busy = skip_ && skip_();
        lk.lock();
        if (busy) {   // skip() has no signal of its own: look again shortly
            cv_.wait_for(lk, std::chrono::milliseconds(50), [&] { return stopping_; });
            continue;
        }
        const bool on = *pending_;
        pending_.reset();
        lk.unlock();
        const bool ok = mount_(on);
        lk.lock();
        if (ok || !on || retry >= retry_delays_.size()) { retry = 0; continue; }
        if (cv_.wait_for(lk, retry_delays_[retry], [&] { return stopping_ || pending_.has_value(); })) {
            retry = 0;   // stopping, or a newer request: that one runs with a fresh schedule
            continue;
        }
        pending_ = true;
        ++retry;
    }
}

} // namespace wsm::runtime
