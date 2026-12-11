#pragma once
// Automated, invisible macOS provisioning for WSM.
//
// Apple offers no unattended install for non-Apple hardware, so the provisioner drives macOS
// Recovery itself over QMP (keyboard + screendump) inside a runtime whose window is parked
// off-screen. The user only ever sees the setup wizard's progress.
//
// Install target selection is by device identity, never by path guessing: the system disk is
// erased by identifier with a fixed volume name, and `installer`/`startosinstall` only run
// after `diskutil info` confirms that name is a mounted, writable volume. (Guessing
// /Volumes/Untitled is what made the old script install "at base path /" and fail with
// "can't create the folder //Install.XXXX".)
#include <atomic>
#include "wsm/cancel_token.hpp"
#include "wsm/product.hpp"
#include "wsm/sleep_ledger.hpp"
#include "wsm/vm_paths.hpp"
#include <cstdint>
#include <functional>
#include <mutex>
#include <source_location>
#include <string>
#include <thread>
#include <vector>

namespace wsm::runtime {

enum class ProvState {
    Idle, Preparing, Downloading, CreatingRuntime, BootingRecovery, PreparingDisk,
    CopyingInstaller, Installing, FirstBoot, Finishing, Ready, Failed
};

struct ProvSnapshot {
    ProvState state = ProvState::Idle;
    double percent = 0;
    std::string title, detail, error;
};

// What /api/setup/begin asks for (P3 H1). accepted_via: "setup wizard",
// "quince --install --accept-license" or "quinced API"; license-acceptance.json records it.
struct SetupRequest {
    std::string instance;
    std::string macos = "tahoe";
    bool license_accepted = false;
    std::string accepted_via;
    bool allow_unsupported = false;   // a known macOS not supported yet (V2's T2 runs); never an unknown one
};

struct ProvPlan {
    bool reuse_installer = false;
    bool installer_online = false;           // the installer is reims-util's online one (a DMG): macOS downloads during the install
    bool kvm_ready = false;                  // probe_kvm: /dev/kvm usable (or emulated)
    std::string kvm_problem;                 // what to tell the user when !kvm_ready
    bool emulated = false;                   // arm64 host (or REIMS_ACCEL=tcg): macOS runs emulated, slower
    std::string installer_path, macos_name = "macOS Tahoe";
    uint64_t download_bytes = 0, disk_needed_bytes = 0, free_bytes = 0;
    std::string drive;                       // mount point of the storage's filesystem
    std::string drive_kind;                  // "nvme", "ssd", "hdd", "usb" or "" (unknown)
    std::string fast_drive, fast_drive_kind;  // mount point of a faster drive with room for setup, if the chosen one is slow
    uint64_t fast_drive_free = 0;
    int minutes = 45;
    bool socket_path_ok = true;              // reims-ctl's qmp.sock and WSMac's own sockets fit AF_UNIX
    std::string socket_problem;              // what to tell the user when !socket_path_ok
    std::string graphics;                    // K5: graphics_for(the chosen macOS, [runtime] graphics)
};

// Test-only access to the cancel token and SetupCancelled (wsmac_setup_payload_tests).
struct ProvisionerTestAccess;

class Provisioner {
    friend struct ProvisionerTestAccess;
public:
    explicit Provisioner(std::string wsm_root);
    ~Provisioner();

    ProvPlan plan() const;                        // discovery: reusable installers, space, sizes
    bool begin(bool license_accepted, std::string& err);   // the wizard: the selected instance, Tahoe
    // r.instance must be the selected one (select() first) and r.macos a supported profile.
    bool begin(const SetupRequest& r, std::string& err);
    ProvSnapshot snapshot() const;
    std::string to_json() const;
    bool busy() const { return running_.load(); }
    // Runs only the first-boot setup (WSM's user, SSH key, auto-login, sudo) against an installed
    // runtime, in the background: repairs a runtime WSM can't log in to, and tests the step on a
    // copy (vm/ssh_port of that copy). Progress and result come through snapshot().
    bool repair_first_boot(const std::string& vm, int ssh_port, std::string& err);
    // Stops a running setup (or repair) at its next wait or reims-ctl call; the VM is then
    // powered off and setup ends Failed. False with "Setup isn't running." when idle.
    bool cancel(std::string& err);
    // Switches the instance setup works on (TD-16). Refused (err = the one-VM text) while setup
    // runs or any instance runs.
    bool select(const VmPaths& vm, std::string& err);
    VmPaths current() const;
    // Setup's first step: reims-ctl create for the instance's macOS, from a found installer, else
    // reims-ctl's catalog (Tahoe only), else a failure that names the installer to add (K5).
    // Public for wsmac_setup_payload_tests; setup runs it from begin().
    bool step_create_runtime();

private:
    struct SetupCancelled {};
    // Runs a worker body; on cancel, powers the VM off and reports the cancel.
    void run_cancellable(const std::function<void()>& body);
    // Marks setup running and clears an old cancel, atomically with cancel(); false if already running.
    bool claim_run();
    std::string socket_problem() const;   // "" when every runtime socket path fits AF_UNIX
    void run();
    void set(ProvState s, double pct, const std::string& title, const std::string& detail = {});
    void fail(const std::string& why);
    bool step_boot_recovery(bool* setup_detected = nullptr);
    bool step_install();
    bool step_wait_first_boot();
    bool step_first_boot_setup();   // user, SSH, auto-login, sudo: from the disk's own Recovery
    bool step_finish();

