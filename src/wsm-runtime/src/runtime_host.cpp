#include "wsm/child_processes.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/gpu_choice.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/qemu_extra_args.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/log_file.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/vm_health.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/resource_change.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/paths.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/usb_passthrough.hpp"

#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace wsm::runtime {

namespace {
// A low-priority child (qemu-img) and its exit code; -1 when it didn't start. A child still
// running at the timeout is killed and gives 1.
int run_hidden(const std::vector<std::string>& argv, std::chrono::milliseconds timeout) {
    SpawnOptions o;
    o.unset_env = kHeadlessUnsetEnv;
    const pid_t pid = spawn_owned(argv, o);
    if (pid < 0) return -1;
    setpriority(PRIO_PROCESS, static_cast<id_t>(pid), 10);   // BELOW_NORMAL_PRIORITY_CLASS; unreaped, so not recycled
    if (const auto code = wait_owned(pid, timeout)) return *code;
    kill_owned(pid);
    return 1;
}

std::string runtime_log(const std::string& root) { return (fs::path(root) / "logs" / "runtime.log").string(); }
} // namespace

const char* rt_state_name(RtState s) {
    switch (s) {
        case RtState::NotInstalled: return "not_installed";
        case RtState::Off: return "stopped";
        case RtState::Starting: return "starting";
        case RtState::Running: return "ready";
        case RtState::Paused: return "paused";
        case RtState::Stopping: return "stopping";
    }
    return "unknown";
}

RuntimeHost::RuntimeHost(std::string root, std::string vm) : root_(std::move(root)) {
    sel_ = vm_paths(root_, vm).value_or(VmPaths{root_, wsm::product::kVmName});
    reims_ctl_ = wsm::core::tool_path("reims-ctl", root_).string();   // the AppImage's bundled copy first
    qemu_img_ = wsm::core::tool_path("qemu-img", root_).string();
    set_active_instance(sel_.name);
}

VmPaths RuntimeHost::current() const { std::lock_guard<std::mutex> l(sel_mu_); return sel_; }
std::string RuntimeHost::vm_name() const { return current().name; }
std::string RuntimeHost::vm_dir() const { return current().vm_dir().string(); }

bool RuntimeHost::select(const VmPaths& vm, std::string& err) {
    std::lock_guard<std::mutex> l(mu_);   // no start, stop or resource change meanwhile
    if (vm.name == vm_name() && vm.root == fs::path(root_)) { set_active_instance(vm.name); return true; }
    if (const auto running = running_instance(root_)) { err = one_vm_message(*running); return false; }
    const auto st = status().state;
    if (st != RtState::Off && st != RtState::NotInstalled) { err = one_vm_message(vm_name()); return false; }
    if (fs::exists(current().setup_running())) { err = "macOS is still being set up."; return false; }
    { std::lock_guard<std::mutex> s(sel_mu_); sel_ = vm; }
    set_active_instance(vm.name);
    return true;
}

ReimsVersion RuntimeHost::check_reims_ctl() {
    std::string out;
    const int rc = fs::exists(reims_ctl_) ? reims("--version", &out) : -1;
    const ReimsVersion v = rc == 0 ? check_reims_version(out) : ReimsVersion::Missing;
    reims_version_ = static_cast<int>(v);
    return v;
}

std::string RuntimeHost::reims_ctl_state() const {
    switch (reims_version_.load()) {
        case static_cast<int>(ReimsVersion::Match): return "ok";
        case static_cast<int>(ReimsVersion::Mismatch): return "mismatch";
        case static_cast<int>(ReimsVersion::Missing): return "missing";
    }
    return "unchecked";
}

int RuntimeHost::reims(const std::string& args, std::string* out) const {
    const ReimsRun run = run_reims(reims_ctl_, root_, args, reims_timeout(args));
    const std::string result = !run.started ? "not started" : run.timed_out ? "timed out" : std::to_string(run.exit_code);
    const std::string left = run.group_left ? " (reims-ctl's processes still running after 10 min)" : "";
    append_log(runtime_log(root_), "reims-ctl " + args + " -> " + result + left + "\n" + run.output + "\n");   // rotated (TD-42)
    if (out) *out = run.output;
    return run.started && !run.timed_out ? run.exit_code : -1;
}

