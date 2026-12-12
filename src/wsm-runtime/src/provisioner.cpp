#include "wsm/child_processes.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/product.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/setup_assistant.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/setup_memory.hpp"
#include "wsm/qemu_extra_args.hpp"
#include "wsm/runtime_sockets.hpp"
#include "wsm/setup_payload.hpp"
#include "wsm/log_file.hpp"

#include <nlohmann/json.hpp>
#include "wsm/guest_app_path.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/recovery_script.hpp"
#include "wsm/setup_resume.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/vm_health.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/drive_kind.hpp"
#include "wsm/vm_guest_detect.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/reims_contract.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/progress_watch.hpp"
#include "wsm/gpu_choice.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/paths.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace wsm::runtime {
namespace {

// The colour-coded result channel (kRecoveryColourFns, read_verdict) is in recovery_script.hpp.
std::string read_all(const std::string& path);

constexpr const char* kStageStickName = "wsm-setup-stick";   // folder under cache/tmp

constexpr const char* kRecoveryRefused =
    "The macOS Recovery terminal didn't accept setup's commands. Close other heavy programs and press Try again.";

// Bytes this user may still write on the filesystem holding path.
std::optional<uint64_t> free_bytes(const fs::path& path) {
    struct statvfs v{};
    if (statvfs(path.c_str(), &v) != 0) return std::nullopt;
    return static_cast<uint64_t>(v.f_bavail) * v.f_frsize;
}

// A guest provision script from the staged asset tree (K1).
fs::path provision_script(const std::string& name) { return wsm::core::asset_dir() / "guest" / "provision" / name; }

uint64_t host_mib() { return wsm::core::host_total_ram_bytes() / (1024 * 1024); }

} // namespace

const char* prov_state_name(ProvState s) {
    switch (s) {
        case ProvState::Idle: return "idle";
        case ProvState::Preparing: return "preparing";
        case ProvState::Downloading: return "downloading";
        case ProvState::CreatingRuntime: return "creating";
        case ProvState::BootingRecovery: return "booting";
        case ProvState::PreparingDisk: return "disk";
        case ProvState::CopyingInstaller: return "copying";
        case ProvState::Installing: return "installing";
        case ProvState::FirstBoot: return "first_boot";
        case ProvState::Finishing: return "finishing";
        case ProvState::Ready: return "ready";
        case ProvState::Failed: return "failed";
    }
    return "unknown";
}

std::string stage_installer_command(bool online) {
    return std::string(online ? "WSM_INSTALL_ONLINE=1 " : "") + "sh /tmp/wsm-stage-installer.sh \"$V\"";
}

double install_wait_percent(uint64_t grown_bytes) {
    // From startosinstall to first boot the disk grows ~38 GB on Tahoe (~19 GB preparing, ~19 GB
    // installing; measured on the D: test runs, with and without the staged copy). The old
    // 14 GB divisor reached 92 % after a third of the install and then sat there for an hour.
    // The online route (L-114) grows ~32.5 GB from an empty disk, download included: ~87 %.
    const double grown = static_cast<double>(grown_bytes) / (36.0 * 1024 * 1024 * 1024);
    return std::min(92.0, 58 + grown * 34);
}

int install_wait_cap_s(bool online, uint64_t download_bytes) {
    return 4 * 3600 + (online ? static_cast<int>(download_bytes / 1000000) : 0);
}

Provisioner::Provisioner(std::string root) : root_(std::move(root)) {
    selected_ = active_vm(root_);
    macos_ = recorded_macos(selected_).value_or("tahoe");
    vm_ = selected_.name;
    vm_dir_ = selected_.vm_dir().string();
    reims_ctl_ = wsm::core::tool_path("reims-ctl", root_).string();   // the AppImage's bundled copy first
    qemu_img_ = wsm::core::tool_path("qemu-img", root_).string();
    share_dir_ = (fs::path(root_) / "fs").string();
    if (fs::exists(current().ready_marker())) {
        snap_.state = ProvState::Ready; snap_.percent = 100; snap_.title = "macOS is ready";
    }
}

Provisioner::~Provisioner() {
    cancel_.cancel();
    if (worker_.joinable()) worker_.join();
}

VmPaths Provisioner::current() const { std::lock_guard<std::mutex> l(sel_mu_); return selected_; }

bool Provisioner::select(const VmPaths& vm, std::string& err) {
    if (vm.name == current().name && vm.root == fs::path(root_)) return true;
    if (!claim_run()) { err = "Setup is already running."; return false; }   // holds off begin() meanwhile
    struct Release { std::atomic<bool>& r; ~Release() { r = false; } } release{running_};
    if (const auto running = running_instance(root_)) { err = one_vm_message(*running); return false; }
    {   // the instance's own macOS (V2), so a repair or a resumed setup uses its sizes and screens
        const std::string macos = recorded_macos(vm).value_or("tahoe");
        std::lock_guard<std::mutex> l(sel_mu_);
        selected_ = vm;
        macos_ = macos;
    }
    vm_ = vm.name;
    vm_dir_ = vm.vm_dir().string();
    std::lock_guard<std::mutex> l(mu_);
    snap_ = {};
    if (fs::exists(vm.ready_marker())) { snap_.state = ProvState::Ready; snap_.percent = 100; snap_.title = "macOS is ready"; }
    return true;
}

bool Provisioner::cancel(std::string& err) {
    {
        // Under mu_, like the start in claim_run: a cancel is never cleared by a start that
        // races it, and never lands between a start's claim and its reset.
        std::lock_guard<std::mutex> l(mu_);
        if (!busy()) { err = "Setup isn't running."; return false; }
        cancel_.cancel();
        snap_.detail = "Stopping. This can take a few minutes.";   // WSMac L-120: run_reims waits for reims-ctl's whole group
    }
    log("cancel requested");
    return true;
}

// reims-ctl's QMP socket for the VM setup drives (K1 qmp_socket_path).
std::string Provisioner::qmp_sock() const { return wsm::core::qmp_socket_path(vm_dir_, vm_).string(); }

// Every unix socket the runtime uses must fit AF_UNIX's 108 bytes: reims-ctl's qmp.sock (the data
// folder's, else the runtime dir's), and WSMac's own in the per-user socket folder.
std::string Provisioner::socket_problem() const {
    if (const std::string q = qmp_sock(); q.empty() || !unix_socket_path_fits(q))
        return "The WSMac data folder path is too long for the runtime's control socket. Choose a shorter folder.";
    return runtime_socket_problem(runtime_socket_dir(root_));
}

bool Provisioner::claim_run() {
    std::lock_guard<std::mutex> l(mu_);
    if (running_.exchange(true)) return false;
    cancel_.reset();   // a cancel of an earlier run must not stop this one
    return true;
}

void Provisioner::pause_ms(uint32_t ms, std::source_location at) const {
    const auto t0 = std::chrono::steady_clock::now();
    const bool cancelled = cancel_.wait_for(std::chrono::milliseconds(ms));
    sleeps_.add(at.line(), static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
    if (cancelled) throw SetupCancelled{};
}

void Provisioner::run_cancellable(const std::function<void()>& body) {
    // Cancelled only when the body was stopped by the cancel (SetupCancelled, also thrown by a
    // cancelled reims-ctl call); a cancel that arrives after the body finished changes nothing.
    bool cancelled = false;
    try {
        if (cancel_.cancelled()) throw SetupCancelled{};   // cancelled before the worker began
        body();
    } catch (const SetupCancelled&) {
        cancelled = true;
    }
    if (cancelled) {
        const auto stop = run_reims(reims_ctl_, root_, "stop " + vm_ + " --force", std::chrono::minutes(3));
        log("reims-ctl stop " + vm_ + " --force (after cancel) -> " +
            (stop.timed_out ? std::string("timed out") : std::to_string(stop.exit_code)));
        fail("Setup was cancelled. Your download and disk are kept; press Install to continue.");
    }
    // P5 W1: where this setup (or repair) waited, ready, failed or cancelled alike.
    if (const std::string line = sleep_ledger_line(sleeps_.top(10)); !line.empty()) log(line);
    sleeps_.clear();
}

void Provisioner::log(const std::string& line) const {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char ts[32]; std::strftime(ts, sizeof(ts), "%H:%M:%S ", &tm);
    append_log((fs::path(root_) / "logs/provision.log").string(), ts + line + "\n");   // rotated at 5 MiB (TD-42)
}

void Provisioner::set(ProvState s, double pct, const std::string& title, const std::string& detail) {
    std::lock_guard<std::mutex> l(mu_);
    snap_.state = s; snap_.percent = pct; snap_.title = title; snap_.detail = detail;
    log(std::string("[") + prov_state_name(s) + "] " + title + (detail.empty() ? "" : " — " + detail));
}

void Provisioner::fail(const std::string& why) {
    // A command Recovery's Terminal never accepted (guest_shell) explains the step's failure.
    const std::string text = shell_refused_ ? kRecoveryRefused : why;
    if (shell_refused_) log("[failed] " + why);
    shell_refused_ = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        snap_.state = ProvState::Failed; snap_.error = text;
    }
    log("[failed] " + text);
}

ProvSnapshot Provisioner::snapshot() const { std::lock_guard<std::mutex> l(mu_); return snap_; }

std::string Provisioner::to_json() const {
    const auto s = snapshot();
    return nlohmann::json{{"state", prov_state_name(s.state)}, {"percent", s.percent}, {"title", s.title}, {"detail", s.detail},
                          {"error", s.error}, {"busy", running_.load()}, {"instance", current().name}}
        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// ---------------------------------------------------------------- discovery

namespace {

enum class InstallerKind { Offline, Online };

// The SHA-256 an online installer's sidecar <file>.sha256 records: one sha256sum line, 64
// lower-case hex, two spaces, the file's name. "" when the sidecar is missing or malformed.
std::string recorded_sha256(const fs::path& f) {
    std::ifstream in(f.string() + ".sha256", std::ios::binary);
    std::string text(std::istreambuf_iterator<char>(in), {});
    if (!text.empty() && text.back() == '\n') text.pop_back();
    const std::string name = f.filename().string();
    if (text.size() != 66 + name.size() || text.compare(64, 2, "  ") != 0 || text.compare(66, std::string::npos, name) != 0) return {};
    for (size_t i = 0; i < 64; ++i)
        if (!std::isdigit(static_cast<unsigned char>(text[i])) && (text[i] < 'a' || text[i] > 'f')) return {};
    return text.substr(0, 64);
}

// An installer setup can use, by type (K5, round 6 C2), else nullopt:
//  - offline macOS-<Name>-...-offline-installer.img: complete (no .part), a regular file over 10 GB;
//  - online macOS-<Name>-online-installer.dmg (Apple's recovery image): no .part, a regular file
//    (a symlink is followed) of 300 MB to 3 GB whose last 512 bytes start "koly" (a UDIF trailer,
//    reims-ctl's is_dmg), with its .sha256 sidecar. The hash itself is checked before create.
std::optional<InstallerKind> usable_installer(const fs::path& f) {
    std::error_code ec;
    const auto n = f.filename().string();
    if (n.find(".part") != std::string::npos || !fs::is_regular_file(f, ec)) return std::nullopt;
    const uint64_t size = fs::file_size(f, ec);
    if (ec) return std::nullopt;
    if (n.find("-offline-installer.img") != std::string::npos)
        return size > 10ull * 1000 * 1000 * 1000 ? std::optional(InstallerKind::Offline) : std::nullopt;
    if (n.rfind("macOS-", 0) != 0 || !n.ends_with("-online-installer.dmg") || size < 300000000ull || size > 3000000000ull)
        return std::nullopt;
    std::ifstream in(f, std::ios::binary);
    char koly[4] = {};
    in.seekg(static_cast<std::streamoff>(size - 512));
    if (!in.read(koly, 4) || std::string_view(koly, 4) != "koly" || recorded_sha256(f).empty()) return std::nullopt;
    return InstallerKind::Online;
}

// sha256sum's hash of f (lower-case hex), "" when it can't run, takes over 10 minutes or setup is
// cancelled. About 10 s for 1 GB on a hard disk.
std::string file_sha256(const fs::path& f, const CancelToken& cancel) {
    int out_fd = -1;
    SpawnOptions o;
    o.stdout_read = &out_fd;
    const pid_t pid = spawn_owned({"/usr/bin/sha256sum", "--", f.string()}, o);
    if (pid < 0) return {};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    std::string out;
    char buf[256];
    bool eof = false;
    while (!eof && !cancel.cancelled()) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) break;
        pollfd p[2] = {{out_fd, POLLIN, 0}, {cancel.fd(), POLLIN, 0}};
        const int r = poll(p, 2, static_cast<int>(left));
        if (r < 0 && errno != EINTR) break;
        if (r <= 0 || !p[0].revents) continue;   // EINTR, timeout or cancel: rechecked by the loop
        const ssize_t n = read(out_fd, buf, sizeof(buf));
        if (n > 0) out.append(buf, static_cast<size_t>(n));
        else if (n == 0 || errno != EINTR) eof = true;
    }
    close(out_fd);
    const auto rc = eof ? wait_owned(pid, std::chrono::seconds(10)) : std::nullopt;
    if (!rc) { kill_owned(pid, std::chrono::milliseconds(500)); return {}; }
    // A name with "\" or a newline makes sha256sum escape it and start the line with "\".
    if (!out.empty() && out[0] == '\\') out.erase(0, 1);
    return *rc == 0 && out.size() >= 64 ? out.substr(0, 64) : std::string();
}

} // namespace

