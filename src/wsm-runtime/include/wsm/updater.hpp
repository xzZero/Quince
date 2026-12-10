#pragma once
// Updates for WSM itself.
//
// Once a day (and when Settings asks) the newest release of github.com/xzZero/WSMac is read.
// Installing an update:
//   - WSM installed with winget: `winget upgrade --id xzZero.WSMac` (winget verifies the
//     installer against its manifest);
//   - otherwise the release's WSM-Setup-<version>.exe is downloaded, its size and (when GitHub
//     publishes one) SHA-256 digest are checked, and it runs silently as an upgrade of this
//     installation (/VERYSILENT /UPGRADE=1).
// Either way the installer replaces WSM's program files only; the macOS runtime, apps and
// settings stay. The runtime has to be stopped first (the installer refuses otherwise), and
// WSM Manager is opened again afterwards.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace wsm::runtime {

// -1, 0 or 1 like strcmp, for dotted versions such as "0.2.4" or "v0.10.1" (non-digits ignored).
int compare_versions(const std::string& a, const std::string& b);

// A release tag the updater accepts: v?<1-6 digits>.<1-6 digits>.<1-6 digits> (TD-21). The
// version ends up in a file name and a command line, so nothing else is let through.
bool valid_release_tag(std::string_view tag);

// The parts of GitHub's "latest release" JSON the updater uses.
struct ReleaseInfo {
    std::string version;            // without the "v"
    std::string installer_url;      // https://github.com/... WSMac-Setup-<version>.exe; empty when absent
    std::string installer_sha256;   // lowercase hex from the asset's "sha256:" digest; empty when absent
    uint64_t installer_size = 0;
};
// nullopt with error set for unreadable JSON or an invalid tag; never throws (TD-19, TD-38).
std::optional<ReleaseInfo> parse_release(std::string_view json, std::string& error);

// An installer is used only with a download URL under kReleaseDownloadPrefix and a published
// SHA-256 digest (review item 3).
bool update_can_install(const ReleaseInfo& release);
// %TEMP%\WSMac-Update-<random>, created with a protected DACL for this account only; empty with
// error set on failure.
std::filesystem::path make_private_update_dir(std::string& error);
// SHA-256 of the whole file behind an open handle (read from offset 0), lowercase hex.
bool sha256_handle(void* file, std::string& hex);
// Authenticode check of the file behind an open handle (WinVerifyTrust, no network): valid,
// and signed by `publisher` (certificate subject name). An empty publisher always fails.
// `signer`, when given, receives the signer's name even when it is not the publisher.
bool verify_installer_signature(void* file, const std::wstring& publisher, std::wstring* signer, std::string& error);

struct UpdateState {
    std::string current;
    std::string latest;          // newest release version, without a leading "v"
    std::string installer_url;   // its WSMac-Setup-*.exe
    uint64_t installer_size = 0;
    std::string installer_sha256;  // lowercase hex, empty when GitHub has none
    bool available = false;
    bool checking = false;
    bool installing = false;
    bool automatic = false;      // install by itself when an update is found and macOS is stopped
    bool winget = false;         // this installation is managed by winget
    std::string error;
    int64_t checked_at = 0;      // seconds since 1970, 0 = never
};

class Updater {
public:
    explicit Updater(std::string wsm_root);
    ~Updater();

    UpdateState state() const;
    std::string state_json() const;
    void check_async();                       // no-op while a check runs
    void set_automatic(bool on);
    // Starts the update in a process of its own (it outlives wsmd, which the installer closes).
    // The runtime must already be stopped.
    bool install(std::string& error);
    // Called periodically by wsmd: checks once a day; with automatic updates on, installs when
    // `runtime_stopped`.
    void tick(bool runtime_stopped);

private:
    void check_now();
    bool detect_winget() const;

    std::string root_;
    mutable std::mutex mu_;
    UpdateState st_;
    std::thread worker_;
    std::atomic<bool> busy_{false};
    // The verified installer, open without write or delete sharing until wsmacd exits, so the
    // file that was hashed and checked is the one that runs.
    void* installer_lock_ = nullptr;
};

} // namespace wsm::runtime
