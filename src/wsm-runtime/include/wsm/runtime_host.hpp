#pragma once
// RuntimeHost — the single owner of the macOS runtime's lifecycle.
//
// Every start and stop goes through reims-ctl, so there is exactly one definition of the
// runtime (vm.toml) and one QEMU command line. (The older VmManager built a second, different
// command line; two launch paths let a second runtime start on the same disk.)
//
// Fast app start. A full RAM snapshot (QMP savevm/loadvm) is not available: the GPU device,
// reims-graphics-pci, registers a migration blocker because its state lives in the host GPU.
// So WSM keeps the runtime warm instead:
//   - Running: an app is open.
//   - Paused (QMP "stop"): no app open; vCPUs stop, so no CPU is used. Resume is instant.
//   - Off: after a longer idle period, the runtime shuts down cleanly and its memory is freed.
//     The next app start boots macOS (cold start).
#include <atomic>
#include <cstdint>
#include "wsm/product.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/vm_paths.hpp"
#include <mutex>
#include <string>

namespace wsm::runtime {

enum class RtState { NotInstalled, Off, Starting, Running, Paused, Stopping };

// The QEMU log reims-ctl writes for a VM folder (L-220: not <vm>/qemu.log).
inline std::string qemu_log_path(const std::string& vm_dir) { return vm_dir + "/logs/qemu.log"; }

struct RtStatus {
    RtState state = RtState::Off;
    uint32_t pid = 0;
    uint64_t working_set_mb = 0;
    bool qmp_reachable = false;
    std::string instance;                // the selected instance (P3 I3)
};

class RuntimeHost {
public:
    explicit RuntimeHost(std::string wsm_root, std::string vm = wsm::product::kVmName);

    RtStatus status() const;
    // P7: reims lost the GPU device in the current run (its qemu.log since reims-ctl's last start
    // line; gpu_lost_after). Reads only what was appended since the last call.
    bool gpu_lost() const;
    uint32_t pid() const;           // the selected instance's running QEMU, 0 = none
    // Running afterwards (resumes a paused runtime or boots one). Returns ms taken.
    bool ensure_running(std::string& err, uint64_t* took_ms = nullptr);
    // Writes (on) or removes vm's maintenance marker under the same lock as a start (security
    // review DL2): a start in progress finishes first, and a later one sees the marker and refuses.
    void set_maintenance(const VmPaths& vm, bool on);
    // Auto-update: while why is set, every start (ensure_running) refuses with it. Set under the same lock as a
    // start, so a start in progress finishes first and a later one refuses. "" lifts it.
    void block_starts(const std::string& why);
    std::string start_block() const;
    bool pause(std::string& err);
    bool resume(std::string& err);
    bool shutdown(std::string& err);           // graceful, falls back to power-off after timeout
    // Runtime stopped: rewrites its disk image without the free space (and compressed), which
    // takes a 128 GB-sized image of ~25 GB of data down to roughly 10 GB. Minutes; keeps the
    // old file until the new one is complete and checked.
    bool compact(std::string& err, uint64_t* before_bytes = nullptr, uint64_t* after_bytes = nullptr);
    // Grows the stopped selected instance's disk.qcow2 to new_bytes (qemu-img check, resize,
    // check) and marks the guest step pending. Refused while macOS runs or is being set up.
    bool grow_disk(uint64_t new_bytes, std::string& err);
    // WSM's QEMU profile for this runtime ("1", "2-trial", "2", "2-ahci"; see apply_profile).
    std::string profile_state() const;
    // After a boot on a trial profile: keep it when macOS came up, else go back to SATA.
    void confirm_disk_profile(bool came_up);
    bool qmp(const std::string& json, std::string& resp, uint32_t timeout_ms = 3000) const;
    std::string vm_dir() const;
    // Switches to another instance (TD-16). Refused (err = the one-VM text) while any instance
    // runs or this one is being set up; the selected instance becomes the process's active one.
    bool select(const VmPaths& vm, std::string& err);
    VmPaths current() const;
    // Settings > Resources: CPU cores and memory for the runtime, from vm.toml.
    void resources(int& cpus, uint64_t& memory_mib) const;
    // Saves new values; they apply at the runtime's next start.
    bool set_resources(int cpus, uint64_t memory_mib, std::string& err);
    // reims-ctl's rule (K1 qmp_socket_path): the VM dir's qmp.sock while short enough, else under $XDG_RUNTIME_DIR.
    std::string qmp_socket() const { return current().qmp_sock().string(); }
    // Runs `reims-ctl --version` once (wsmacd startup, TD-07) and keeps the result; a mismatch is
    // only reported. reims_ctl_state(): "unchecked", "ok", "mismatch" or "missing".
    ReimsVersion check_reims_ctl();
    std::string reims_ctl_state() const;
    // `reims-ctl list --json` (contract): false when reims-ctl failed; out is its stdout.
    bool list_vms(std::string& out) const { return reims("list --json", &out) == 0; }
    // Any other reims-ctl command line (built by reims_args.hpp); its exit code, -1 when it did not run.
    int reims_command(const std::string& args, std::string* out = nullptr) const { return reims(args, out); }
    // Where a start reads the USB devices to take back refused saved choices (review I2); tests use a fake tree.
    std::string usb_sysfs = "/sys";

private:
    int reims(const std::string& args, std::string* out = nullptr) const;
    void apply_profile();          // once per runtime: WSMac's QEMU options (VNC frames, zero detection)
    // Moves the SSH forward to a free port when another program holds the configured one.
    void ensure_free_ssh_port();

    std::string vm_name() const;

    std::string root_, reims_ctl_, qemu_img_;
    VmPaths sel_;                  // guarded by sel_mu_; changed only by select()
    mutable std::mutex sel_mu_;
    mutable std::mutex mu_;
    std::string start_block_;      // guarded by mu_ (block_starts)
    mutable std::mutex gpu_mu_;            // guards the five below (gpu_lost)
    mutable std::string gpu_log_;          // the qemu.log read so far, and its file's identity
    mutable uint64_t gpu_log_dev_ = 0, gpu_log_ino_ = 0;
    mutable std::uintmax_t gpu_log_at_ = 0;
    mutable bool gpu_lost_ = false;
    std::atomic<int> reims_version_{-1};   // -1 unchecked, else a ReimsVersion
};

const char* rt_state_name(RtState s);

} // namespace wsm::runtime
