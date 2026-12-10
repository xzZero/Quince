#pragma once
#include "wsm/paths.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace wsm::core {

struct VmConfig {
    std::string name = wsm::product::kVmName;
    std::string qemu_binary = wsm::core::resolve_wsm_root() + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-system-x86_64.exe";
    std::string ovmf_code_path = wsm::core::resolve_wsm_root() + "\\runtime\\reims-ctl\\vms\\" + std::string(wsm::product::kVmName) + "\\OVMF_CODE.fd";
    std::string ovmf_vars_path = wsm::core::resolve_wsm_root() + "\\runtime\\reims-ctl\\vms\\" + std::string(wsm::product::kVmName) + "\\OVMF_VARS.fd";
    std::string opencore_disk = wsm::core::resolve_wsm_root() + "\\runtime\\reims-ctl\\vms\\" + std::string(wsm::product::kVmName) + "\\opencore.qcow2";
    std::string system_disk = wsm::core::resolve_wsm_root() + "\\runtime\\reims-ctl\\vms\\" + std::string(wsm::product::kVmName) + "\\disk.qcow2";
    std::string reims_rom_path = wsm::core::resolve_wsm_root() + "\\runtime\\reims-ctl\\prebuilt\\ReimsGraphics-4da5fbb5f7090a4f.rom";
    std::string shared_dir = wsm::core::resolve_wsm_root() + "\\fs";
    std::string log_dir = wsm::core::resolve_wsm_root() + "\\logs";

    uint32_t vcpus = 6;
    uint32_t ram_mb = 5120;
    uint32_t display_width = 1920;
    uint32_t display_height = 1080;
    bool headless = true; // REIMS_VGPU_WINDOW=0 for rootless mode
    bool enable_reims_vgpu = true;
    bool enable_whpx = true;

    uint16_t qmp_port = 4444;
    uint16_t agent_port = 4445;     // Host <-> Guest WSMac agent bridge
    uint16_t ssh_forward_port = wsm::product::kSshDefaultPort;
    std::string smc_osk = "ourhardworkbythesewordsguardedpleasedontsteal(c)AppleComputerInc";
};

// Builds a QEMU command line for `wsmacdbg vm-cmd` only. wsmacd never launches QEMU itself:
// reims-ctl owns the runtime (see runtime_host.hpp).
class VmManager {
public:
    std::string build_qemu_command(const VmConfig& cfg) const;
};

} // namespace wsm::core