ProvPlan Provisioner::plan() const {
    ProvPlan p;
    p.socket_problem = socket_problem();
    p.socket_path_ok = p.socket_problem.empty();
    const auto kvm = wsm::core::probe_kvm();
    // An arm64 host's KVM runs no x86-64 guest: macOS runs emulated there, without KVM.
    p.emulated = wsm::core::runtime_emulated();
    p.kvm_ready = p.emulated || kvm.device_usable;
    p.kvm_problem = p.kvm_ready ? "" : wsm::core::kvm_unavailable_message(kvm);
    std::error_code ec;
    std::vector<fs::path> offline, online;
    const auto add = [&](const fs::path& f) {
        if (const auto kind = usable_installer(f)) (*kind == InstallerKind::Offline ? offline : online).push_back(f);
    };
    for (auto& e : fs::directory_iterator(fs::path(root_) / "runtime" / "reims-ctl" / "installers", ec)) add(e.path());
    {
        std::ifstream cfg((fs::path(root_) / "runtime/config/installer-path.txt").string(), std::ios::binary);
        std::string line;
        std::getline(cfg, line);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        // The user's own image is a fallback: one in the downloads folder comes first.
        if (!line.empty() && !pick_installer(offline, setup_macos()) && !pick_installer(online, setup_macos())) add(fs::path(line));
    }
    // Chosen by macOS name, newest first (TD-39); never "whichever the folder listed last". For one
    // version an offline image wins: nothing more to download.
    auto chosen = pick_installer(offline, setup_macos());
    if (!chosen) { chosen = pick_installer(online, setup_macos()); p.installer_online = chosen.has_value(); }
    if (chosen) {
        p.reuse_installer = true;
        p.installer_path = chosen->string();
        const auto name = chosen->filename().string();
        if (!p.installer_online && name.rfind("macOS-", 0) == 0) {
            auto rest = name.substr(6);
            auto dash = rest.find('-');
            p.macos_name = "macOS " + rest.substr(0, dash) + " " + rest.substr(dash + 1, rest.find('-', dash + 1) - dash - 1);
        }
    }
    const MacosProfile& profile = *macos_profile(setup_macos());   // sizes per macOS version (TD-29)
    p.graphics = graphics_for(&profile, load_wsmac_config(wsmac_config_path()).runtime_graphics);
    if (!p.reuse_installer || p.installer_online) p.macos_name = profile.name;
    // An online installer is Apple's recovery image: macOS itself still downloads during the install.
    p.download_bytes = p.reuse_installer && !p.installer_online ? 0 : profile.download_bytes;
    p.disk_needed_bytes = setup_disk_needed(profile, p.reuse_installer && !p.installer_online);
    const auto storage = runtime_storage_path(root_);
    // L-118: a new data root has no storage folder yet; ask its nearest existing parent.
    const auto existing = existing_ancestor(storage);
    p.drive = mount_point_of(fs::weakly_canonical(existing, ec), read_mounts());
    if (const auto f = free_bytes(existing)) p.free_bytes = *f;
    p.minutes = p.reuse_installer ? 45 : 75;
    p.drive_kind = drive_kind(existing.string());
    if (p.drive_kind == "hdd" || p.drive_kind == "usb") {
        p.minutes = p.reuse_installer ? 100 : 130;   // measured: 80 min for the 92 % step alone on USB
        p.fast_drive = faster_drive_with_space(p.drive, p.disk_needed_bytes + 5000000000ull, &p.fast_drive_kind, &p.fast_drive_free);
    }
    if (p.emulated) p.minutes *= 4;
    return p;
}

// ---------------------------------------------------------------- process helpers

// What QEMU said when it exited at start, as something the user can act on. Without this every
// start failure read "didn't start" and people waited or retried forever (no Vulkan driver:
// the 42 % report; the hypervisor refusing the virtual CPU: issue #138).
static std::string start_failure_text(const std::string& out, const std::string& fallback);
static std::string start_failure(const std::string& out, const std::string& fallback) {
    return start_failure_text(out, fallback) + wsm::runtime::nested_vm_note();
}
static const char* const kNoVulkanText =
    "This PC's graphics driver has no Vulkan support, which Quince's macOS graphics need. Install your "
    "distribution's Vulkan driver for your graphics card (Mesa for Intel and AMD, or NVIDIA's driver), then try again.";
static std::string start_failure_text(const std::string& out, const std::string& fallback) {
    if (out.find("Unable to find a Vulkan driver") != std::string::npos || out.find("rt-refused-vulkan") != std::string::npos ||
        out.find("vkCreateInstance failed") != std::string::npos)
        return kNoVulkanText;
    if (out.find("failed to initialize kvm") != std::string::npos || out.find("Could not access KVM kernel module") != std::string::npos ||
        out.find("kvm_init_vcpu") != std::string::npos)
        return "KVM refused to create the virtual CPU. Turn on virtualization (Intel VT-x / AMD SVM) in the BIOS, make "
               "sure your account can use /dev/kvm (the kvm group), then try again.";
    if (out.find("not enough memory") != std::string::npos || out.find("Cannot allocate memory") != std::string::npos ||
        out.find("failed to allocate") != std::string::npos)
        return "This PC didn't have enough free memory to start macOS. Close other programs or lower the memory in "
               "Settings > Resources, then try again.";
    return fallback;
}

int Provisioner::reims(const std::string& args, std::string* out) const {
    // C1: setup and repair start QEMU here: never during a storage move, and under the move lock
    // (shared) from the check to the spawn.
    std::optional<MoveLock> move_lock;
    if (args.rfind("start ", 0) == 0) {
        move_lock.emplace(fs::path(root_), false);
        const std::string why = move_lock->ok() ? move_block_reason(fs::path(root_)) : "Quince couldn't check for a storage move.";
        if (!why.empty()) {
            log(why);
            if (out) *out = why;
            return 1;
        }
    }
    // Before any start: another program on the SSH port would make QEMU's forward fail (setup
    // then waited 20 minutes at 96% for a sign-in that could never connect).
    if (args.rfind("start ", 0) == 0 && !vm_running()) {
        const int current = runtime_ssh_port(root_, vm_);
        if (!tcp_port_free(current)) {
            const int next = pick_free_ssh_port(current);
            if (next > 0 && next != current && reims("set " + vm_ + " --ssh-port " + std::to_string(next)) == 0)
                log("SSH port " + std::to_string(current) + " is used by another program; using " + std::to_string(next));
        }
    }
    // Surface download progress lines ("... 41% ...") to the wizard.
    auto progress = [this](const std::string& acc) {
        auto pct = acc.rfind('%');
        if (pct != std::string::npos && pct >= 2) {
            size_t b = pct; while (b > 0 && (isdigit(static_cast<unsigned char>(acc[b - 1])) || acc[b - 1] == '.')) --b;
            if (b < pct) {
                double v = atof(acc.substr(b, pct - b).c_str());
                std::lock_guard<std::mutex> l(mu_);
                // reims-ctl reports percentages for individual download/verification steps,
                // not the total installer. They can legitimately return to zero.
                if (snap_.state == ProvState::Downloading && !cancel_.cancelled() && v >= 0 && v <= 100) {
                    snap_.detail = "Current download step: " + acc.substr(b, pct - b) +
                        "% (the download has several steps)";
                }
            }
        }
    };
    const ReimsRun run = run_reims(reims_ctl_, root_, args, reims_timeout(args), &cancel_, progress);
    if (!run.started) {
        log("could not start reims-ctl: " + reims_ctl_);
        return -1;
    }
    const std::string& acc = run.output;
    const std::string result = run.timed_out ? "timed out" : run.cancelled ? "cancelled" : std::to_string(run.exit_code);
    const std::string left = run.group_left ? " (reims-ctl's processes still running after 10 min)" : "";
    log("reims-ctl " + args + " -> " + result + left + "\n" + acc.substr(acc.size() > 4000 ? acc.size() - 4000 : 0));
    if (out) *out = acc;
    if (run.cancelled) throw SetupCancelled{};
    return run.timed_out ? -1 : run.exit_code;
}

bool Provisioner::vm_running() const {
    std::string resp;
    return wsm::core::QmpUnixClient(qmp_sock()).execute("{\"execute\":\"query-status\"}", resp, 1500);
}

bool Provisioner::recover_paused_setup_vm() {
    std::string response;
    if (!wsm::core::QmpUnixClient(qmp_sock()).execute("{\"execute\":\"query-status\"}", response, 1500)) return false;
    const auto state = qmp_status_name(response);
    if (!unexpected_setup_stop(state)) return false;
    if (state == "io-error") {
        // Nearly always a full drive: say so, with numbers.
        if (out_of_space(4ull * 1000 * 1000 * 1000)) return true;
        fail("The macOS disk reported an I/O error. Check free space and save a diagnostic report before retrying.");
        return true;
    }
    if (++setup_crash_restarts_ > 6) {
        fail("The macOS runtime repeatedly stopped during setup. Your installer and disk are preserved; save a diagnostic report.");
        return true;
    }
    log("setup runtime stopped (" + state + "); restarting the existing disk, attempt " + std::to_string(setup_crash_restarts_));
    if (reims("stop " + vm_ + " --force") != 0 || reims("start " + vm_) != 0)
        fail("Quince couldn't restart the stopped macOS runtime. Your installer and disk are preserved.");
    return true;
}

// Free bytes where the runtime's disk lives (a symlink may point at another drive).
uint64_t Provisioner::runtime_free_bytes() const {
    std::error_code ec;
    const fs::path dir = fs::exists(vm_dir_, ec) ? fs::path(vm_dir_) : existing_ancestor(runtime_storage_path(root_));
    return free_bytes(dir).value_or(UINT64_MAX);
}

// Issue #117: setup carried on with a nearly full drive; QEMU then paused the disk (ENOSPC) and
// the wizard sat at the same percentage with no explanation. Stop with a clear message instead.
bool Provisioner::out_of_space(uint64_t reserve_bytes) {
    const uint64_t free_now = runtime_free_bytes();
    if (free_now == UINT64_MAX || free_now >= reserve_bytes) return false;
    const auto drive = mount_point_of(fs::absolute(existing_ancestor(runtime_storage_path(root_))), read_mounts());
    char gb[32]; snprintf(gb, sizeof(gb), "%.1f", static_cast<double>(free_now) / 1e9);
    char need[32]; snprintf(need, sizeof(need), "%.0f", static_cast<double>(reserve_bytes) / 1e9);
    fail("The drive " + drive + " is almost full (" + gb + " GB free). Free at least " + need +
         " GB, then open WSMac to continue setup. Everything downloaded so far is kept.");
    return true;
}

uint64_t Provisioner::disk_bytes() const {
    std::error_code ec; auto s = fs::file_size((fs::path(vm_dir_) / "disk.qcow2").string(), ec); return ec ? 0 : s;
}

bool Provisioner::screen_dump(std::vector<uint8_t>& rgb, int& w, int& h) const {
    std::string ppm = (fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), err;
    wsm::core::ensure_private_dir(fs::path(root_) / "cache/tmp");
    // QEMU writes into an existing file and keeps its mode: the guest's screen stays 0600 (and so
    // do the logs/*.ppm copies, which copy_file makes with the same mode).
    if (const int fd = wsm::core::secret_detail::open_retry(ppm.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600); fd >= 0) {
        if (fchmod(fd, 0600) != 0) log("screen dump: couldn't restrict " + ppm);
        close(fd);
    }
    if (!wsm::core::QmpUnixClient(qmp_sock()).capture_screendump_ppm(ppm, err)) return false;
    std::ifstream f(ppm, std::ios::binary);
    std::string magic; int maxv = 0;
    f >> magic >> w >> h >> maxv; f.get();
    if (magic != "P6" || w <= 0 || h <= 0) return false;
    rgb.resize(static_cast<size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), rgb.size());
    return static_cast<size_t>(f.gcount()) == rgb.size();
}

double Provisioner::screen_fraction_nonblack() const {
    std::vector<uint8_t> px; int w = 0, h = 0;
    if (!screen_dump(px, w, h)) return -1;
    size_t lit = 0, total = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < total; i += 7) if (px[i * 3] + px[i * 3 + 1] + px[i * 3 + 2] > 60) ++lit;
    return static_cast<double>(lit) / (total / 7.0);
}

bool Provisioner::guest_shell(const std::string& cmd, const std::string& failure_log) {
    shell_refused_ = false;
    wsm::core::QmpUnixClient q(qmp_sock());
    const std::string line = ack_wrapped(cmd, failure_log);
    log("guest$ " + cmd);
    RecoveryTyping io;
    io.type = [&] {
        // Keystrokes reach the guest after type_ascii_text returns, so the previous command's green
        // could still be on screen when the next verdict is read, and pass a command that hadn't
        // even run yet. Clear to neutral first and wait until the screen really shows no verdict.
        // (The leading empty line also absorbs a keystroke lost while Terminal's window comes up.)
        if (!q.type_ascii_text("\nprintf '\\033[0m\\033[2J\\033[3J\\033[H'\n")) {
            log("failed to send Recovery Terminal reset command");
            return false;
        }
        for (int i = 0; i < 60; ++i) {
            std::vector<uint8_t> px; int w = 0, h = 0;
            if (screen_dump(px, w, h) && read_verdict(px, w, h) == Verdict::None) break;
            pause_ms(1000);
        }
        if (!q.type_ascii_text(line + "\n")) {
            log("failed to send Recovery Terminal command");
            return false;
        }
        return true;
    };
    io.interrupt = [&] {
        log("no parse acknowledgement within 60 s (a lost keystroke?); Ctrl+C and typing the command again");
        return q.send_key_combo({"ctrl", "c"}, 100);
    };
    // Any verdict colour proves Bash parsed the whole line: blue at its start, green or red at its end.
    io.acked = [&] {
        for (int t = 0; t < 60 * slow_; t += 2) {
            std::vector<uint8_t> px; int w = 0, h = 0;
            if (screen_dump(px, w, h) && read_verdict(px, w, h) != Verdict::None) return true;
            pause_ms(2000);
        }
        return false;
    };
    switch (type_with_ack(io)) {
        case TypeResult::Accepted: log("ack"); return true;
        case TypeResult::Retyped: log("ack after one retype"); return true;
        case TypeResult::SendFailed: return false;
        case TypeResult::Refused: break;
    }
    log("no parse acknowledgement after the retype; giving up on this command");
    save_recovery_evidence("command not acknowledged", "last-recovery-screen");
    shell_refused_ = true;   // the caller's fail() reports kRecoveryRefused
    return false;
}

