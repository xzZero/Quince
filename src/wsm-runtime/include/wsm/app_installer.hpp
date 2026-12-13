#pragma once
// AppInstaller — "drop a Mac app on Quince and it's installed" (headless half; P1 A6).
//
// Takes a .dmg, .pkg/.mpkg, .zip, .tar(.gz/.bz2/.xz)/.tgz, .xip or .app on Linux and:
//   1. wakes the macOS runtime (boot, or resume when paused) and waits for the guest link,
//   2. copies the checked file into it over the hardened ssh (stdin from the checked fd),
//   3. installs it *inside* macOS (wsm-install.sh: hdiutil/ditto/tar/xip/installer), which keeps
//      code signatures, symlinks and extended attributes intact,
//   4. fetches each installed app's icon as a PNG and records the app in the library,
//   5. calls on_installed (P3 makes the launchers and opens the app; P1 never launches).
// One job runs at a time; status() reports its stage for the UI.
// The install source is untrusted input: check_install_source vets it first.
#include "wsm/app_registry.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/share_policy.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace wsm::runtime {

// L-112: the one bound for getting a file into the guest: packing a .app with tar and the copy
// itself (an Xcode .xip is over 10 GB).
inline constexpr std::chrono::milliseconds kInstallCopyTimeout = std::chrono::hours(2);

enum class InstallKind { Dmg, Pkg, Archive, App };   // Archive: .zip .tar .tar.gz .tgz .tar.bz2 .tar.xz .xip
// The one extension list (round 6, I6): lower-cased match on the name only, no file check.
// check_install_source uses it; P3's quince-launch --install and the Open With handler call it too.
std::optional<InstallKind> install_kind_of(const std::filesystem::path& p);

// L-104: every entry under the held folder fd as relative path -> "dev:ino", walked by openat/fstatat
// (no path, symlinks never followed). False if a regular file has nlink > 1, or on any error.
bool snapshot_tree(int dirfd, std::map<std::string, std::string>& out, const std::string& prefix = "");

struct InstallSource {
    std::filesystem::path canonical;   // realpath of the request path
    InstallKind kind;
    std::string display_name;          // last component, UTF-8, for status text only
    std::string remote_name;           // [A-Za-z0-9._-]+ (WSMac safe_remote_name; compound extensions such as .tar.gz kept), ".tar" added for App
    uint64_t dev = 0, ino = 0;         // the file the checks saw; the copy refuses any other
};

// Absolute, no NUL, canonical; a known kind (a regular file, or a directory for .app); not
// protected; inside an effective share unless chosen_by_user. Else a user-facing error.
std::variant<InstallSource, std::string> check_install_source(
    const std::string& path, bool chosen_by_user, const std::vector<Share>& shares,
    const std::vector<std::filesystem::path>& protected_paths);

struct InstallStatus {
    uint64_t job = 0;
    bool running = false;
    bool done = false;
    bool ok = false;
    bool opens = true;               // the app is opened afterwards (false: added quietly)
    bool accept_xcode_license = true; // P4 X1: wsm-install.sh gets WSM_XCODE_LICENSE=accept
    bool ios_platform = false;        // and WSM_XCODE_IOS=1
    int percent = 0;
    std::string stage;               // user-facing, e.g. "Installing CotEditor"
    std::string error;               // user-facing on failure
    std::string file;                // what is being installed
    std::vector<std::string> app_ids, app_names;
};

// The guest app sync (beta.1's app-scan thread, headless): apps that appear in macOS without
// Quince installing them (App Store downloads, an installer run inside macOS) join the library.
// A fixed guest command: lists "APP|<bundle id>|<path>" for /Applications/*.app and /Applications/*/*.app.
extern const char* const kAppScanCommand;
struct AppSyncPlan {
    std::vector<std::pair<std::string, std::string>> add;   // {id, guest path}, in order: start_builtin each until one starts
    std::set<std::string> hidden;                            // hidden-apps.txt to keep
    bool hidden_changed = false;                             // rewrite hidden-apps.txt
};
// From the scan output and hidden-apps.txt: the built-in apps (Safari, App Store first; Finder,
// System Settings, Console, Disk Utility last) around the scanned ones, without hidden ids, ids
// that are not valid_bundle_id and paths that are not is_guest_app_path. Hidden ids of apps no
// longer in macOS are dropped (a later download shows up again); Apple's stay hidden.
AppSyncPlan plan_app_sync(const std::string& scan_out, const std::set<std::string>& hidden);
// One round's start: the first of plan.add that is neither in the library nor in hidden_file now
// and that start (AppInstaller::start_builtin) accepts. L-105: the check and the start run under
// registry_mu, the lock /api/apps/remove holds while it takes an app off and hides it, so an app
// removed after the scan is never started again. True when one started.
bool app_sync_start_next(const AppSyncPlan& plan, AppRegistry& registry, std::mutex& registry_mu,
                         const std::filesystem::path& hidden_file, const std::function<uint64_t(const std::string&)>& start);

class AppInstaller {
public:
    AppInstaller(std::string root, RuntimeHost& runtime, GuestLink& link, std::function<std::optional<GuestSsh>()> ssh,
                 AppRegistry& registry, std::mutex& registry_mu);
    ~AppInstaller();

    // Starts installing a checked source. Returns the job id, or 0 when another install is running.
    // A user job (start, start_builtin with user) first waits up to user_wait for a background add.
    // accept_xcode_license: an Xcode in it gets its licence accepted and first-launch components
    // (WSM's drop-in behaviour, kept by the owner, Q-P4-2); ios_platform: also the iOS platform.
    uint64_t start(const InstallSource& src, bool open_after = true, bool accept_xcode_license = true, bool ios_platform = false);
    // Adds an app that ships with macOS (e.g. "/Applications/Safari.app") to the library:
    // nothing is copied, only its icon and library entry are made.
    // user: an explicit user action (it unhides the app); false for the background app sync.
    uint64_t start_builtin(const std::string& guest_app_path, bool open_after = true, bool user = false);
    InstallStatus status() const;
    bool busy() const { return busy_.load(); }
    std::string status_json() const;

    // Set before start(); runs on the install thread after a successful install. P3 makes the
    // launchers and, when open_after, opens the first app.
    std::function<void(const std::vector<std::string>& ids, bool open_after)> on_installed;
    // P8-021: how long a user install waits for the app sync's background add to end before 409.
    // Below the 30 s HTTP timeout of `quince --xcode-install`, so it still gets the 409 text.
    std::chrono::milliseconds user_wait = std::chrono::seconds(25);

private:
    uint64_t begin(const std::string& file, bool open_after, bool xcode_license, bool ios_platform, bool user);
    void run(InstallSource src, std::string builtin, bool open_after, bool xcode_license, bool ios_platform, bool user);
    void set(int percent, const std::string& stage);
    void fail(const std::string& error);

    std::string root_;
    RuntimeHost& runtime_;
    GuestLink& link_;
    std::function<std::optional<GuestSsh>()> ssh_;
    AppRegistry& registry_;
    std::mutex& registry_mu_;

    mutable std::mutex mu_;
    InstallStatus st_;
    std::atomic<bool> busy_{false};   // set and cleared under mu_, so idle_ never misses a wake-up
    bool user_job_ = false;           // the running job is a user's (mu_)
    std::condition_variable idle_;    // busy_ cleared
    std::atomic<uint64_t> next_job_{1};
    std::thread worker_;
};

} // namespace wsm::runtime