uint32_t RuntimeHost::pid() const {
    std::ifstream f((fs::path(vm_dir()) / "qemu.pid").string());
    uint32_t p = 0;
    if (!(f >> p) || !p) return 0;
    return process_runs_executable(p, runtime_qemu_executable(root_)) ? p : 0;
}

bool RuntimeHost::qmp(const std::string& json, std::string& resp, uint32_t timeout_ms) const {
    return wsm::core::QmpUnixClient(qmp_socket()).execute(json, resp, timeout_ms);
}

bool RuntimeHost::gpu_lost() const {
    std::lock_guard<std::mutex> l(gpu_mu_);
    const std::string log = qemu_log_path(vm_dir());
    struct stat st{};
    const bool ok = ::stat(log.c_str(), &st) == 0;
    const auto size = ok ? static_cast<std::uintmax_t>(st.st_size) : 0;
    // Another instance's log, a log cut, or a new file (reims-ctl rotates qemu.log at each start, and
    // the new one may already be longer than what was read): read it from the start.
    if (!ok || log != gpu_log_ || static_cast<uint64_t>(st.st_dev) != gpu_log_dev_ || static_cast<uint64_t>(st.st_ino) != gpu_log_ino_ ||
        size < gpu_log_at_) {
        gpu_log_ = log; gpu_log_at_ = 0; gpu_lost_ = false;
        gpu_log_dev_ = ok ? static_cast<uint64_t>(st.st_dev) : 0; gpu_log_ino_ = ok ? static_cast<uint64_t>(st.st_ino) : 0;
    }
    if (!ok || size == gpu_log_at_) return gpu_lost_;
    std::ifstream f(log, std::ios::binary);
    f.seekg(static_cast<std::streamoff>(gpu_log_at_));
    std::string text(size - gpu_log_at_, '\0');
    f.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(f.gcount()));
    text.resize(text.rfind('\n') + 1);   // whole lines only: a line still being written is read next time
    gpu_lost_ = gpu_lost_after(text, gpu_lost_);
    gpu_log_at_ += text.size();
    return gpu_lost_;
}

RtStatus RuntimeHost::status() const {
    RtStatus s;
    s.instance = vm_name();
    if (!fs::exists((fs::path(vm_dir()) / "vm.toml").string())) { s.state = RtState::NotInstalled; return s; }
    s.pid = pid();
    if (!s.pid) { s.state = RtState::Off; return s; }
    std::string r;
    s.qmp_reachable = qmp("{\"execute\":\"query-status\"}", r, 1500);
    if (!s.qmp_reachable) s.state = RtState::Starting;
    else if (r.find("\"running\": true") != std::string::npos || r.find("\"running\":true") != std::string::npos) s.state = RtState::Running;
    else if (r.find("\"paused\"") != std::string::npos) s.state = RtState::Paused;
    else if (r.find("shutdown") != std::string::npos) s.state = RtState::Stopping;
    else s.state = RtState::Starting;
    // The resident set (statm's second field, in pages), Linux's working set.
    uint64_t pages = 0, resident = 0;
    if (std::ifstream("/proc/" + std::to_string(s.pid) + "/statm") >> pages >> resident)
        s.working_set_mb = resident * static_cast<uint64_t>(sysconf(_SC_PAGESIZE)) >> 20;
    return s;
}

bool RuntimeHost::pause(std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    std::string r;
    if (!qmp("{\"execute\":\"stop\"}", r)) { err = "The runtime isn't running."; return false; }
    return true;
}

bool RuntimeHost::resume(std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    std::string r;
    if (!qmp("{\"execute\":\"cont\"}", r)) { err = "The runtime isn't running."; return false; }
    return true;
}