// Waits for the colour verdict of the last guest_shell command. tick returning false ends the
// wait early (no verdict).
static Verdict wait_verdict(Provisioner* self, const std::function<bool(std::vector<uint8_t>&, int&, int&)>& dump,
                            int timeout_s, const std::function<bool(int)>& tick) {
    int last_wake = -60;
    for (int t = 0; t < timeout_s; t += 3) {
        std::vector<uint8_t> px; int w = 0, h = 0;
        if (dump(px, w, h)) {
            auto v = read_verdict(px, w, h);
            if (v != Verdict::None && v != Verdict::Ack) return v;   // blue: still running
            // Recovery turns the display off after ~10 idle minutes, which hides the verdict of a
            // long command (the installer copy from a hard disk or USB drive takes longer). Wake
            // it the way step_wait_first_boot does: move the pointer, then Shift (types nothing).
            size_t lit = 0, n = 0;
            for (int y = 0; y < h; y += 8)
                for (int x = 0; x < w; x += 8, ++n) {
                    const uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 3];
                    if (p[0] > 16 || p[1] > 16 || p[2] > 16) ++lit;
                }
            if (n && lit * 20 <= n && t - last_wake >= 30) {
                last_wake = t;
                wsm::core::QmpUnixClient q(self->qmp_sock());
                std::string response;
                q.execute("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":["
                          "{\"type\":\"abs\",\"data\":{\"axis\":\"x\",\"value\":1000}},"
                          "{\"type\":\"abs\",\"data\":{\"axis\":\"y\",\"value\":1000}}]}}", response);
                q.send_key_qcode("shift");
                self->pause_ms(1500);
                continue;   // re-read the woken screen at once
            }
        }
        if (tick && !tick(t)) return Verdict::None;
        self->pause_ms(3000);
    }
    return Verdict::None;
}

bool Provisioner::wait_for_marker(const std::string&, int, const std::function<void(int)>&) { return false; }

// Recovery's menu bar is at the top; Utilities > Terminal is the third item of the Utilities menu.
// Positions are fractions of the guest display, so they hold at any resolution. Each attempt is
// verified through the colour channel before anything destructive runs.
// Terminal's window: its background (Tahoe: slate, about 38,44,56) over a real part of the screen.
// Recovery itself is neutral grey and Apple's setup screens don't use this colour, so nothing is
// ever typed into the installer's or Recovery's own windows.
// L-311: on a macOS whose Terminal colour is not in its profile, a window that appeared since
// `before` (the screen before the shortcut) in one uniform colour is a candidate; the caller types
// only the harmless ack probe (guest_shell paints blue, then green) before anything else.
bool Provisioner::terminal_visible(const std::vector<uint8_t>& before) const {
    std::vector<uint8_t> px; int w = 0, h = 0;
    if (!screen_dump(px, w, h)) return false;
    const MacosProfile& profile = *macos_profile(setup_macos());
    if (terminal_background_seen(px.data(), w, h, profile.terminal_backgrounds)) return true;
    if (before.size() != px.size()) return false;
    const auto c = new_uniform_area(before.data(), px.data(), w, h);
    if (!c) return false;
    log("a new window in " + std::to_string(c->r) + "," + std::to_string(c->g) + "," + std::to_string(c->b) +
        " (not a " + profile.slug + " Terminal colour); a typed probe confirms whether it is Terminal");
    return true;
}

void Provisioner::save_recovery_evidence(const std::string& why, const std::string& screen_name) const {
    const MacosProfile& profile = *macos_profile(setup_macos());
    std::string expected;
    for (const auto& c : profile.terminal_backgrounds)
        expected += (expected.empty() ? "" : " ") + std::to_string(c.r) + "," + std::to_string(c.g) + "," + std::to_string(c.b);
    std::vector<uint8_t> px; int w = 0, h = 0;
    std::string seen = "screen not captured";
    if (screen_dump(px, w, h)) {
        std::string titles;
        for (const auto& [x0, x1] : menu_title_spans(px.data(), w, h))
            titles += (titles.empty() ? "" : " ") + std::to_string(x0) + "-" + std::to_string(x1);
        seen = "screen " + std::to_string(w) + "x" + std::to_string(h) + ", colours " + screen_colour_summary(px.data(), w, h) +
               ", menu titles at x " + (titles.empty() ? "none" : titles);
    }
    log("Recovery control evidence (" + why + "): macOS profile " + profile.slug + ", Terminal colours " + expected + ", " + seen +
        "; screen saved as logs/" + screen_name + ".ppm");
    std::error_code ec;
    fs::create_directories((fs::path(root_) / "logs").string(), ec);
    fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs" / (screen_name + ".ppm")).string(),
                  fs::copy_options::overwrite_existing, ec);
}

// Recovery (the installer's, or the installed disk's): Utilities > Terminal by its shortcut
// (Shift+Cmd+T, any resolution), else through the menu. Verified twice: Terminal's window on
// screen before anything is typed, then a command's green verdict.
bool Provisioner::open_recovery_terminal() {
    wsm::core::QmpUnixClient q(qmp_sock());
    auto dump = [this](std::vector<uint8_t>& p, int& w, int& h) { return screen_dump(p, w, h); };
    const RecoveryMenu& menu = macos_profile(setup_macos())->menu;
    for (int attempt = 0; attempt < 4; ++attempt) {
        q.send_key_qcode("esc");
        pause_ms(800);
        std::vector<uint8_t> before; int bw = 0, bh = 0;
        if (!screen_dump(before, bw, bh)) before.clear();
        if (!q.send_key_combo({"shift", "meta_l", "t"}, 100)) log("couldn't send Recovery Terminal shortcut");
        pause_ms(6000);
        if (!terminal_visible(before)) {
            // The Utilities title where it is on this screen, when one is near the profile's place.
            double ux = menu.utilities_x;
            if (!before.empty()) {
                const auto spans = menu_title_spans(before.data(), bw, bh);
                if (const auto x = menu_title_near(spans, static_cast<int>(menu.utilities_x * bw), bw * 4 / 100))
                    ux = static_cast<double>(*x) / bw;
                else
                    log("no menu title near the profile's Utilities place; clicking that place");
            }
            q.send_mouse_click(static_cast<int>(ux * 32767), static_cast<int>(menu.utilities_y * 32767));
            pause_ms(1200);
            q.send_mouse_click(static_cast<int>((ux + menu.terminal_x - menu.utilities_x) * 32767),
                               static_cast<int>(menu.terminal_y * 32767));
            pause_ms(5000);
        }
        if (terminal_visible(before)) {
            // A previous interrupted command may have left Bash at a continuation prompt.
            q.send_key_combo({"ctrl", "c"}, 100);
            pause_ms(3000);
            if (guest_shell("true") && wait_verdict(this, dump, 30, nullptr) == Verdict::Green) return true;
        }
        log("Terminal not confirmed, retrying");
        // On a macOS whose Terminal colour is not measured yet (V2), it shows what that Terminal looks like.
        save_recovery_evidence("Terminal not confirmed, attempt " + std::to_string(attempt + 1), "terminal-not-seen");
        q.send_key_qcode("esc");
        pause_ms(5000);
    }
    return false;
}

// ---------------------------------------------------------------- steps

bool Provisioner::step_create_runtime() {
    if (fs::exists((fs::path(vm_dir_) / "vm.toml").string())) { log("reusing existing runtime definition"); return true; }
    auto p = plan();
    const MacosProfile& profile = *macos_profile(setup_macos());
    // K5: both checks come before any download or create.
    if (p.graphics == "reims-vgpu") {   // L-111: reims-ctl gpus exits 0 with this line on a host without Vulkan;
        // refuse before the download. vmware-svga (the CLI-only display) needs no Vulkan.
        std::string gpus;
        reims("gpus", &gpus);
        if (gpus.find("No Vulkan GPU found") != std::string::npos) { fail(kNoVulkanText); return false; }
    }
    if (p.reuse_installer && p.installer_online) {
        set(ProvState::CreatingRuntime, 2, "Preparing macOS", "Checking the installer");
        const std::string want = recorded_sha256(p.installer_path), got = file_sha256(p.installer_path, cancel_);
        if (got.empty()) {
            if (cancel_.cancelled()) throw SetupCancelled{};   // the user's cancel, not a failed check
            fail("Quince couldn't check the macOS installer " + p.installer_path + ".");
            return false;
        }
        if (got != want) { fail("The macOS installer " + p.installer_path + " does not match its recorded SHA-256."); return false; }
    }
    if (!p.reuse_installer && !reims_catalog_has(setup_macos())) {
        // shortcut: no reims-util call yet; P4's installer spike may make the image here.
        const std::string name = profile.name.substr(profile.name.rfind(' ') + 1);
        fail(profile.name + " needs an installer image: put macOS-" + name + "-online-installer.dmg (from reims-util) with its "
             ".sha256 file in " + (fs::path(root_) / "runtime/reims-ctl/installers").string() +
             ", or name one in runtime/config/installer-path.txt.");
        return false;
    }
    char about[32];
    snprintf(about, sizeof(about), "About %.1f GB", static_cast<double>(p.download_bytes) / 1e9);
    log("macOS: " + setup_macos() + " (" + p.macos_name + ")");
    set(p.reuse_installer ? ProvState::CreatingRuntime : ProvState::Downloading, 2,
        p.reuse_installer ? "Preparing macOS" : "Downloading macOS from Apple",
        p.reuse_installer ? "Using the installer already on this PC" : about);
    // reims-util reuses a complete installer image in the downloads folder and resumes a partial one.
    std::string create_output;
    // The first macOS boot can speak Setup Assistant prompts before the account exists.
    // Keep only this VM silent during installation; enable its audio after offline setup.
    const uint64_t mib = host_mib() ? host_mib() : 16384;
    const uint64_t install_mib = mib >= 24 * 1024 ? 8192 : setup_memory_mib(mib);
    // Use the discovered image explicitly: a newer Apple catalog must not turn a
    // reusable local installer into another full macOS download.
    const unsigned cpus = std::thread::hardware_concurrency();
    const int setup_cpus = cpus >= 16 ? 8 : cpus >= 12 ? 6 : 4;
    const int ssh_port = instance_ssh_port(root_, current());
    forget_guest_host_key(root_);   // the new disk gets a new host key (TD-12)
    std::string create_cmd;
    try {
        create_cmd = create_args(current(), setup_macos(), p.reuse_installer ? std::optional<fs::path>(p.installer_path) : std::nullopt,
                                 install_mib, setup_cpus, ssh_port > 0 ? ssh_port : kDefaultSshPort,
                                 graphics_for(&profile, load_wsmac_config(wsmac_config_path()).runtime_graphics), p.installer_online);
    } catch (const std::invalid_argument&) {
        fail("The macOS installer's path can't be used. Move it to a folder without quotes in its name."); return false;
    }
    int rc = reims(create_cmd, &create_output);
    if (rc != 0) {
        if (create_output.find("a VM named " + vm_ + " already exists") != std::string::npos)
            fail("A WSMac runtime with this name is already registered elsewhere. Save a diagnostic report so the existing runtime can be located safely.");
        else
            fail("macOS couldn't be prepared. Save a diagnostic report to check what went wrong, then try again.");
        return false;
    }
    {   // L-114: the route goes with the installer disk just attached; later steps read only this.
        const fs::path marker = fs::path(vm_dir_) / "wsm-installer-online";
        std::error_code ec;
        fs::remove(marker, ec);
        if (p.installer_online) {
            fs::create_directories(vm_dir_, ec);
            std::ofstream out(marker.string(), std::ios::binary);
            if (!(out << "online\n") || !out.flush()) { fail("Quince couldn't record the macOS installer type. Save a diagnostic report."); return false; }
        }
    }
    reims("set " + vm_ + " --env REIMS_VGPU_WINDOW=1");
    // Keep the entire 128 GiB qcow2 L2 metadata table (16 MiB) in RAM during installation so
    // macOS's ~200 GB of install I/O never thrashes the host filesystem with metadata seeks.
    apply_install_io_profile();
    return true;
}

// While macOS installs: keep the qcow2 L2 table in memory and let the host cache the writes
// without a flush for every fsync of the installer (each flush is a full disk cache flush:
// minutes of the 92 % step on SSDs, far more on hard disks). Install data is
// disposable: a host crash meanwhile means setup runs again, exactly as before. First boot
// (96 %) replaces these options with the runtime's own, which flush normally.
// The same start also attaches the setup stick (P3 R1): the installer-staging and disk-pick
// scripts on a read-only FAT drive, so Recovery copies them instead of having them typed (L-18).
// The stick holds only WSMac's own scripts, no secrets.
void Provisioner::apply_install_io_profile() {
    if (fs::exists(current().ready_marker()) || vm_running()) return;
    const std::string toml = read_all((fs::path(vm_dir_) / "vm.toml").string());
    if (toml.find("cap.sock") != std::string::npos) return;   // the runtime's own options
    const bool stage_stick = toml.find(kStageStickName) != std::string::npos;
    if (toml.find("wsmpayload") != std::string::npos && !stage_stick) return;   // first-boot setup's stick
    const bool stick_ok = make_stage_stick();
    if (toml.find("cache.no-flush=on") != std::string::npos && (stage_stick || !stick_ok)) return;
    reims(set_extra_args(VmPaths{root_, vm_}, ExtraArgs{true, stick_ok ? fs::path(stage_stick_dir()) : fs::path{}, {}}));
}

