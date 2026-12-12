#pragma once
// The reims-ctl command lines WSMac builds (TD-07; docs/reims-ctl-contract.md). `set --extra-args`
// replaces the VM's whole list, so every caller builds the complete value here.
#include "wsm/vm_paths.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

struct ExtraArgs {
    bool install_io = false;               // qcow2 L2 cache and no flush, for the installer copy
    std::filesystem::path payload_dir;     // the read-only setup stick; empty = none
    std::string socket_dir;                // WSMac's VNC/QMP sockets (runtime_socket_dir); empty = none
    bool no_display = false;               // -display none: QEMU opens no window (CLI-only mode, vmware-svga)
    bool disk_direct = false;              // [runtime] diskCache = direct (P5 K1); needs socket_dir
};

// Throws std::invalid_argument for a path holding '"' (it would end the quoted argument).
std::string extra_args_value(const ExtraArgs& e);
// The list reims-ctl saves for that value (its shlex split of the quoting used here).
std::vector<std::string> extra_args_list(const ExtraArgs& e);

// create <name> (--macos <slug> --offline | --installer "<path>") --memory <n>M --cpus <n>
// --ssh-port <n> --graphics <graphics> --network <true|false> --audio false: graphics is
// graphics_for's value, network true for an online installer (K5). Throws std::invalid_argument for a bad name or path.
std::string create_args(const VmPaths& vm, std::string_view macos_slug, const std::optional<std::filesystem::path>& installer,
                        uint64_t memory_mib, int cpus, int ssh_port,
                        std::string_view graphics, bool network);
std::string set_extra_args(const VmPaths& vm, const ExtraArgs& e);
std::string set_gpu_args(const VmPaths& vm, std::string_view gpu);   // "auto" or reims-ctl's 1-based number
std::string set_ssh_port_args(const VmPaths& vm, int port);   // set <name> --ssh-port <n>; throws unless 1..65535
// set <name> --graphics <value> for reims-ctl's two values (reims-vgpu, vmware-svga); "" for any other.
std::string set_graphics_args(const VmPaths& vm, std::string_view graphics);
std::string delete_args(const VmPaths& vm, bool keep_files);       // always --yes: without it reims-ctl asks and exits 0

enum class ReimsVersion { Match, Mismatch, Missing };
ReimsVersion check_reims_version(std::string_view version_output);   // "" = no exe or --version failed

} // namespace wsm::runtime