bool RuntimeHost::ensure_running(std::string& err, uint64_t* took_ms) {
    auto t0 = std::chrono::steady_clock::now();
    auto done = [&] {
        if (took_ms) *took_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        return true;
    };
    auto st = status();
    // Auto-update: a swap and restart are on their way. It holds only a new start (N4): a running macOS is not stopped by it.
    if (st.state != RtState::Running && st.state != RtState::Starting) {
        if (err = start_block(); !err.empty()) return false;
    }
    if (err = instance_dir_conflict(current()); !err.empty()) return false;   // L-810: reims-ctl would start another folder
    if (st.state == RtState::NotInstalled) { err = "The macOS runtime isn't installed."; return false; }
    // Setup drives the runtime itself (stops, boots Recovery, restarts): never start it alongside
    // (two QEMUs on one disk) or change its options meanwhile.
    if (std::filesystem::exists(current().setup_running())) { err = "macOS is still being set up."; return false; }
    // Security review L3: a snapshot, restore or clone job is reading or writing the disk.
    const auto in_maintenance = [&] {
        if (!fs::exists(current().maintenance_running())) return false;
        err = "WSMac is changing this instance. Try again when it is done.";
        return true;
    };
    if (in_maintenance()) return false;
    if (st.state == RtState::Running || st.state == RtState::Starting) return done();
    // C1: held from this check to the spawn below, so a move that begins meanwhile waits for it
    // (and then sees its QEMU), and a start never begins on half-moved files.
    const MoveLock move_lock(root_, false);
    if (!move_lock.ok()) { err = "Quince couldn't check for a storage move."; return false; }
    if (err = move_block_reason(root_); !err.empty()) return false;
    if (st.state == RtState::Paused) {
        if (!resume(err)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (status().state != RtState::Paused) return done();
        std::ifstream log_file(qemu_log_path(vm_dir()), std::ios::binary | std::ios::ate);
        std::string tail;
        if (log_file) {
            const auto end = log_file.tellg();
            log_file.seekg(end > std::streamoff(8192) ? end - std::streamoff(8192) : std::streampos(0));
            tail.assign(std::istreambuf_iterator<char>(log_file), {});
        }
        if (tail.find("KVM internal error") == std::string::npos && tail.find("emulation failure") == std::string::npos) {
            err = "The macOS runtime remains paused. Save a diagnostic report in Settings.";
            return false;
        }
        std::lock_guard<std::mutex> l(mu_);
        if (!start_block_.empty()) { err = start_block_; return false; }
        if (reims("stop " + vm_name() + " --force") != 0 || reims("start " + vm_name()) != 0) {
            err = "The stopped macOS runtime couldn't be restarted."; return false;
        }
        return done();
    }
    std::lock_guard<std::mutex> l(mu_);
    // DL2: again under mu_, which set_maintenance holds as well, so a job's mark and this start
    // never interleave: the mark comes first and this refuses, or the start ends first and the
    // job sees its QEMU.
    if (in_maintenance()) return false;
    if (!start_block_.empty()) { err = start_block_; return false; }   // auto-update, checked again under the start lock
    // A PID may now belong to another program. Preserve its file for diagnostics, and
    // never let a stale PID prevent startup or cause an unrelated process to be stopped.
    if (!pid() && fs::exists((fs::path(vm_dir()) / "qemu.pid").string())) {
        std::string reply;
        if (qmp("{\"execute\":\"query-status\"}", reply, 500)) {
            err = "The runtime process identity couldn't be verified. Save a diagnostic report."; return false;
        }
        std::error_code ec;
        fs::rename((fs::path(vm_dir()) / "qemu.pid").string(), (fs::path(vm_dir()) / "qemu.pid.stale-").string() + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()), ec);
        if (ec) { err = "WSMac couldn't preserve the stale runtime process record."; return false; }
    }
    // L-05: changed memory must fit in the host's available RAM (MemAvailable), or QEMU fails with a bare error.
    const uint64_t want_mib = read_vm_toml((fs::path(vm_dir()) / "vm.toml").string()).value_or(VmToml{}).memory_mib;
    uint64_t last_mib = 0;
    std::ifstream((fs::path(vm_dir()) / "wsm-last-memory").string()) >> last_mib;
    if (last_mib && want_mib && last_mib != want_mib) {
        if (const auto e = memory_start_error(want_mib, wsm::core::host_avail_ram_bytes() >> 20); !e.empty()) { err = e; return false; }
    }
    // Review I2: reims-ctl gives every saved [[usb]] choice to macOS at start, with no class rule.
    // Review N3: fail closed when the saved choices can't be judged.
    {
        std::string usb, toml;
        const bool listed = reims("usb " + vm_name(), &usb) == 0 && reims_usb_listing_known(usb);
        std::getline(std::ifstream((fs::path(vm_dir()) / "vm.toml").string()), toml, '\0');
        if (!listed && toml.find("[[usb]]") != std::string::npos) {
            err = "Quince couldn't check the saved USB devices (reims-ctl's list couldn't be read). Try again.";
            return false;
        }
        if (listed && usb.find(". [x] ") != std::string::npos) {
            const UsbHostState host = read_usb_host_sysfs(usb_sysfs);
            if (!host.known) { err = "Quince couldn't read this computer's USB devices to check the saved ones. Try again."; return false; }
            err = usb_drop_refused_choices(vm_name(), usb, host, [this](const std::string& a) { return reims(a); },
                                           [this](const std::string& line) { append_log(runtime_log(root_), line + "\n"); });
            if (!err.empty()) return false;
        }
    }
    apply_profile();
    ensure_free_ssh_port();
    // A GPU QEMU refuses (the GTX 1050 Ti before the Pascal fix, TD-52) falls back to the next one.
    std::string out, gpu_err;
    const bool started = start_with_gpu_fallback(current(), [this](const std::string& a, std::string* o) { return reims(a, o); },
        [this](const std::string& line) { append_log(runtime_log(root_), line + "\n"); }, out, gpu_err);
    if (!started) {
        const std::string why = reims_failure_reason(out);   // L-320: say what reims-ctl said
        err = !gpu_err.empty() ? gpu_err : why.empty() ? "The macOS runtime didn't start." : "The macOS runtime didn't start: " + why;
        return false;
    }
    if (want_mib) std::ofstream((fs::path(vm_dir()) / "wsm-last-memory").string(), std::ios::trunc) << want_mib << "\n";
    return done();
}