std::string Provisioner::stage_stick_dir() const { return (fs::path(root_) / "cache/tmp" / kStageStickName).string(); }

bool Provisioner::make_stage_stick() const {
    std::error_code ec;
    fs::create_directories(stage_stick_dir(), ec);
    for (const char* name : {"wsm-stage-installer.sh", "wsm-pick-disk.sh"}) {
        fs::copy_file(provision_script(name), fs::path(stage_stick_dir()) / name,
                      fs::copy_options::overwrite_existing, ec);
        if (ec) { log(std::string("setup stick: ") + name + " missing (" + ec.message() + ")"); return false; }
    }
    return true;
}

// The running VM was started with the stick (its vm.toml names it) and the stick has its files.
bool Provisioner::stage_stick_attached() const {
    std::error_code ec;
    return read_all((fs::path(vm_dir_) / "vm.toml").string()).find(kStageStickName) != std::string::npos &&
           fs::exists((fs::path(stage_stick_dir()) / "wsm-stage-installer.sh").string(), ec) && fs::exists((fs::path(stage_stick_dir()) / "wsm-pick-disk.sh").string(), ec);
}

// A command that leaves guest script <name> at /tmp/<name>: copied from the stick, or typed
// through recovery_script_transfer when the VM runs without it. "" when the script is missing.
// Both are checked in the guest against the host's CRC and length (security review L6); a stick
// copy against the exact bytes put on the stick.
std::string Provisioner::script_to_tmp(const std::string& name, bool stick) const {
    if (stick) {
        const std::string on_stick = read_all((fs::path(stage_stick_dir()) / name).string());
        return on_stick.empty() ? std::string() : stick_copy_command(name, "/Volumes", "/tmp/" + name, on_stick);
    }
    auto text = read_all(provision_script(name).string());
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text.empty() ? std::string() : recovery_script_transfer(text, "/tmp/" + name);
}

// `start`, falling back to the next GPU while QEMU refuses the VM's GPU (TD-52).
bool Provisioner::start_vm(std::string& out, std::string& gpu_err) const {
    return start_with_gpu_fallback(VmPaths{root_, vm_}, [this](const std::string& a, std::string* o) { return reims(a, o); },
                                   [this](const std::string& line) { log(line); }, out, gpu_err);
}

bool Provisioner::installer_online() const {
    std::error_code ec;
    return fs::exists(fs::path(vm_dir_) / "wsm-installer-online", ec);
}

int Provisioner::wait_s(int base_s) const {
    return static_cast<int>(scaled_timeout(std::chrono::seconds(base_s), drive_kind_, slow_).count());
}

bool Provisioner::step_boot_recovery(bool* setup_detected) {
    if (setup_detected) *setup_detected = false;
    set(ProvState::BootingRecovery, 42, "Starting the macOS installer");
    apply_install_io_profile();
    if (!vm_running()) {
        std::string out, gpu_err;
        if (!start_vm(out, gpu_err)) { fail(gpu_err.empty() ? start_failure(out, "The macOS installer didn't start.") : gpu_err); return false; }
    }
    // Recovery's desktop is a mostly-dark full-screen picture; wait until it has drawn and settled.
    // On a retry of an already-installed macOS, sshd can answer while the screen is still on the
    // Apple boot logo (< 2% lit); detect that here so retries never time out at 42%.
    const int boot_wait = recovery_boot_wait_s(drive_kind_, slow_);
    for (int t = 0; t < boot_wait; t += 5) {
        if (recover_paused_setup_vm()) {
            if (snapshot().state == ProvState::Failed) return false;
            pause_ms(5000); continue;
        }
        if (t > 0 && t % 15 == 0 && ssh_ok(5000, false)) break;
        double lit = screen_fraction_nonblack();
        if (lit > 0.02) { pause_ms(15000); break; }
        pause_ms(5000);
        if (t >= boot_wait - 5) { fail("The macOS installer didn't finish starting within " + std::to_string(boot_wait / 60) + " minutes."); return false; }
    }
    // If macOS is already installed on the disk, booting without Cmd+R lands on Setup Assistant
    // (e.g. Country) or the already-configured desktop/MiniBuddy (SSH reachable). Detect both
    // before open_recovery_terminal(), because sending Esc on Setup Assistant opens VoiceOver
    // Tutorial and makes Recovery Terminal retries fail.
    auto detect_installed_macos = [&](const char* phase) {
        if (ssh_ok(8000, false)) {
            log(std::string("booting recovery (") + phase + "): installed macOS account is already reachable; preserving disk and continuing sign-in");
            std::error_code ec;
            fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
            if (setup_detected) *setup_detected = true;
            return true;
        }
        std::vector<uint8_t> frame; int fw = 0, fh = 0;
        if (screen_dump(frame, fw, fh)) {
            const auto first = recognize_setup_assistant(frame.data(), fw, fh);
            if (first.step != SetupAssistantStep::Unknown) {
                pause_ms(2000);
                std::vector<uint8_t> confirm; int cw = 0, ch = 0;
                if (screen_dump(confirm, cw, ch) &&
                    recognize_setup_assistant(confirm.data(), cw, ch).step == first.step) {
                    log(std::string("booting recovery (") + phase + "): installed macOS Setup Assistant detected; preserving disk and continuing account setup");
                    std::error_code ec;
                    fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
                    if (setup_detected) *setup_detected = true;
                    return true;
                }
            }
        }
        return false;
    };
    if (detect_installed_macos("pre-terminal")) return true;
    if (!open_recovery_terminal()) {
        // An already-installed macOS can finish booting while Recovery Terminal retries run.
        if (detect_installed_macos("post-terminal")) return true;
        fail("Quince couldn't take control of the macOS installer.");
        return false;
    }
    return true;
}

bool Provisioner::step_install() {
    if (fs::exists((fs::path(vm_dir_) / "wsm-installed").string())) {   // never erase an installed macOS
        fail("macOS is already installed on this disk, and WSMac won't erase it. Save a diagnostic report.");
        return false;
    }
    auto dump = [this](std::vector<uint8_t>& p, int& w, int& h) { return screen_dump(p, w, h); };
    auto verdict = [this, &dump](int timeout, const char* step, const std::function<bool(int)>& tick) {
        const auto result = wait_verdict(this, dump, timeout, tick);
        log(std::string(step) + " verdict: " + (result == Verdict::Green ? "success" : result == Verdict::Red ? "command failed" : "no verdict before timeout"));
        if (result != Verdict::Green) {
            std::error_code ec;
            fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs/installer-error-screen.ppm").string(),
                          fs::copy_options::overwrite_existing, ec);
        }
        return result;
    };
    // Inspect structured diskutil data, not human-readable labels which vary across macOS
    // versions. The exact mount point and writable flag both have to match.
    const std::string pick_target =
        "V=; for c in '/Volumes/Macintosh HD' /Volumes/MacintoshHD; do "
        "I=$(diskutil info -plist \"$c\" 2>/dev/null) || continue; "
        "M=$(printf '%s' \"$I\" | plutil -extract MountPoint raw -o - - 2>/dev/null); "
        "W=$(printf '%s' \"$I\" | plutil -extract WritableVolume raw -o - - 2>/dev/null); "
        "[ \"$M\" = \"$c\" ] && [ \"$W\" = true ] && V=$c; done; [ -n \"$V\" ]";
    set(ProvState::PreparingDisk, 46, "Preparing the disk");
    // Scripts come from the setup stick when the VM has it; otherwise they are typed (P0 way).
    const bool stick = stage_stick_attached();
    log(stick ? "setup stick attached: Recovery copies the setup scripts from it"
              : "setup stick not attached to this start: typing the setup scripts");
    // The system disk is the one internal physical disk of exactly the VM disk's size that holds
    // neither OpenCore, the installer nor the stick (wsm-pick-disk.sh, TD-18); only its output is
    // erased. If "Macintosh HD" already has the Install app (an interrupted earlier run), keep it.
    const auto disk_size = qcow2_virtual_size((fs::path(vm_dir_) / "disk.qcow2").string());
    if (!disk_size) { fail("Quince couldn't read the size of the macOS disk. Save a diagnostic report."); return false; }
    const std::string pick_disk = script_to_tmp("wsm-pick-disk.sh", stick);
    if (pick_disk.empty()) { fail("The disk selection script is missing. Repair the WSMac installation."); return false; }
    if (!guest_shell(
        "if ( " + pick_target + " ); then true; "
        "elif [ -e '/Volumes/Macintosh HD' ] || [ -e /Volumes/MacintoshHD ]; then false; else\n" +
        pick_disk + " &&\nT=$(sh /tmp/wsm-pick-disk.sh " + std::to_string(*disk_size) + ") && [ -n \"$T\" ] && "
        "diskutil eraseDisk APFS 'Macintosh HD' GPT \"$T\"; fi", "/tmp/wsm-disk.log")) {
        fail("Quince couldn't send the disk preparation command. Save a diagnostic report."); return false;
    }
    if (verdict(wait_s(180), "disk preparation", nullptr) != Verdict::Green) { fail("The disk for macOS couldn't be prepared."); return false; }

    // Resolve the verified target: a mounted, writable volume (never a bare directory on the
    // read-only Recovery root, which is what made the old script fail with //Install.XXXX).
    if (!guest_shell(pick_target)) { fail("Quince couldn't check the prepared disk. Save a diagnostic report."); return false; }
    if (verdict(60 * slow_, "disk selection", nullptr) != Verdict::Green) { fail("The prepared disk wasn't available to the installer."); return false; }

    const bool online = installer_online();
    char about[64];
    snprintf(about, sizeof(about), "About %.0f GB, inside the macOS installer",
             static_cast<double>(macos_profile(setup_macos())->download_bytes) / 1e9);
    if (online) set(ProvState::CopyingInstaller, 50, "Downloading macOS from Apple", about);
    else set(ProvState::CopyingInstaller, 50, "Copying the installer", "This takes a few minutes");
    const std::string stage_script = script_to_tmp("wsm-stage-installer.sh", stick);
    if (stage_script.empty()) { fail("The installer preparation script is missing. Repair the WSMac installation."); return false; }
    if (!guest_shell("(\n" + pick_target + " &&\n" + stage_script +
                " &&\n" + stage_installer_command(online) + "\n) > /tmp/wsm-copy.log 2>&1",
                "/tmp/wsm-copy.log")) {
        fail("Quince couldn't send the installer copy command. Save a diagnostic report."); return false;
    }
    // Stall watchdog (TD-15): the guest's disk I/O must keep moving; a copy that stopped fails in
    // minutes instead of waiting out the 2 h cap. No I/O counter at all never counts as a stall.
    const auto stall_after = scaled_timeout(std::chrono::seconds(600), drive_kind_, slow_);
    ProgressWatch watch(stall_after);
    bool stalled = false;
    const auto copy = verdict(wait_s(7200), "installer copy", [&](int t) {
        {
            std::lock_guard<std::mutex> l(mu_); snap_.percent = 50 + std::min(7.0, t / 60.0);
            if (!online) snap_.detail = "Preparing the local installer; " + std::to_string(t / 60) + " min elapsed. Your downloaded installer is kept.";
        }
        std::string reply;
        if (wsm::core::QmpUnixClient(qmp_sock()).execute("{\"execute\":\"query-blockstats\"}", reply, 3000))
            if (const auto io = blockstats_io_bytes(reply)) watch.update(*io, std::chrono::steady_clock::now());
        stalled = watch.stalled(std::chrono::steady_clock::now());
        return !stalled;
    });
    if (stalled) {
        std::error_code ec;
        fs::create_directories((fs::path(root_) / "logs").string(), ec);
        fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs/last-recovery-screen.ppm").string(),
                      fs::copy_options::overwrite_existing, ec);
        fail("Copying the macOS installer made no progress for " + std::to_string(stall_after.count() / 60) +
             " minutes. Close other heavy programs and press Try again. Your downloaded installer is kept.");
        return false;
    }
    if (copy != Verdict::Green) {
        fail(online ? "Recovery's macOS installer couldn't be prepared." : "The macOS installer couldn't be copied to the disk.");
        return false;
    }

    // License acceptance was given explicitly by the user in the setup wizard (recorded in
    // runtime/config/license-acceptance.json) before begin() could be called.
    set(ProvState::Installing, 58, "Installing macOS", "Your PC can be used normally meanwhile");
    // The stage script names the app it verified (on the target, or on the installer disk
    // when nothing had to be copied); an older script leaves only the target's app.
    // startosinstall restarts the VM when it succeeds. If it refuses the no-copy app on the
    // installer disk, stage the normal copy onto the target and run that one. The online route
    // has no copy: its failure (no network, say) stays the failure.
    const std::string copy_fallback = online ? std::string("false") :
        "{ case \"$A\" in \"$V\"/*) false;; esac && echo 'No-copy installer refused; copying it' && "
        "WSM_STAGE_COPY=1 " + stage_installer_command(false) + " && A=$(cat /tmp/wsm-installer-app) && "
        "\"$A/Contents/Resources/startosinstall\" --agreetolicense --volume \"$V\"; }";
    if (!guest_shell(pick_target + " && A=$(cat /tmp/wsm-installer-app 2>/dev/null); "
                "[ -x \"$A/Contents/Resources/startosinstall\" ] || A=$(ls -d \"$V\"/Applications/Install\\ macOS*.app | head -1); "
                "[ -n \"$A\" ] && { \"$A/Contents/Resources/startosinstall\" --agreetolicense --volume \"$V\" || " +
                copy_fallback + "; } > /tmp/wsm-install.log 2>&1",
                "/tmp/wsm-install.log")) {
        fail("Quince couldn't start the macOS installation command. Save a diagnostic report."); return false;
    }
    std::ofstream((fs::path(vm_dir_) / "wsm-installing").string(), std::ios::binary) << "startosinstall launched\n";
    return true;
}

