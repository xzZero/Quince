#pragma once
// The one reader of reims-ctl's vm.toml (TD-39), with one set of defaults, and the installer
// image chosen by macOS name.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

struct VmToml {
    int cpus = 4;
    uint64_t memory_mib = 5120;
    int ssh_port = 0;        // [network] ssh_port; 0 when absent
    std::string gpu;         // [gpu] select (e.g. "8086:3e92"); empty when absent
    std::string macos;       // top-level macos slug, when reims-ctl wrote one
    std::string graphics = "reims-vgpu";   // top-level graphics; reims-ctl runs reims-vgpu when none is named
    std::string mac;         // [network] mac; empty when absent
    std::vector<std::string> extra_args;   // the top-level extra_args list, parsed (not text found elsewhere)
};

// nullopt if the file is missing or unreadable. memory accepts memory_mib = N, or
// memory = "8192M" / "8G" / N (MiB).
std::optional<VmToml> read_vm_toml(const std::filesystem::path& file);

// The image whose file name contains -<slug>- (case-insensitive; reims-util names them
// macOS-<Name>-<version>-<build>-offline-installer.img); the newest by write time when several
// match; nullopt when none does.
std::optional<std::filesystem::path> pick_installer(const std::vector<std::filesystem::path>& images, std::string_view macos_slug);

// The VM disk's virtual size in bytes from its qcow2 header (magic "QFI" 0xFB, big-endian size at
// offset 24): the exact size Recovery's diskutil reports for that disk (P3 R2). nullopt when the
// file is missing or not qcow2.
std::optional<uint64_t> qcow2_virtual_size(const std::filesystem::path& file);

} // namespace wsm::runtime