void RuntimeHost::block_starts(const std::string& why) {
    std::lock_guard<std::mutex> l(mu_);
    start_block_ = why;
}

std::string RuntimeHost::start_block() const {
    std::lock_guard<std::mutex> l(mu_);
    return start_block_;
}

void RuntimeHost::set_maintenance(const VmPaths& vm, bool on) {
    std::lock_guard<std::mutex> l(mu_);
    std::error_code ec;
    if (!on) { fs::remove(vm.maintenance_running(), ec); return; }
    fs::create_directories(vm.config_dir(), ec);
    std::ofstream(vm.maintenance_running(), std::ios::trunc) << "instance job\n";
}

void RuntimeHost::resources(int& cpus, uint64_t& memory_mib) const {
    const VmToml t = read_vm_toml((fs::path(vm_dir()) / "vm.toml").string()).value_or(VmToml{});
    cpus = t.cpus;
    memory_mib = t.memory_mib;
}

bool RuntimeHost::set_resources(int cpus, uint64_t memory_mib, std::string& err) {
    if (!fs::exists((fs::path(vm_dir()) / "vm.toml").string())) { err = "The macOS runtime isn't installed."; return false; }
    if (fs::exists(current().setup_running())) { err = "macOS is still being set up."; return false; }
    std::lock_guard<std::mutex> l(mu_);
    if (err = move_block_reason(root_); !err.empty()) return false;   // M1: not during a storage move
    if (reims("set " + vm_name() + " --cpus " + std::to_string(cpus) + " --memory " + std::to_string(memory_mib) + "M") != 0) {
        err = "WSMac couldn't save the runtime's resources."; return false;
    }
    return true;
}

void RuntimeHost::ensure_free_ssh_port() {
    // Only while the runtime is off: QEMU itself holds the port while it runs.
    if (pid()) return;
    const int current = runtime_ssh_port(root_, vm_name());
    if (tcp_port_free(current)) return;
    const int next = pick_free_ssh_port(current);
    if (next <= 0 || next == current) return;
    if (reims("set " + vm_name() + " --ssh-port " + std::to_string(next)) == 0)
        append_log(runtime_log(root_), "SSH port " + std::to_string(current) +
                   " is used by another program; the runtime now uses " + std::to_string(next) + "\n");
}