bool Provisioner::step_wait_first_boot() {
    // startosinstall prepares, then restarts into the installer, which restarts several more
    // times. Progress is tracked by the disk's growth; completion is the first macOS boot that
    // stays up with the disk quiet.
    // On a resumed install the disk may already hold most or all of macOS (> 20 GiB). Anchor
    // growth to at most the ~20 GiB post-copy baseline so progress does not stay pinned at 58%.
    constexpr uint64_t kPostCopyBaseline = 20ull * 1024 * 1024 * 1024;
    const uint64_t start = std::min(disk_bytes(), kPostCopyBaseline);
    const auto began = std::chrono::steady_clock::now();
    int last_detail_minute = -1;
    int last_wake = -60;
    bool first_poll = true;
    bool saw_dark = false;          // a restart (dark boot screen) happened since the install began
    int card_since = -1;            // a Setup Assistant card has been on screen since
    int quiet_since = -1;           // the disk image has not grown since
    uint64_t last_size = disk_bytes();   // base of the quiet window (disk_still_quiet)
    int last_trace_slot = -1;
    int dark_since = -1;            // the screen has stayed dark (< 5 % lit) since
    // A retry that finds macOS already fully written needs no long wait to tell a black first
    // boot from a running install: 10 minutes instead of 45.
    const uint64_t written = fully_written_bytes(*macos_profile(setup_macos()));   // Tahoe: 36 GB (L-312)
    const int dark_limit = (disk_bytes() >= written ? 10 * 60 : 45 * 60) * slow_;
    uint64_t dark_size = 0;         // disk size when it went dark
    // L-114: the online installer downloads macOS inside startosinstall first (then ~12 min of quiet
    // validation under a lit Terminal, which no rule below treats as a stall).
    const bool online = installer_online();
    const int cap = wait_s(install_wait_cap_s(online, macos_profile(setup_macos())->download_bytes));
    for (int t = 0; t < cap;) {
        if (!first_poll) {
            const int interval = t < 180 ? 5 : 10;
            pause_ms(interval * 1000);
        }
        first_poll = false;
        t = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - began).count());
        if (t / 60 != last_detail_minute) {
            last_detail_minute = t / 60;
            std::lock_guard<std::mutex> l(mu_);
            snap_.detail = std::string(online ? "macOS downloads from Apple, then installs and may restart several times. "
                                              : "macOS is installing and may restart several times. ") +
                           "Waiting for initial setup; " + std::to_string(t / 60) + " min elapsed.";
        }
        if (!vm_running()) {  // the guest powered off rather than restarting: start it again
            log("runtime stopped during install; starting it again");
            reims("start " + vm_);
            continue;
        }
        if (recover_paused_setup_vm()) {
            if (snapshot().state == ProvState::Failed) return false;
            continue;
        }
        if (out_of_space(2ull * 1000 * 1000 * 1000)) return false;
        // Recognize a stable first-boot Setup Assistant screen before the Recovery error-color
        // heuristic. Country/Welcome screens can contain enough red pixels to look like the
        // synthetic failure verdict; a confirmed known setup screen is stronger evidence.
        std::vector<uint8_t> frame; int frame_w = 0, frame_h = 0;
        const bool captured = screen_dump(frame, frame_w, frame_h);
        const auto setup_screen = captured ? recognize_setup_assistant(frame.data(), frame_w, frame_h) : SetupAssistantAction{};
        if (captured) {
            const uint64_t size_now = disk_bytes();
            if (!disk_still_quiet(last_size, size_now)) { last_size = size_now; quiet_since = -1; }
            else if (quiet_since < 0) quiet_since = t;
            size_t lit = 0, total = 0;
            for (size_t i = 0; i + 2 < frame.size(); i += 3 * 97) { ++total; if (frame[i] + frame[i + 1] + frame[i + 2] > 60) ++lit; }
            if (total && lit * 20 < total) saw_dark = true;          // < 5 % lit: boot or install screen
            // A first boot that never shows a picture: on some AMD PCs the installed macOS ran
            // (the disk kept changing) with a black screen for hours, so Setup Assistant was never
            // recognised and setup sat at 74-92 %. Recovery's screen works there. Once macOS is
            // fully written (`written`, Tahoe 36 GB) and the screen has stayed dark for 45 minutes with the disk
            // barely growing, continue with the account setup from Recovery; SSH proves the result.
            const bool dark_now = total && lit * 20 < total;
            if (!dark_now) dark_since = -1;
            else if (dark_since < 0) { dark_since = t; dark_size = size_now; }
            if (dark_now && t - dark_since >= dark_limit && size_now >= written &&
                size_now < dark_size + 100000000ull) {
                log("first boot shows no picture for " + std::to_string(dark_limit / 60) + " min with macOS written (" + std::to_string(size_now / 1000000000ull) +
                    " GB); continuing with account setup from Recovery");
                std::error_code ec;
                fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
                return true;
            }
            // Every 5 minutes, what the install is doing: the 92 % reports only ever had "took
            // longer than 4 hours", with no way to tell a slow install from a guest that stopped.
            if (t / 300 != last_trace_slot) {
                last_trace_slot = t / 300;
                char line[200];
                snprintf(line, sizeof(line), "install trace: %d min, disk %.1f GB, unchanged %d min, screen %d%% lit, %s",
                         t / 60, static_cast<double>(size_now) / 1e9, quiet_since >= 0 ? (t - quiet_since) / 60 : 0,
                         total ? static_cast<int>(lit * 100 / total) : 0,
                         setup_screen.step != SetupAssistantStep::Unknown ? "setup screen" : (saw_dark ? "restarted" : "no restart yet"));
                log(line);
            }
            const bool card = setup_screen.step == SetupAssistantStep::Unknown &&
                              setup_assistant_card_visible(frame.data(), frame_w, frame_h, macos_profile(setup_macos())->setup_assistant_templates ? 246 : kGreyCardLevel);
            if (!card) card_since = -1;
            else if (card_since < 0) card_since = t;
            if (card && saw_dark && t >= 8 * 60 * slow_ && t - card_since >= 90 * slow_ && quiet_since >= 0 && t - quiet_since >= 120 * slow_) {
                log("macOS initial setup detected (unrecognised Setup Assistant screen, disk quiet); starting WSMac account setup");
                std::error_code ec;
                fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
                return true;
            }
        }
        if (captured && setup_screen.step != SetupAssistantStep::Unknown) {
            pause_ms(2000);
            std::vector<uint8_t> confirmation; int cw = 0, ch = 0;
            if (screen_dump(confirmation, cw, ch) &&
                recognize_setup_assistant(confirmation.data(), cw, ch).step == setup_screen.step) {
                log("macOS initial setup detected; starting WSMac account setup");
                std::error_code ec;
                fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
                return true;
            }
        }
        // Recovery paints a red verdict when startosinstall fails. A lit red screen is not a
        // successful first boot; keep the screen for diagnostics and stop instead of claiming 95%.
        const auto screen_verdict = captured ? read_verdict(frame, frame_w, frame_h) : Verdict::None;
        if (captured && screen_verdict == Verdict::None) {
            std::error_code ec;
            fs::create_directories((fs::path(root_) / "logs").string(), ec);
            fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs/last-installer-screen.ppm").string(),
                          fs::copy_options::overwrite_existing, ec);
        }
        if (captured && screen_verdict == Verdict::Red) {
            std::error_code ec;
            fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
            fs::create_directories((fs::path(root_) / "logs").string(), ec);
            fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs/installer-error-screen.ppm").string(),
                          fs::copy_options::overwrite_existing, ec);
            fail(online ? "Downloading or installing macOS from Apple failed before first boot. Check the network connection, then press Try again."
                        : "The macOS installer reported an error before first boot. Save a diagnostic report.");
            return false;
        }
        uint64_t now = disk_bytes();
        const uint64_t grown_bytes = now > start ? now - start : 0;
        {
            std::lock_guard<std::mutex> l(mu_);
            snap_.percent = std::max(snap_.percent, install_wait_percent(grown_bytes));
        }
        // A quiet qcow2 may still be actively written within already allocated blocks. Recovery
        // Terminal remaining on screen means startosinstall has not reached first boot yet.
        // File size and a lit screen do not prove installation has completed. Wake a sleeping
        // display and wait for a positively recognised initial setup screen instead.
        if (captured && t - last_wake >= 60 && screen_fraction_nonblack() <= 0.05) {
            last_wake = t;
            // Some Tahoe screens ignore Shift alone while asleep. Move the pointer without
            // clicking anything, then wake the keyboard, as confirmed in issue #42.
            wsm::core::QmpUnixClient q(qmp_sock());
            std::string response;
            q.execute("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":["
                      "{\"type\":\"abs\",\"data\":{\"axis\":\"x\",\"value\":1000}},"
                      "{\"type\":\"abs\",\"data\":{\"axis\":\"y\",\"value\":1000}}]}}", response);
            q.send_key_qcode("shift");
        }
    }
    fail("Installing macOS took longer than " + std::to_string(cap / 3600) + " hours and was stopped." + wsm::runtime::nested_vm_note());
    return false;
}

// ---------------------------------------------------------------- first-boot setup
//
// After the install, macOS would stop at Setup Assistant with no account WSM can use. The
// fix runs offline, from the installed disk's own Recovery (no installer image needed, so it
// also works after the installer was cleaned up):
//   payload folder on the host -> QEMU virtual FAT USB stick "WSMPAYLOAD"
//   reboot holding Cmd+R (tapped: OpenCore's KeySupport forgets keys that don't repeat)
//   Terminal via Shift+Cmd+T -> sh wsm-offline-setup.sh -> green/red verdict
//   normal boot -> auto-login -> SSH with the new key proves it.

