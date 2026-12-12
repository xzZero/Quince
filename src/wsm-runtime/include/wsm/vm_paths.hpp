#pragma once
// Every per-instance file location (TD-16). The default instance keeps P0's places under
// runtime/config; other instances use runtime/config/instances/<name>.
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace wsm::runtime {

// ^[a-z0-9][a-z0-9-]{0,31}$: lower case because Windows paths ignore case; 32 chars keeps the
// AF_UNIX socket paths short enough.
bool valid_instance_name(std::string_view name);

struct VmPaths {
    std::filesystem::path root;
    std::string name;

    std::filesystem::path vm_dir() const;        // <root>/runtime/reims-ctl/vms/<name>, or the folder Quince recorded (L-810)
    std::filesystem::path vm_toml() const;
    std::filesystem::path qmp_sock() const;      // wsm::core::qmp_socket_path(vm_dir(), name): reims-ctl's rule
    std::filesystem::path config_dir() const;
    std::filesystem::path ready_marker() const;  // config_dir()/runtime-ready.json
    std::filesystem::path setup_running() const;
    std::filesystem::path maintenance_running() const;   // config_dir()/maintenance-running during a snapshot, restore or clone
    std::filesystem::path guest_dir() const;
    bool is_default() const;
};

// L-810: "" when vm has no recorded folder of its own, or reims-ctl's registry agrees with it (or
// doesn't list vm yet); otherwise why its start and instance jobs are refused.
std::string instance_dir_conflict(const VmPaths& vm);

// nullopt for an invalid name.
std::optional<VmPaths> vm_paths(const std::filesystem::path& root, std::string_view name);

// runtime/config/default-instance (one line); missing, empty or invalid gives kVmName.
std::string default_instance(const std::filesystem::path& root);
bool set_default_instance(const std::filesystem::path& root, std::string_view name, std::string& err);

// The instance whose qemu.pid (runtime/reims-ctl/vms/*/qemu.pid, or in its recorded folder, L-810) names a
// live process, if any. An old in-place mark whose registry can't be read counts as running (fail closed).
// shortcut: liveness only, not "is our QEMU"; a stale pid reused by another program reads as
// running until its qemu.pid is removed (L-301). Upgrade if that is ever seen.
std::optional<std::string> running_instance(const std::filesystem::path& root);
// "Stop <running> first: only one macOS runs at a time." (the one-VM 409 text)
std::string one_vm_message(const std::string& running);

// The instance this process works on: set by RuntimeHost::select (wsmacd has one), else the
// default instance. Guest key, known_hosts, password and readiness follow it.
std::string active_instance(const std::filesystem::path& root);
void set_active_instance(const std::string& name);
VmPaths active_vm(const std::filesystem::path& root);

} // namespace wsm::runtime