void RuntimeHost::apply_profile() {
    // v1: frames pushed by QEMU's VNC server (key -> pixel ~46 ms instead of ~580 ms with
    // screendumps), and zero writes stored as nothing (so the image can shrink). Before this was
    // set here it existed only on the machine it was measured on.
    // v2: the installed system disk on virtio-blk instead of emulated SATA (AHCI is slow under
    // WHPX; boot 60 s -> 47 s). Tried once: "2-trial" until macOS is seen up on it
    // (confirm_disk_profile), "2-ahci" when it wasn't and SATA was put back.
    const std::string mark = (fs::path(vm_dir()) / "wsm-profile").string();
    std::string all;
    {
        std::ifstream toml((fs::path(vm_dir()) / "vm.toml").string());   // closed before reims-ctl rewrites it
        all.assign(std::istreambuf_iterator<char>(toml), std::istreambuf_iterator<char>());
    }
    // Always, once installed: no window for macOS's screen (setup leaves it on; it showed the
    // Apple logo and progress bar at every boot).
    if (std::filesystem::exists(current().ready_marker()) &&
        all.find("REIMS_VGPU_WINDOW = \"0\"") == std::string::npos)
        reims("set " + vm_name() + " --env REIMS_VGPU_WINDOW=0");
    // WSMac's QEMU options (wsmac_qemu_extra_args), checked against vm.toml itself (setup
    // replaces the extra args, so a marker file could claim options that are gone). A runtime
    // set up before the socket directory existed still has VNC on TCP and is moved here.
    // The parsed list must be exactly WSMac's: any other argument is replaced (security review H1).
    // CLI-only mode (ruling 11): [runtime] graphics, set on the VM when vm.toml saves another value.
    // vmware-svga also gets -display none, so QEMU opens no window and uses no udmabuf.
    const auto cfg = load_wsmac_config(wsmac_config_path());
    static std::atomic<bool> graphics_warned{false};   // one warning per process, not one per start
    for (const auto& w : cfg.warnings)
        if (w.rfind("runtime.graphics", 0) == 0 && !graphics_warned.exchange(true))
            append_log(runtime_log(root_), "quince.conf: " + w + "\n");
    // K5: the instance's macOS decides whether reims Metal works (Tahoe), else the fallback display.
    const MacosProfile* profile = macos_profile(instance_macos(current()));
    std::string graphics = graphics_for(profile, cfg.runtime_graphics);
    if (!profile || !profile->reims_metal)   // P4 V2, L-403: each start says why reims Metal is off, whatever the config says
        append_log(runtime_log(root_), instance_macos_name(current()) + " has no reims GPU driver; using the fallback display.\n");
    const VmToml saved = read_vm_toml((fs::path(vm_dir()) / "vm.toml").string()).value_or(VmToml{});
    if (saved.graphics != graphics && reims(set_graphics_args(current(), graphics)) != 0) {
        append_log(runtime_log(root_), "graphics " + graphics + " couldn't be set; the VM starts with " +
                                           (saved.graphics.empty() ? std::string("its saved graphics") : saved.graphics) + "\n");
        graphics = saved.graphics;   // so -display below matches the graphics the VM really has
    }
    const std::string sockets = runtime_socket_dir(root_);
    const ExtraArgs own{false, {}, sockets, graphics == "vmware-svga", cfg.runtime_disk_cache == "direct"};
    // Without a safe socket dir ("") only the display option is managed (added, or removed again).
    const bool has_display = std::find(saved.extra_args.begin(), saved.extra_args.end(), "-display") != saved.extra_args.end();
    // This replaces the whole list, so any other extra args go too (as WSMac's H1 rule does).
    if ((!sockets.empty() || own.no_display || has_display) && saved.extra_args != extra_args_list(own))
        reims(set_extra_args(current(), own));
    std::string v = profile_state();
    if (v.empty() || v == "0") {
        v = "1";
        std::ofstream(mark, std::ios::trunc) << v << "\n";
    }
    // Only once macOS is installed (setup ejects the installer first, as reims-ctl requires).
    if (v == "1" && std::filesystem::exists(current().ready_marker()) &&
        reims("set " + vm_name() + " --disk-controller virtio") == 0)
        std::ofstream(mark, std::ios::trunc) << "2-trial\n";
}

std::string RuntimeHost::profile_state() const {
    std::ifstream in((fs::path(vm_dir()) / "wsm-profile").string());
    std::string v;
    std::getline(in, v);
    while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
    return v;
}

void RuntimeHost::confirm_disk_profile(bool came_up) {
    if (profile_state() != "2-trial") return;
    const std::string mark = (fs::path(vm_dir()) / "wsm-profile").string();
    if (came_up) { std::ofstream(mark, std::ios::trunc) << "2\n"; return; }
    // macOS didn't come up on virtio: back to SATA for good, and start again.
    std::string e;
    {
        std::lock_guard<std::mutex> l(mu_);
        reims("stop " + vm_name() + " --force");
        reims("set " + vm_name() + " --disk-controller ahci");
        std::ofstream(mark, std::ios::trunc) << "2-ahci\n";
    }
    ensure_running(e);
}