namespace {

// Runs argv[0] (an absolute path) with stdio on /dev/null; its exit code, or -1 when it can't start
// or runs past timeout_ms (it is killed then).
int run_quiet(const std::vector<std::string>& argv, uint32_t timeout_ms) {
    SpawnOptions o;
    o.unset_env = kHeadlessUnsetEnv;
    const int null_fd = wsm::core::secret_detail::open_retry("/dev/null", O_RDWR | O_CLOEXEC);
    if (null_fd < 0) return -1;
    o.stdio = {-1, null_fd, null_fd};
    const pid_t pid = spawn_owned(argv, o);
    close(null_fd);
    if (pid < 0) return -1;
    const auto rc = wait_owned(pid, std::chrono::milliseconds(timeout_ms));
    if (!rc) { kill_owned(pid, std::chrono::milliseconds(500)); return -1; }
    return *rc;
}

// Writes a payload file 0600 (never through a symlink), whatever the umask.
bool write_private_file(const fs::path& file, const std::string& data) {
    const int fd = wsm::core::secret_detail::open_retry(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = fchmod(fd, 0600) == 0;
    for (size_t done = 0; ok && done < data.size();) {
        const ssize_t n = write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false; else done += static_cast<size_t>(n);
    }
    return close(fd) == 0 && ok;
}

std::string read_all(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// /etc/kcpassword: the auto-login password, NUL-terminated, padded to 12 bytes, XORed with
// Apple's fixed key.
std::string kcpassword(const std::string& pw) {
    static const unsigned char key[] = {0x7D, 0x89, 0x52, 0x23, 0xD2, 0xBC, 0xDD, 0xEA, 0xA3, 0xB9, 0x1F};
    std::string b = pw + '\0';
    while (b.size() % 12) b.push_back('\0');
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<char>(static_cast<unsigned char>(b[i]) ^ key[i % sizeof(key)]);
    return b;
}

} // namespace

bool Provisioner::make_payload(const std::string& dir, std::string& err) {
    if (!ssh_tools_available()) { err = ssh_tools_missing_message(); return false; }
    const fs::path guest = current().guest_dir();
    const fs::path key = guest / "id_ed25519", pwfile = guest / "password";
    std::error_code ec;
    if (!wsm::core::ensure_private_dir(guest)) { err = "Quince couldn't create its private runtime folder."; return false; }
    // The runtime's SSH key: made once, on this PC, never shipped. (No E3 ssh options apply to key generation.)
    if (!fs::exists(key, ec)) {
        const int rc = run_quiet({system_tool("ssh-keygen"), "-q", "-t", "ed25519", "-N", "", "-C", "wsm-runtime", "-f", key.string()}, 60000);
        if (rc != 0 || !fs::exists(key.string() + ".pub", ec)) { err = "OpenSSH's ssh-keygen (/usr/bin/ssh-keygen) isn't available."; return false; }
    }
    // OpenSSH refuses a private key other accounts can read.
    if (ssh_private_key_path(current()).empty()) { err = "Quince couldn't protect its private SSH key."; return false; }
    // The runtime account's password (only for auto-login; WSM itself logs in with the key).
    // Kept in a 0600 file (TD-10, E2); the payload below must hold it in plain text for Recovery.
    const auto stored_pw = wsm::core::read_secret_file(pwfile, wsm::core::SecretPolicy::Tighten);
    if (!stored_pw && fs::exists(fs::symlink_status(pwfile, ec))) { err = "Quince can't read the saved runtime password on this account."; return false; }
    std::string pw = stored_pw.value_or("");
    while (!pw.empty() && (pw.back() == '\n' || pw.back() == '\r' || pw.back() == ' ')) pw.pop_back();
    const bool new_pw = pw.empty();
    if (new_pw) {
        static const char cs[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
        std::random_device rd;   // libstdc++: getrandom/rdrand, a CSPRNG
        for (int i = 0; i < 20; ++i) pw.push_back(cs[rd() % (sizeof(cs) - 1)]);
        if (!wsm::core::write_secret_file(pwfile, pw)) { err = "Quince couldn't save the runtime password."; return false; }
    }
    // Plain text for Recovery, so private: a 0700 folder of 0600 files, removed after first boot.
    fs::remove_all(dir, ec);
    const fs::path d = dir;
    const std::string script = read_all(provision_script("wsm-offline-setup.sh").string());
    if (script.empty()) { err = "WSMac's setup files are missing. Reinstall WSMac."; return false; }
    // L-320: made now for an account that may already exist (an import's repair): the Recovery
    // script then keeps that account's password and kcpassword, and adopt_account_password()
    // reads it back after sign-in.
    payload_new_password_ = new_pw;
    if (!wsm::core::ensure_private_dir(d) || !write_private_file(d / "authorized_keys", read_all(key.string() + ".pub")) ||
        !wsm::core::write_secret_file(d / "password", pw) || !write_private_file(d / "kcpassword", kcpassword(pw)) ||
        (new_pw && !write_private_file(d / "password-new", "1")) || !write_private_file(d / "wsm-offline-setup.sh", script)) {
        err = "Quince couldn't write its setup files. Check that the Quince data folder is writable.";
        return false;
    }
    return true;
}

// While setup drives the runtime, nothing else may start it (RuntimeHost checks this file).
Provisioner::SetupLock::SetupLock(const std::filesystem::path& path) : path_(path.string()) {
    std::error_code ec;
    fs::create_directories(fs::path(path_).parent_path(), ec);
    std::ofstream(path_) << "setup\n";
}
Provisioner::SetupLock::~SetupLock() { std::error_code ec; fs::remove(path_, ec); }

// Power off, wait until that QEMU is really gone (it holds the SSH port and the disk for a
// moment after the stop), then start; a start that fails is retried.
bool Provisioner::restart_vm() {
    reims("stop " + vm_ + " --force");
    for (int i = 0; i < 30 && vm_running(); ++i) pause_ms(1000);
    pause_ms(3000);
    for (int t = 0; t < 4; ++t) {
        if (reims("start " + vm_) == 0) return true;
        log("start failed, retrying");
        reims("stop " + vm_ + " --force");
        pause_ms(5000);
    }
    return false;
}

bool Provisioner::boot_into_recovery() {
    wsm::core::QmpUnixClient q(qmp_sock());
    auto key_events = [&](bool down, std::initializer_list<const char*> keys) {
        std::string ev;
        for (const char* k : keys)
            ev += std::string(ev.empty() ? "" : ",") + "{\"type\":\"key\",\"data\":{\"down\":" + (down ? "true" : "false") +
                  ",\"key\":{\"type\":\"qcode\",\"data\":\"" + k + "\"}}}";
        std::string r;
        return q.execute("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[" + ev + "]}}", r, 1000);
    };
    auto dump = [this](std::vector<uint8_t>& p, int& w, int& h) { return screen_dump(p, w, h); };
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!restart_vm()) return false;
        // QEMU's socket is up within a second; hold Cmd+R through OpenCore's start (25 s).
        // OpenCore reads the keys once, and with KeySupport it only sees a key that is new or
        // repeating within KeyForgetThreshold (50 ms). Taps were visible ~50 ms per cycle and
        // missed (L-19); a held key is repeated by the firmware's USB driver. The down events
        // are re-sent because the firmware's USB reset clears QEMU's key state; QEMU ignores a
        // repeated down of a key it already holds.
        for (int i = 0; i < 50; ++i) { std::string r; if (q.execute("{\"execute\":\"query-status\"}", r, 500)) break; pause_ms(200); }
        int sent = 0, failed = 0;
        auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(25)) {
            ++sent;
            if (!key_events(true, {"meta_l", "r"})) ++failed;
            pause_ms(100);
        }
        if (!key_events(false, {"r", "meta_l"})) ++failed;
        log("Cmd+R held: " + std::to_string(sent) + " key events, " + std::to_string(failed) + " failed");
        // Recovery takes ~60-100 s. Wait until the screen is lit and has stopped changing (the
        // boot progress bar moves; Recovery's options window sits still), then open Terminal by
        // its shortcut. Nothing is typed until a window has visibly appeared, so keystrokes can
        // never land in Recovery's options window (Enter there would start a restore flow).
        auto signature = [&](uint64_t& sig) {
            std::vector<uint8_t> px; int w = 0, h = 0;
            if (!screen_dump(px, w, h)) return false;
            uint64_t s = 1469598103934665603ull; size_t lit = 0, n = 0;
            std::vector<bool> seen(4096, false);
            int colours = 0;
            for (int y = 0; y < h; y += 8)
                for (int x = 0; x < w; x += 8, ++n) {
                    const uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 3];
                    s = (s ^ (p[0] >> 3) ^ ((p[1] >> 3) << 5) ^ ((p[2] >> 3) << 10)) * 1099511628211ull;
                    if (p[0] + p[1] + p[2] > 60) ++lit;
                    int q = (p[0] >> 4) << 8 | (p[1] >> 4) << 4 | (p[2] >> 4);
                    if (!seen[q]) { seen[q] = true; ++colours; }
                }
            // 0 = not a UI yet: mostly black (Apple logo), or a plain screen (the firmware's grey
            // one right after the Cmd+R start). Recovery has a gradient, a window and icons.
            sig = (n && lit * 20 > n && colours >= 24) ? s : 0;
            return true;
        };
        uint64_t prev = 0;
        int settled = 0;
        bool opened = false;
        for (int t = 0; t < wait_s(300) && !opened; t += 5) {
            pause_ms(5000);
            uint64_t sig = 0;
            bool got = signature(sig);
            log("recovery wait " + std::to_string(t) + " s: " + (!got ? "no screen" : sig == 0 ? "not a UI yet" : "UI") +
                ", still " + std::to_string(sig != 0 && sig == prev ? settled + 1 : 0));
            if (!got || sig == 0) { settled = 0; prev = 0; continue; }
            settled = (sig == prev) ? settled + 1 : 0;
            prev = sig;
            if (settled < 3) continue;                           // unchanged for 15 s
            // Type only into Recovery. On Setup Assistant, Esc starts the VoiceOver tutorial;
            // normal macOS there means Cmd+R was missed, so restart instead of typing.
            std::vector<uint8_t> px; int w = 0, h = 0;
            if (!screen_dump(px, w, h)) { settled = 0; prev = 0; continue; }
            if (recognize_setup_assistant(px.data(), w, h).step != SetupAssistantStep::Unknown ||
                setup_assistant_card_visible(px.data(), w, h, macos_profile(setup_macos())->setup_assistant_templates ? 246 : kGreyCardLevel)) {
                log("normal macOS started instead of Recovery (Setup Assistant on screen); restarting");
                break;
            }
            if (!recovery_screen_visible(px.data(), w, h)) {
                log("settled screen is not Recovery; not typing");
                settled = 0; prev = 0;
                continue;
            }
            for (int tries = 0; tries < 3 && !opened; ++tries) {
                uint64_t before = sig, after = 0;
                q.send_key_qcode("esc");
                pause_ms(800);
                if (!q.send_key_combo({"shift", "meta_l", "t"}, 100)) log("couldn't send Recovery Terminal shortcut");
                pause_ms(6000);
                signature(after);
                bool term = terminal_visible(px);
                log(std::string("terminal shortcut: screen ") + (after != before ? "changed" : "unchanged") + ", terminal " + (term ? "seen" : "not seen"));
                if (terminal_shortcut_worked(before, after, term)) opened = true;
                else save_recovery_evidence("Terminal shortcut not confirmed", "terminal-not-seen");
            }
            if (!opened) { settled = 0; prev = 0; }
        }
        if (opened) {
            pause_ms(3000);   // let Terminal finish opening before typing
            // Only Recovery has the payload stick next to a writable Data volume; normal macOS
            // has no root Terminal here at all, so this can't succeed by accident.
            guest_shell(stick_find_command("wsm-offline-setup.sh", "/Volumes"));
            if (wait_verdict(this, dump, 60, nullptr) == Verdict::Green) return true;
        }
        log("Recovery Terminal not confirmed (attempt " + std::to_string(attempt + 1) + ")");
    }
    return false;
}

// Setup Assistant came back although offline setup marked it done (seen on Tahoe: Country,
// account and FileVault screens at first boot, then a 20-minute timeout). WSM's key and sudo
// already work at that point, so finish it from inside: the setup markers and MDM-style skip
// keys again, then end Setup Assistant and restart loginwindow, which auto-logs in.
bool Provisioner::skip_setup_assistant_via_ssh() const {
    const std::string script =
        "D=/private/var/db; S=$D/ConfigurationProfiles/Settings\n"
        "touch $D/.AppleSetupDone $D/.AppleDiagnosticsSetupDone; chown root:wheel $D/.AppleSetupDone; chmod 644 $D/.AppleSetupDone\n"
        "rm -f $D/.AppleSetupTermsOfService $D/.AppleSetupResume\n"
        "mkdir -p $S; touch $S/.cloudConfigProfileInstalled $S/.cloudConfigRecordNotFound\n"
        "rm -f $S/.cloudConfigHasActivationRecord $S/.cloudConfigRecordFound\n"
        "defaults write /Library/Preferences/com.apple.loginwindow autoLoginUser wsm\n"
        "chmod 644 /Library/Preferences/com.apple.loginwindow.plist\n"
        "touch /Users/wsm/.skipbuddy; chown wsm:staff /Users/wsm/.skipbuddy\n"
        "pkill -x 'Setup Assistant'; pkill -x SetupAssistantSpringboard; sleep 2\n"
        "launchctl kickstart -k system/com.apple.loginwindow 2>/dev/null || pkill -x loginwindow\n"
        "exit 0\n";
    return guest_run("printf %s " + guest_command_base64(script) + " | base64 -D | sudo -n /bin/sh", 30000) == 0;
}

// guest_exec (E3: hardened options, pinned host key) on the port of the VM setup drives, which a
// repair's test copy has its own of.
int Provisioner::guest_run(const std::string& remote, uint32_t timeout_ms, std::string* out) const {
    GuestSsh g = guest_ssh_for_root(root_);
    if (g.ssh_exe.empty() || g.key.empty()) return -1;
    g.port = runtime_ssh_port(root_, vm_);
    return guest_exec(g, remote, timeout_ms, out);
}

bool Provisioner::request_guest_restart() const {
    return guest_run("sudo -n /sbin/shutdown -r now", 15000) == 0;
}

bool Provisioner::ssh_ok(uint32_t timeout_ms, bool require_desktop) const {
    // sshd answers before anyone is signed in: ready means WSM's account owns the desktop
    // (auto-login got past any first-run screen) and sudo needs no password.
    std::string remote = "sudo -n true";
    if (require_desktop) remote += " && [ \"$(stat -f %Su /dev/console)\" = wsm ] && "
                                   "pgrep -x Finder >/dev/null && ! pgrep -x 'Setup Assistant' >/dev/null && "
                                   "! pgrep -x SetupAssistantSpringboard >/dev/null";
    return guest_run(remote, timeout_ms) == 0;
}

bool Provisioner::ssh_signin_status(uint32_t timeout_ms, std::string& summary) const {
    const int rc = guest_run("sudo -n true && echo console=$(stat -f %Su /dev/console) "
                             "finder=$(pgrep -x Finder | wc -l | tr -d ' ') "
                             "sa=$(pgrep -x 'Setup Assistant' | wc -l | tr -d ' ') "
                             "sb=$(pgrep -x SetupAssistantSpringboard | wc -l | tr -d ' ') "
                             "uau=$(pgrep -x UserAccountUpdater | wc -l | tr -d ' ')", timeout_ms, &summary);
    if (summary.size() > 512) summary.resize(512);   // as before: a short status line
    while (!summary.empty() && (summary.back() == '\r' || summary.back() == '\n' || summary.back() == ' ')) summary.pop_back();
    return rc == 0;
}

// L-320: a repaired import keeps its account's password (Recovery cannot change it without the
// old one); the password WSMac made is replaced by the one macOS signs in with automatically.
void Provisioner::adopt_account_password() {
    std::string od;
    const std::string pw = guest_run("sudo -n /usr/bin/od -An -v -tx1 /private/etc/kcpassword", 30000, &od) != 0
        ? std::string() : kc_password_from_od(od);
    if (pw.empty()) { log("runtime password: the account's automatic-login password could not be read; WSMac's stays saved"); return; }
    if (!wsm::core::write_secret_file(current().guest_dir() / "password", pw))
        log("runtime password: the account's password could not be saved");
    else
        log("runtime password: saved the account's own password (it signs in automatically with it)");
}

