#include "wsm/vm_paths.hpp"

#include "wsm/paths.hpp"
#include "wsm/product.hpp"

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <fstream>
#include <mutex>

namespace fs = std::filesystem;

namespace wsm::runtime {

bool valid_instance_name(std::string_view name) {
    if (name.empty() || name.size() > 32) return false;
    for (size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || c != '-')) return false;
    }
    return true;
}

fs::path VmPaths::vm_dir() const { return root / "runtime" / "reims-ctl" / "vms" / name; }
fs::path VmPaths::vm_toml() const { return vm_dir() / "vm.toml"; }
fs::path VmPaths::qmp_sock() const { return wsm::core::qmp_socket_path(vm_dir(), name); }
fs::path VmPaths::config_dir() const {
    return is_default() ? root / "runtime" / "config" : root / "runtime" / "config" / "instances" / name;
}
fs::path VmPaths::ready_marker() const { return config_dir() / "runtime-ready.json"; }
fs::path VmPaths::setup_running() const { return config_dir() / "setup-running"; }
fs::path VmPaths::maintenance_running() const { return config_dir() / "maintenance-running"; }
fs::path VmPaths::guest_dir() const { return config_dir() / "guest"; }
bool VmPaths::is_default() const { return name == wsm::product::kVmName; }

std::optional<VmPaths> vm_paths(const fs::path& root, std::string_view name) {
    if (!valid_instance_name(name)) return std::nullopt;
    return VmPaths{root, std::string(name)};
}

static fs::path default_instance_file(const fs::path& root) { return root / "runtime" / "config" / "default-instance"; }

std::string default_instance(const fs::path& root) {
    std::ifstream f(default_instance_file(root));
    std::string line;
    if (f && std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (valid_instance_name(line)) return line;
    }
    return wsm::product::kVmName;
}

bool set_default_instance(const fs::path& root, std::string_view name, std::string& err) {
    if (!valid_instance_name(name)) { err = "Invalid instance name: " + std::string(name) + "."; return false; }
    const fs::path target = default_instance_file(root);
    const fs::path tmp = target.string() + ".tmp-" + std::to_string(getpid());
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << name << "\n";
        if (!f.flush()) { err = "Couldn't write " + tmp.string() + "."; fs::remove(tmp, ec); return false; }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        err = "Couldn't replace " + target.string() + " (" + ec.message() + ").";
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

std::optional<std::string> running_instance(const fs::path& root) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(root / "runtime" / "reims-ctl" / "vms", ec)) {
        std::ifstream f(e.path() / "qemu.pid");
        pid_t pid = 0;
        if (!(f >> pid) || pid <= 0) continue;
        // Liveness, not identity, on purpose: a stale pid only blocks (fails closed); RuntimeHost::pid() and the
        // ssh first-connect check identify QEMU by file (runtime_qemu_executable, the wrapper's real binary).
        // EPERM: the process exists but is another user's.
        if (kill(pid, 0) == 0 || errno == EPERM) return e.path().filename().string();
    }
    return std::nullopt;
}

std::string one_vm_message(const std::string& running) {
    return "Stop " + running + " first: only one macOS runs at a time.";
}

namespace {
std::mutex g_active_mu;
std::string g_active;  // empty: not selected in this process
} // namespace

std::string active_instance(const fs::path& root) {
    {
        std::lock_guard<std::mutex> l(g_active_mu);
        if (!g_active.empty()) return g_active;
    }
    return default_instance(root);
}

void set_active_instance(const std::string& name) {
    std::lock_guard<std::mutex> l(g_active_mu);
    g_active = valid_instance_name(name) ? name : std::string();
}

VmPaths active_vm(const fs::path& root) { return VmPaths{root, active_instance(root)}; }

} // namespace wsm::runtime