bool RuntimeHost::compact(std::string& err, uint64_t* before_bytes, uint64_t* after_bytes) {
    namespace fs = std::filesystem;
    std::lock_guard<std::mutex> l(mu_);
    if (pid()) { err = "The runtime must be stopped first."; return false; }
    if (err = move_block_reason(root_); !err.empty()) return false;   // M7: the move copies this disk
    const fs::path dir = vm_dir();
    const std::string disk = (dir / "disk.qcow2").string(), tmp = (dir / "disk.compact.qcow2").string(), old = (dir / "disk.old.qcow2").string();
    std::error_code ec;
    // Follow a link: the runtime's folder may live on another drive.
    uint64_t before = fs::file_size(disk, ec);
    if (ec) { err = "The runtime's disk wasn't found."; return false; }
    // Enough room for the new file next to the old one (it ends up far smaller than this).
    auto space = fs::space(vm_dir(), ec);
    if (!ec && space.available < before / 2) { err = "Not enough free space to compact the runtime."; return false; }
    fs::remove(tmp, ec);
    const auto run = run_hidden;
    // Flattens any backing chain, skips unused and zero clusters, compresses the rest (zstd).
    using namespace std::chrono_literals;
    int rc = run({qemu_img_, "convert", "-c", "-m", "8", "-W", "-O", "qcow2", "-o", "compression_type=zstd", disk, tmp}, 3h);
    if (rc != 0 || run({qemu_img_, "check", "-q", tmp}, 30min) != 0) {
        fs::remove(tmp, ec);
        err = "The runtime's disk couldn't be compacted.";
        return false;
    }
    fs::remove(old, ec);
    fs::rename(disk, old, ec);
    if (ec) { fs::remove(tmp, ec); err = "The runtime's disk is in use."; return false; }
    fs::rename(tmp, disk, ec);
    if (ec) { std::error_code e2; fs::rename(old, disk, e2); err = "The compacted disk couldn't be put in place."; return false; }
    fs::remove(old, ec);
    if (before_bytes) *before_bytes = before;
    if (after_bytes) *after_bytes = fs::file_size(disk, ec);
    return true;
}

bool RuntimeHost::grow_disk(uint64_t new_bytes, std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    if (err = move_block_reason(root_); !err.empty()) return false;   // M1: not during a storage move
    // Checked under mu_, so no start slips in between; qemu-img's own locks are not relied on.
    if (pid() || running_instance(root_) == vm_name()) { err = "Stop macOS first, or let WSMac restart it."; return false; }
    if (fs::exists(current().setup_running())) { err = "macOS is still being set up."; return false; }
    using namespace std::chrono_literals;
    const std::string disk = (fs::path(vm_dir()) / "disk.qcow2").string();
    const auto size = qcow2_virtual_size(disk);
    if (!size) { err = "The macOS disk wasn't found."; return false; }
    if (new_bytes <= *size) { err = "WSMac can't make the disk smaller."; return false; }
    if (run_hidden({qemu_img_, "check", "-q", disk}, 30min) != 0) {
        err = "The macOS disk has errors, so WSMac didn't change it. Save a diagnostic report."; return false;
    }
    if (run_hidden({qemu_img_, "resize", "-q", disk, std::to_string(new_bytes)}, 10min) != 0) {
        err = "The macOS disk couldn't be made larger."; return false;
    }
    if (run_hidden({qemu_img_, "check", "-q", disk}, 30min) != 0 || qcow2_virtual_size(disk) != new_bytes) {
        err = "The macOS disk didn't check out after it was made larger. Save a diagnostic report."; return false;
    }
    // macOS takes the new space at its next sign-in (wsm-grow-disk.sh).
    std::ofstream((fs::path(vm_dir()) / "disk-grow-pending").string(), std::ios::trunc) << "0\n";
    return true;
}

bool RuntimeHost::shutdown(std::string& err) {
    std::lock_guard<std::mutex> l(mu_);
    if (!pid()) return true;
    std::string r;
    qmp("{\"execute\":\"cont\"}", r);  // a paused guest can't hear the power button
    if (reims("stop " + vm_name()) != 0) { err = "The runtime didn't shut down cleanly."; return false; }
    return true;
}

} // namespace wsm::runtime