// Only act on an exactly recognised setup screen, never an arbitrary blue button.
bool Provisioner::click_blue_button(int* clicked_step) {
    // The templates are Tahoe's screens; on another macOS a match would click Tahoe coordinates.
    if (!macos_profile(setup_macos())->setup_assistant_templates) return false;
    std::vector<uint8_t> px; int w = 0, h = 0;
    if (!screen_dump(px, w, h)) return false;
    const auto first = recognize_setup_assistant(px.data(), w, h);
    if (!setup_action_clickable(first.step)) return false;
    pause_ms(500);
    if (!screen_dump(px, w, h)) return false;
    const auto second = recognize_setup_assistant(px.data(), w, h);
    if (second.step != first.step || std::abs(second.x - first.x) > 128 || std::abs(second.y - first.y) > 128) return false;
    log("handling a recognised first-sign-in setup screen (step " + std::to_string(static_cast<int>(first.step)) + ")");
    if (clicked_step) *clicked_step = static_cast<int>(first.step);
    return wsm::core::QmpUnixClient(qmp_sock()).send_mouse_click(first.x, first.y);
}

bool Provisioner::step_first_boot_setup() {
    set(ProvState::FirstBoot, 93, "Setting up macOS for Quince", "Creating the runtime's account");
    // macOS is on the disk from here on: a retry must never prepare or install the disk again,
    // whatever screen the runtime shows (L-19).
    std::ofstream((fs::path(vm_dir_) / "wsm-installed").string(), std::ios::binary) << "macOS installed\n";
    if (ssh_ok(30000)) { log("first-boot setup: already reachable"); return true; }
    if (ssh_ok(10000, false)) {
        log("first-boot setup: account and key already work; resuming desktop setup without Recovery");
        return wait_for_first_sign_in();
    }
    const std::string dir = (fs::path(root_) / "cache/tmp/wsm-payload").string();
    const SetupPayloadGuard payload_guard(dir);   // removed on every exit, cancel included
    std::string err;
    if (!make_payload(dir, err)) { fail(err); return false; }

    // The payload as a read-only FAT stick, only for this boot.
    // macOS is at the read-only Setup Assistant Country screen, which ignores ACPI shutdown;
    // force-stopping here avoids a 90 s ACPI timeout before Recovery starts.
    reims("stop " + vm_ + " --force");
    if (reims(set_extra_args(VmPaths{root_, vm_}, ExtraArgs{false, fs::path(dir), {}})) != 0) {
        fail("Quince couldn't attach its setup files to Recovery. Save a diagnostic report.");
        return false;
    }
    bool ok = boot_into_recovery();
    if (ok) {
        set(ProvState::FirstBoot, 95, "Setting up macOS for Quince", "Account, sign-in and remote access");
        auto dump = [this](std::vector<uint8_t>& p, int& w, int& h) {
            if (!screen_dump(p, w, h)) return false;
            if (read_verdict(p, w, h) == Verdict::None) {
                std::error_code ec;
                fs::create_directories((fs::path(root_) / "logs").string(), ec);
                fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs/last-account-screen.ppm").string(),
                              fs::copy_options::overwrite_existing, ec);
            }
            return true;
        };
        ok = guest_shell(stick_find_command("wsm-offline-setup.sh", "/Volumes") + " && P=$(dirname \"$S\") && "
                         "{ sh \"$P/wsm-offline-setup.sh\" \"$P\" > /tmp/wsm-offline.log 2>&1 || "
                         "{ tail -n 16 /tmp/wsm-offline.log; sleep 15; false; }; }") &&
             wait_verdict(this, dump, wait_s(300), nullptr) == Verdict::Green;
        if (!ok) err = "macOS couldn't be set up for Quince.";
    } else {
        err = "Quince couldn't start macOS's recovery system to finish the setup.";
    }
    // Shut Recovery down from the inside, so what the script wrote is on the disk (a forced
    // power-off right after it lost the new key and auto-login), then a normal start without
    // the stick (RuntimeHost adds WSM's own options later).
    if (ok) {
        // macOS's sync only queues the writes; give them time, then let QEMU flush its image
        // (stop) and exit cleanly (quit). Killing QEMU loses the qcow2 index entries it still
        // holds in memory, and with them everything the script wrote.
        guest_shell("sync; sync");
        pause_ms(10000);
        wsm::core::QmpUnixClient q(qmp_sock());
        std::string r;
        q.execute("{\"execute\":\"stop\"}", r, 30000);
        q.execute("{\"execute\":\"quit\"}", r, 30000);
        for (int i = 0; i < 60 && vm_running(); ++i) pause_ms(1000);
    }
    reims("stop " + vm_ + " --force");   // only if it's somehow still there
    // Enable the fast runtime QEMU options immediately before 96% first boot (VNC frame push,
    // 32 MiB qcow2 L2 cache, detect-zeroes, and dedicated input/capture QMP sockets) so apps
    // launch with low latency the instant setup finishes without requiring an extra restart.
    {
        const std::string sockets = runtime_socket_dir(root_);
        if (!sockets.empty()) reims(set_extra_args(VmPaths{root_, vm_}, ExtraArgs{false, {}, sockets}));
    }
    std::error_code ec;
    fs::remove_all(dir, ec);   // holds the password in clear text; the guard covers the other exits
    if (!ok) { fail(err); return false; }

    set(ProvState::FirstBoot, 96, "Starting macOS", "First sign-in");
    // The SSH forward is present only when networking is enabled at the next boot.
    if (reims("set " + vm_ + " --network true") != 0) {
        fail("Quince couldn't enable the macOS runtime's network for first sign-in.");
        return false;
    }
    if (reims("set " + vm_ + " --audio true") != 0) {
        fail("Quince couldn't enable audio for the macOS runtime.");
        return false;
    }
    if (!restart_vm()) { fail("macOS didn't start after setup."); return false; }
    return wait_for_first_sign_in();
}

bool Provisioner::wait_for_first_sign_in() {
    set(ProvState::FirstBoot, 96, "Starting macOS", "Finishing first sign-in");
    // Signed in when WSM's key works (and sudo needs no password). Apple's first-run screen may
    // still want one "Get Started" click; press it when it shows.
    const auto start = std::chrono::steady_clock::now();
    int last_click = 0;
    int last_diag_frame = -30;
    int last_diag_log = -60;
    int last_ssh_probe = -15;
    int last_wake = -60;
    int welcome_since = -1;
    int ssh_stalled_since = -1;
    int last_clicked_step = 0;
    int same_step_clicks = 0;
    int stopped_restarts = 0;
    const bool new_install = !fs::exists(current().ready_marker());
    const auto restart_marker = (fs::path(vm_dir_) / "wsm-welcome-restart").string();
    bool restart_attempted = fs::exists(restart_marker);
    int uau_since = -1;
    bool uau_unstuck = false;
    int buddy_since = -1;           // Setup Assistant owns the screen while SSH already works
    int buddy_skips = 0;
    int last_buddy_skip = -600;
    int blocked_since = -1;         // no SSH and the same setup screen for this long
    SetupAssistantStep blocked_step = SetupAssistantStep::Unknown;
    auto unstick_account_updater = [&]() {
        return guest_run("V=$(defaults read /System/Library/CoreServices/SystemVersion ProductVersion 2>/dev/null); "
            "B=$(defaults read /System/Library/CoreServices/SystemVersion ProductBuildVersion 2>/dev/null); "
            "if [ -n \"$V\" ] && [ -n \"$B\" ]; then "
            "defaults write com.apple.loginwindow BuildVersionStampAsString -string \"$B\"; "
            "defaults write com.apple.loginwindow SystemVersionStampAsString -string \"$V\"; "
            "defaults write com.apple.loginwindow lastUpdatedBuildVersion -string \"$B\"; "
            "defaults write com.apple.loginwindow lastUpdatedSystemVersion -string \"$V\"; "
            "defaults write com.apple.UserAccountUpdater lastUpdatedBuildVersion -string \"$B\"; "
            "defaults write com.apple.UserAccountUpdater lastUpdatedSystemVersion -string \"$V\"; fi; "
            "sudo -n pkill -TERM -x IndexSettings 2>/dev/null; "
            "sudo -n pkill -TERM -x languageassetd 2>/dev/null; sleep 2; "
            "sudo -n pkill -9 -x UserAccountUpdater 2>/dev/null; true", 15000) == 0;
    };
    auto save_signin_screen = [&]() {
        std::vector<uint8_t> snap; int sw = 0, sh = 0;
        if (!screen_dump(snap, sw, sh)) return;
        std::error_code ec;
        fs::create_directories((fs::path(root_) / "logs").string(), ec);
        fs::copy_file((fs::path(root_) / "cache/tmp/prov_screen.ppm").string(), (fs::path(root_) / "logs/last-signin-screen.ppm").string(),
                      fs::copy_options::overwrite_existing, ec);
    };
    for (;;) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
        if (elapsed >= wait_s(20 * 60)) break;
        if (!vm_running()) {
            pause_ms(3000);
            if (!vm_running()) {
                if (++stopped_restarts > 6) {
                    fail("The macOS runtime repeatedly stopped during first sign-in. Save a diagnostic report.");
                    return false;
                }
                log("runtime stopped during first sign-in; starting it again (attempt " + std::to_string(stopped_restarts) + ")");
                reims("start " + vm_);
                welcome_since = -1;
                ssh_stalled_since = -1;
                pause_ms(5000);
                continue;
            }
        }
        if (recover_paused_setup_vm()) {
            if (snapshot().state == ProvState::Failed) return false;
            welcome_since = -1;
            ssh_stalled_since = -1;
            pause_ms(5000); continue;
        }
        if (ssh_ok(8000)) { log("first-boot setup: runtime reachable after " + std::to_string(elapsed) + " s"); return true; }
        {
            std::lock_guard<std::mutex> l(mu_);
            snap_.detail = "Waiting for the macOS desktop; " + std::to_string(elapsed / 60) + " min elapsed.";
        }
        const int now_s = static_cast<int>(elapsed);
        if (now_s - last_diag_frame >= 30) {
            save_signin_screen();
            last_diag_frame = now_s;
        }
        SetupAssistantStep current_step = SetupAssistantStep::Unknown;
        {
            std::vector<uint8_t> pixels; int w = 0, h = 0;
            if (screen_dump(pixels, w, h)) {
                current_step = recognize_setup_assistant(pixels.data(), w, h).step;
                if (now_s - last_wake >= 60 && screen_fraction_nonblack() <= 0.05) {
                    last_wake = now_s;
                    wsm::core::QmpUnixClient q(qmp_sock());
                    std::string response;
                    q.execute("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":["
                              "{\"type\":\"abs\",\"data\":{\"axis\":\"x\",\"value\":1000}},"
                              "{\"type\":\"abs\",\"data\":{\"axis\":\"y\",\"value\":1000}}]}}", response);
                    q.send_key_qcode("shift");
                }
            }
        }
        if (current_step == SetupAssistantStep::WelcomePending) {
            if (welcome_since < 0) welcome_since = now_s;
        } else {
            welcome_since = -1;
        }
        if (now_s >= 30 && now_s - last_click >= 10) {
            int clicked_step = 0;
            const bool clicked = click_blue_button(&clicked_step);
            last_click = now_s;
            if (clicked) {
                if (clicked_step != last_clicked_step) {
                    last_clicked_step = clicked_step;
                    same_step_clicks = 1;
                    ssh_stalled_since = -1;
                } else {
                    ++same_step_clicks;
                    if (same_step_clicks < 6) ssh_stalled_since = -1;
                }
                welcome_since = -1;
            }
        }
        if (now_s >= 30 && now_s - last_ssh_probe >= 15) {
            last_ssh_probe = now_s;
            std::string status;
            if (ssh_signin_status(8000, status)) {
                // Never treat active first-login account initialization (UserAccountUpdater) as
                // a stall; rebooting mid-initialization forces macOS to redo it from scratch.
                const bool initializing_account = status.find("uau=0") == std::string::npos;
                if (initializing_account) {
                    ssh_stalled_since = -1;
                    if (uau_since < 0) uau_since = now_s;
                    if (!uau_unstuck && now_s - uau_since >= 90) {
                        uau_unstuck = true;
                        log("UserAccountUpdater hung for 90 s during first sign-in; clearing hung updater so Finder can start");
                        unstick_account_updater();
                        uau_since = -1;
                    }
                } else {
                    uau_since = -1;
                    if (ssh_stalled_since < 0) ssh_stalled_since = now_s;
                }
                const bool buddy_running = status.find("console=wsm") == std::string::npos &&
                    (status.find("sa=0") == std::string::npos || status.find("sb=0") == std::string::npos ||
                     status.find("console=_mbsetupuser") != std::string::npos ||
                     current_step != SetupAssistantStep::Unknown);
                if (!buddy_running) buddy_since = -1;
                else if (buddy_since < 0) buddy_since = now_s;
                if (buddy_running && now_s - buddy_since >= 45 && buddy_skips < 3 && now_s - last_buddy_skip >= 120) {
                    ++buddy_skips;
                    last_buddy_skip = now_s;
                    log("Setup Assistant is running although setup marked it done (" + status +
                        "); finishing it over SSH, attempt " + std::to_string(buddy_skips));
                    skip_setup_assistant_via_ssh();
                    buddy_since = -1;
                    ssh_stalled_since = -1;
                }
                if (now_s - last_diag_log >= 60) {
                    log("first-sign-in waiting (" + std::to_string(now_s) + " s): " + status +
                        " step=" + std::to_string(static_cast<int>(current_step)));
                    last_diag_log = now_s;
                }
            } else {
                ssh_stalled_since = -1;
            }
        }
        if (current_step != SetupAssistantStep::Unknown && current_step == blocked_step) {
            if (blocked_since < 0) blocked_since = now_s;
        } else {
            blocked_step = current_step;
            blocked_since = current_step != SetupAssistantStep::Unknown ? now_s : -1;
        }
        if (new_install && !restart_attempted && blocked_since >= 0 && now_s - blocked_since >= 360 * slow_ &&
            !ssh_ok(8000, false)) {
            std::ofstream marker(restart_marker, std::ios::binary);
            marker << "one forced restart: setup screen without SSH\n";
            marker.close();
            restart_attempted = true;
            log("setup screen " + std::to_string(static_cast<int>(blocked_step)) +
                " unchanged for 6 minutes without SSH; restarting macOS once");
            restart_vm();
            blocked_since = -1;
            welcome_since = -1;
            ssh_stalled_since = -1;
            continue;
        }
        if (new_install && !restart_attempted) {
            const int welcome_elapsed = welcome_since >= 0 ? now_s - welcome_since : 0;
            const int ssh_stalled = ssh_stalled_since >= 0 ? now_s - ssh_stalled_since : 0;
            const bool welcome_due = welcome_restart_due(new_install, restart_attempted, welcome_elapsed);
            if (first_sign_in_restart_due(new_install, restart_attempted, welcome_elapsed, ssh_stalled) &&
                (ssh_stalled >= 180 * slow_ || ssh_ok(10000, false))) {
                // Offline setup already succeeded (SSH + passwordless sudo work), but macOS is
                // stuck on the final Welcome animation or stalled before Finder/desktop appears.
                // One graceful guest restart resolves this on Tahoe. Persist the marker so this
                // recovery runs at most once per new installation and can never reboot-loop.
                std::ofstream marker(restart_marker, std::ios::binary);
                marker << (welcome_due ? "one graceful final-welcome restart\n" : "one graceful first-sign-in stall restart\n");
                marker.close();
                if (!marker) { fail("Quince couldn't save its setup recovery state. Save a diagnostic report."); return false; }
                restart_attempted = true;
                welcome_since = -1;
                ssh_stalled_since = -1;
                log(welcome_due
                    ? "final Welcome animation stalled for 120 s; requesting one graceful macOS restart"
                    : "SSH reachable for 180 s without desktop progress; requesting one graceful macOS restart");
                const bool accepted = request_guest_restart();
                log(accepted ? "graceful first-sign-in restart accepted" : "first-sign-in restart request ended; waiting to verify the desktop");
                pause_ms(10000);
                continue;
            }
        }
        pause_ms(5000);
    }
    save_signin_screen();
    fail("macOS started, but Quince couldn't sign in to it.");
    return false;
}

