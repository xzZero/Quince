#include "wsm/vm_paths.hpp"

#include "wsm/instance_archive.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/reims_registry.hpp"

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <fstream>
#include <mutex>
#include <vector>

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

namespace {
// L-810: the folder Quince recorded for vm (instance_dir_mark), if any. Without a usable record (none,
// empty or relative), an in-place mark from before it ("1") falls back to reims-ctl's registry entry,
// only when absolute; *unknown is then set when the registry exists but can't be read. An unmarked
// registry entry is never followed. cache, when given, holds the registry's text read once per caller.
std::optional<fs::path> recorded_dir(const VmPaths& vm, bool* unknown = nullptr, std::optional<std::string>* cache = nullptr) {
    std::error_code ec;
    if (std::ifstream f(instance_dir_mark(vm)); f) {
        std::string line;
        std::getline(f, line);
        if (const fs::path p(line); p.is_absolute()) return p;
    }
    if (!fs::exists(in_place_mark(vm), ec)) return std::nullopt;
    std::optional<std::string> own;
    auto& text = cache ? *cache : own;
    if (!text) {
        std::string t, err;
        if (!read_registry(reims_registry_file(), t, err)) {
            if (unknown) *unknown = true;
            return std::nullopt;
        }
        text = std::move(t);
    }
    for (const auto& [n, dir] : registry_vms_text(*text))
        if (n == vm.name && dir.is_absolute()) return dir;
    return std::nullopt;
}
} // namespace

fs::path VmPaths::vm_dir() const {
    if (auto d = recorded_dir(*this)) return *d;
    return root / "runtime" / "reims-ctl" / "vms" / name;
}

std::string instance_dir_conflict(const VmPaths& vm) {
    const auto mine = recorded_dir(vm);
    if (!mine) return {};
    std::string text, err;
    if (!read_registry(reims_registry_file(), text, err)) return err;
    for (const auto& [n, dir] : registry_vms_text(text))
        if (n == vm.name && dir.lexically_normal() != mine->lexically_normal())
            return "reims-ctl's registry has " + vm.name + " in " + dir.string() + ", but Quince recorded " + mine->string() +
                   ". Unregister it and import it again.";
    return {};
}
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
    // L-810: and each of this root's instances with a folder of its own (Quince's config folders
    // name them). Fail closed: an old in-place mark whose registry can't be read counts as running.
    std::vector<std::string> names = {wsm::product::kVmName};
    std::optional<std::string> registry;   // read at most once, for old in-place marks only
    for (const auto& e : fs::directory_iterator(root / "runtime" / "config" / "instances", ec)) names.push_back(e.path().filename().string());
    for (const auto& name : names) {
        const auto vm = vm_paths(root, name);
        if (!vm) continue;
        bool unknown = false;
        const auto dir = recorded_dir(*vm, &unknown, &registry);
        if (unknown) return name;
        if (!dir) continue;
        std::ifstream f(*dir / "qemu.pid");
        pid_t pid = 0;
        if ((f >> pid) && pid > 0 && (kill(pid, 0) == 0 || errno == EPERM)) return name;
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