    // first-boot setup helpers
    bool boot_into_recovery();      // OpenCore Cmd+R hotkey, then Terminal (Shift+Cmd+T)
    bool restart_vm();              // power off, wait for QEMU to be gone, start (retried)
    struct SetupLock {              // <instance config>/setup-running while setup drives the VM
        explicit SetupLock(const std::filesystem::path& path);
        ~SetupLock();
        std::string path_;
    };
    // The one guest SSH helper: guest_exec with the hardened options, on the setup VM's port.
    int guest_run(const std::string& remote, uint32_t timeout_ms, std::string* out = nullptr) const;
    bool ssh_ok(uint32_t timeout_ms, bool require_desktop = true) const;
    bool ssh_signin_status(uint32_t timeout_ms, std::string& summary) const;
    void adopt_account_password();   // L-320: keep the password a repaired import signs in with
    bool request_guest_restart() const;
    bool skip_setup_assistant_via_ssh() const;
    void apply_install_io_profile();
    std::string stage_stick_dir() const;   // cache/tmp folder behind the setup stick (P3 R1)
    bool make_stage_stick() const;          // copies the staging and disk-pick scripts into it
    bool stage_stick_attached() const;      // the VM starts with the stick and it has the scripts
    std::string script_to_tmp(const std::string& name, bool stick) const;
    bool start_vm(std::string& out, std::string& gpu_err) const;   // start with the GPU fallback (TD-52)
    int wait_s(int base_s) const;           // a long wait scaled by drive kind and emulation (TD-15)
    bool wait_for_first_sign_in();
    // L-114: the installer route recorded when the runtime was created (wsm-installer-online in the
    // VM folder), never re-derived from the installers folder: Try again keeps the attached disk's route.
    bool installer_online() const;
    bool click_blue_button(int* clicked_step = nullptr); // Apple's first-run "Get Started"/"Continue", if on screen

    // helpers
    int reims(const std::string& args, std::string* out = nullptr) const;
    bool vm_running() const;
    uint64_t runtime_free_bytes() const;
    bool out_of_space(uint64_t reserve_bytes);
    bool recover_paused_setup_vm();
    bool screen_dump(std::vector<uint8_t>& rgb, int& w, int& h) const;
    double screen_fraction_nonblack() const;
    bool open_recovery_terminal();
    // Terminal's window on the guest screen: the profile's colour, else a new uniform window
    // since `before` (L-311; a candidate the caller's ack probe must confirm).
    bool terminal_visible(const std::vector<uint8_t>& before = {}) const;
    void save_recovery_evidence(const std::string& why, const std::string& screen_name) const;
    bool guest_shell(const std::string& cmd, const std::string& failure_log = {}); // types into Recovery Terminal
    bool wait_for_marker(const std::string& marker_file, int timeout_s, const std::function<void(int)>& tick);
    uint64_t disk_bytes() const;
public:
    const std::string& vm_dir() const { return vm_dir_; }
    std::string qmp_sock() const;   // reims-ctl's QMP socket for that VM (qmp_socket_path)
    // The first-boot payload in dir (0700): authorized_keys, password, kcpassword, the offline
    // setup script, all 0600. Makes the guest key and the saved password when missing.
    bool make_payload(const std::string& dir, std::string& err);
    // Worker-thread wait that ends early, with SetupCancelled, when setup is cancelled. The time
    // slept goes to the sleep ledger under the caller's line (P5 W1).
    void pause_ms(uint32_t ms, std::source_location at = std::source_location::current()) const;
    void log(const std::string& line) const;
private:

    std::string root_, vm_dir_, reims_ctl_, qemu_img_, share_dir_;
    CancelToken cancel_;  // stops a running reims-ctl call (set by Task C2)
    mutable SleepLedger sleeps_;   // P5 W1: logged as one "[sleeps]" line when a setup or repair ends
    std::string vm_ = wsm::product::kVmName;   // the VM setup drives now (repair may use a test copy)
    VmPaths selected_;                         // the selected instance; guarded by sel_mu_
    mutable std::mutex sel_mu_;
    std::string macos_ = "tahoe";             // the macOS setup installs; guarded by sel_mu_
    std::string setup_macos() const;
    int ssh_port_ = wsm::product::kSshDefaultPort;
    int setup_crash_restarts_ = 0;
    bool payload_new_password_ = false;   // make_payload made the runtime password (L-320)
    // How many times longer setup's waits are: 4 where the runtime is emulated (arm64 PCs, TCG),
    // which boots and installs macOS several times slower than KVM; 1 otherwise.
    int slow_ = 1;
    std::string drive_kind_;   // drive_kind() of the macOS disk's drive; "" = unknown (1x)
    bool shell_refused_ = false;   // guest_shell's command was never acknowledged (worker thread only)
    mutable std::mutex mu_;
    mutable ProvSnapshot snap_;
    std::atomic<bool> running_{false};
    std::thread worker_;
};

const char* prov_state_name(ProvState s);

// L-114: the copy step's guest call of the staging script ($V = the target volume). The online
// installer passes WSM_INSTALL_ONLINE=1: nothing is staged, Recovery's own app downloads macOS.
std::string stage_installer_command(bool online);
// The install wait's percent (58..92) from the disk's growth since startosinstall began.
double install_wait_percent(uint64_t grown_bytes);
// The install wait's cap in seconds (before wait_s scaling): 4 h, plus for the online installer
// its in-guest download at a slow 1 MB/s, since a slow link alone can pass 4 h.
int install_wait_cap_s(bool online, uint64_t download_bytes);

} // namespace wsm::runtime