bool Provisioner::repair_first_boot(const std::string& vm, int ssh_port, std::string& err) {
    if (!ssh_tools_available()) { err = ssh_tools_missing_message(); return false; }
    if (!claim_run()) { err = "Setup is already running."; return false; }
    vm_ = vm;
    ssh_port_ = ssh_port;
    vm_dir_ = VmPaths{root_, vm}.vm_dir().string();
    { std::lock_guard<std::mutex> l(mu_); snap_ = {}; }
    if (worker_.joinable()) worker_.join();
    setup_crash_restarts_ = 0;
    drive_kind_ = drive_kind(existing_ancestor(runtime_storage_path(root_)).string());
    worker_ = std::thread([this] {
        SetupLock lock(current().setup_running());
        payload_new_password_ = false;
        run_cancellable([this] {
            if (step_first_boot_setup()) {
                if (payload_new_password_) adopt_account_password();
                // The main runtime, not yet marked ready (a reset or a just-installed macOS): finish
                // exactly like setup does.
                if (vm_ == current().name && !fs::exists(current().ready_marker())) step_finish();
                else set(ProvState::Ready, 100, "macOS is set up for Quince");
            }
        });
        vm_ = current().name;
        ssh_port_ = wsm::product::kSshDefaultPort;
        vm_dir_ = current().vm_dir().string();
        running_ = false;
    });
    return true;
}

bool Provisioner::step_finish() {
    set(ProvState::Finishing, 94, "Finishing up");
    reims("eject " + vm_);
    reims("set " + vm_ + " --network true");
    // The install ran with macOS's screen in a window (REIMS_VGPU_WINDOW=1). From now on macOS is
    // never shown: no window at all, so no Apple logo or progress bar at boot.
    reims("set " + vm_ + " --env REIMS_VGPU_WINDOW=0");
    {
        // Install-time memory boost (see step_create_runtime) back to the everyday size; a size
        // the user chose in Settings is never below 4 GB and is kept only if they set it later.
        const uint64_t mib = host_mib() ? host_mib() : 16384;
        if (mib >= 24 * 1024 && read_vm_toml((fs::path(vm_dir_) / "vm.toml").string()).value_or(VmToml{}).memory_mib == 8192)
            reims("set " + vm_ + " --memory " + std::to_string(setup_memory_mib(mib)) + "M");
    }
    fs::create_directories(current().config_dir());
    std::ofstream(current().ready_marker()) << nlohmann::json{{"runtime", "full"}, {"vm", vm_}}.dump() << "\n";
    std::error_code ec;
    fs::remove((fs::path(vm_dir_) / "wsm-installing").string(), ec);
    set(ProvState::Ready, 100, "macOS is ready");
    return true;
}

// ---------------------------------------------------------------- driver

bool Provisioner::begin(bool license_accepted, std::string& err) {
    return begin(SetupRequest{current().name, "tahoe", license_accepted, "setup wizard"}, err);
}

std::string Provisioner::setup_macos() const { std::lock_guard<std::mutex> l(sel_mu_); return macos_; }

bool Provisioner::begin(const SetupRequest& r, std::string& err) {
    if (!r.license_accepted) { err = "Apple's license must be accepted before macOS can be installed."; return false; }
    const MacosProfile* profile = macos_profile(r.macos);
    if (!profile || (!profile->supported && !r.allow_unsupported)) { err = "Unknown or unsupported macOS version: " + r.macos + "."; return false; }
    if (r.instance != current().name) { err = "Select the instance " + r.instance + " first."; return false; }
    if (!claim_run()) { err = "Setup is already running."; return false; }
    { std::lock_guard<std::mutex> l(sel_mu_); macos_ = r.macos; }
    const VmPaths vm = current();
    std::error_code ec;
    fs::create_directories(vm.config_dir(), ec);
    std::ofstream(vm.config_dir() / "macos") << r.macos << "\n";   // vm.toml has no macOS key (reims-ctl contract)
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char ts[40]; std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
    // Who accepted Apple's licence, and how (architecture 11.3): the wizard's notice, the CLI flag
    // or the quinced API (A5a checks the value; this only records it).
    const std::string via = r.accepted_via == "setup wizard"
        ? "Install in WSMac setup, with the license notice and link shown above it" : r.accepted_via;
    fs::create_directories((fs::path(root_) / "runtime/config").string(), ec);
    std::ofstream((fs::path(root_) / "runtime/config/license-acceptance.json").string())
        << nlohmann::json{{"license", "Apple macOS Software License Agreement"}, {"accepted", true}, {"accepted_at", ts},
                          {"accepted_via", via}, {"instance", vm.name}, {"macos", r.macos}}.dump() << "\n";
    { std::lock_guard<std::mutex> l(mu_); snap_ = {}; }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread([this] { SetupLock lock(current().setup_running()); run_cancellable([this] { run(); }); running_ = false; });
    return true;
}

void Provisioner::run() {
    setup_crash_restarts_ = 0;
    set(ProvState::Preparing, 1, "Checking this PC");
    if (!ssh_tools_available()) { fail(ssh_tools_missing_message()); return; }
    if (!fs::exists(reims_ctl_)) { fail("WSMac's runtime components are missing. Reinstall WSMac."); return; }
    if (const std::string problem = socket_problem(); !problem.empty()) {
        fail(problem);
        return;
    }
    slow_ = wsm::core::runtime_emulated() ? 4 : 1;
    drive_kind_ = drive_kind(existing_ancestor(runtime_storage_path(root_)).string());
    log("macOS disk drive kind: " + (drive_kind_.empty() ? std::string("unknown") : drive_kind_) + " (long waits scale with it)");
    if (slow_ > 1)
        log(std::string("runtime emulated by QEMU's TCG (") + (wsm::core::host_is_arm64() ? "arm64 host" : "REIMS_ACCEL=tcg") +
            "): setup waits " + std::to_string(slow_) + "x longer");
    const auto kvm = wsm::core::probe_kvm();
    if (slow_ == 1 && !kvm.device_usable) {
        log("KVM preflight failed: " + kvm.failed_step + " " + kvm.error_detail);
        fail(wsm::core::kvm_unavailable_message(kvm));
        return;
    }
    if (!vm_running()) {
        const std::string outer_vm = host_vm_product();
        if (!outer_vm.empty()) log("this PC runs in a virtual machine: " + outer_vm);
        // Quince L-116: the GPU reims-vgpu runs on (K4: discrete first, or the VM's --gpu), not the boot VGA.
        std::string gpus;
        reims("gpus", &gpus);
        log(reims_gpu_line(gpus, read_vm_toml((fs::path(vm_dir_) / "vm.toml").string()).value_or(VmToml{}).gpu));
    }
    if (!vm_running() && host_mib()) {
        const auto required = setup_memory_mib(host_mib(), read_all((fs::path(vm_dir_) / "vm.toml").string()));
        if (!setup_commit_available(wsm::core::host_avail_ram_bytes(), required)) {
            fail("This PC does not have enough available memory to start macOS (" + std::to_string(required) +
                 " MiB needed, plus overhead). Close other apps, then try again. Downloaded installer files are kept.");
            return;
        }
    }
    if (!fs::exists(current().ready_marker())) {
        // What is still to be written: the rest of the download, and the disk's growth to its
        // install-time peak. A resumed setup needs only what is left.
        const auto storage = plan();
        const uint64_t have = disk_bytes();
        const uint64_t disk_peak = macos_profile(setup_macos())->disk_needed_bytes;
        const uint64_t still = storage.download_bytes + (have < disk_peak ? disk_peak - have : 0);
        if (storage.free_bytes != 0 && storage.free_bytes < still) {
            char need[32], got[32];
            snprintf(need, sizeof(need), "%.1f", static_cast<double>(still) / 1e9);
            snprintf(got, sizeof(got), "%.1f", static_cast<double>(storage.free_bytes) / 1e9);
            fail("Not enough free space on " + storage.drive + ": setup needs about " + need + " GB more, and " + got +
                 " GB is free. Free some space or choose another drive. Afterwards the runtime uses about 20 GB.");
            return;
        }
    }
    if (!step_create_runtime()) return;
    if (!fs::exists((fs::path(vm_dir_) / "wsm-installing").string()) &&
        !fs::exists(current().ready_marker()) &&
        // The log may have rotated (TD-42): read the older part first, in order.
        legacy_install_needs_resume(read_all((fs::path(root_) / "logs/provision.log.1").string()) + read_all((fs::path(root_) / "logs/provision.log").string()))) {
        std::ofstream marker((fs::path(vm_dir_) / "wsm-installing").string(), std::ios::binary);
        marker << "resuming installer launched by an older WSMac build\n"; marker.close();
        if (!marker) { fail("Quince couldn't save the existing installation's recovery state."); return; }
        log("retry: recovered an older installation checkpoint; preserving the existing disk instead of opening Recovery again");
    }
    if (fs::exists((fs::path(vm_dir_) / "wsm-installing").string()) && !vm_running()) {
        log("retry: continuing the installation already launched on the existing disk");
        apply_install_io_profile();
        std::string out, gpu_err;
        if (!start_vm(out, gpu_err)) {
            fail(gpu_err.empty() ? start_failure(out, "The existing macOS installation couldn't be resumed. Save a diagnostic report.") : gpu_err);
            return;
        }
    }
    if (vm_running() && ssh_ok(10000, false)) {
        log("retry: existing macOS account is reachable; continuing first sign-in without reinstalling");
        if (wait_for_first_sign_in()) step_finish();
        return;
    }
    if (!fs::exists((fs::path(vm_dir_) / "wsm-installing").string()) &&
        (fs::exists((fs::path(vm_dir_) / "wsm-installed").string()) ||
         (disk_bytes() >= 36000000000ull && legacy_install_complete(read_all((fs::path(root_) / "logs/provision.log").string()))))) {
        log("retry: macOS is already installed on this disk; preserving it and continuing account setup");
        if (step_first_boot_setup()) step_finish();
        return;
    }
    // A retry may find an already installed OS waiting at its initial setup screen. Never
    // run disk preparation again in that case; proceed using the existing installed disk.
    std::vector<uint8_t> initial; int iw = 0, ih = 0;
    if (vm_running() && screen_dump(initial, iw, ih)) {
        const auto screen = recognize_setup_assistant(initial.data(), iw, ih).step;
        if (screen != SetupAssistantStep::Unknown) {
            log("retry: installed macOS setup detected; preserving disk and continuing first sign-in");
            if (step_first_boot_setup()) step_finish();
            return;
        }
    }
    if (fs::exists((fs::path(vm_dir_) / "wsm-installing").string())) {
        set(ProvState::Installing, 58, "Continuing macOS installation", "Using the installation already on this disk");
    } else {
        bool already_at_setup = false;
        if (!step_boot_recovery(&already_at_setup)) return;
        if (already_at_setup) {
            if (step_first_boot_setup()) step_finish();
            return;
        }
        if (!step_install()) return;
    }
    if (!step_wait_first_boot()) return;
    if (!step_first_boot_setup()) return;
    step_finish();
}

} // namespace wsm::runtime
