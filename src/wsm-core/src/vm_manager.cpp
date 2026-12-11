#include <filesystem>
#include "wsm/vm_manager.hpp"

#include <sstream>

namespace wsm::core {

std::string VmManager::build_qemu_command(const VmConfig& cfg) const {
    std::ostringstream cmd;
    cmd << "\"" << cfg.qemu_binary << "\" "
        << "-name \"" << cfg.name << "\" "
        << "-machine q35,memory-backend=ram,max-ram-below-4g=1G "
        << "-object memory-backend-ram,id=ram,size=" << cfg.ram_mb << "M,share=on ";

    if (cfg.enable_kvm) {
        cmd << "-accel kvm ";
    }

    // Verified macOS Tahoe 26 CPU + PCI topology (matches reims-ctl slot assignments)
    cmd << "-m " << cfg.ram_mb << "M "
        << "-cpu Skylake-Client-noTSX-IBRS,kvm=on,vendor=GenuineIntel,+invtsc,vmware-cpuid-freq=on,"
           "+ssse3,+sse4.2,+popcnt,+avx,+aes,+xsave,+xsaveopt,check "
        << "-smp " << cfg.vcpus << ",sockets=1,cores=" << cfg.vcpus << ",threads=1 "
        << "-global ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off "
        << "-global ICH9-LPC.disable_s3=1 "
        << "-device pcie-root-port,bus=pcie.0,addr=0x1,slot=1,speed=16,width=32 ";

    if (!cfg.smc_osk.empty()) {
        cmd << "-device isa-applesmc,osk=\"" << cfg.smc_osk << "\" ";
    }

    cmd << "-smbios type=2 "
        << "-smbios type=17,speed=2666,memory_type=26 "
        << "-drive if=pflash,format=raw,readonly=on,file=\"" << cfg.ovmf_code_path << "\" "
        << "-drive if=pflash,format=raw,file=\"" << cfg.ovmf_vars_path << "\" ";

    // Storage on explicit PCI slot 0x2 (avoids collision with pcie-root-port at 0x1)
    cmd << "-device ich9-ahci,id=sata,addr=0x2 ";
    if (std::filesystem::exists(cfg.opencore_disk)) {
        cmd << "-drive id=OpenCore,if=none,format=qcow2,file=\"" << cfg.opencore_disk << "\" "
            << "-device ide-hd,bus=sata.2,drive=OpenCore,bootindex=1 ";
    }
    if (std::filesystem::exists(cfg.system_disk)) {
        cmd << "-drive id=MacHDD,if=none,format=qcow2,cache.no-flush=on,file=\"" << cfg.system_disk << "\" "
            << "-device ide-hd,bus=sata.3,drive=MacHDD,rotation_rate=1 ";
    }

    // Paravirtualized GPU (reims-graphics-pci, PCI 1234:5247 -> Metal2Vulkan)
    // CRITICAL: -vga none prevents QEMU from attaching default VGA to pcie.0 slot 0x1!
    if (cfg.enable_reims_vgpu) {
        cmd << "-vga none "
            << "-device reims-graphics-pci,id=gfx,bus=pcie.0,addr=0x4,resolution="
            << cfg.display_width << "x" << cfg.display_height;
        if (std::filesystem::exists(cfg.reims_rom_path)) {
            cmd << ",romfile=\"" << cfg.reims_rom_path << "\"";
        }
        cmd << " ";
    } else {
        cmd << "-vga std ";
    }

    if (cfg.headless) {
        cmd << "-display none ";
    }

    // USB HID for keyboard & pointer injection on explicit PCI slot 0x5
    cmd << "-device qemu-xhci,id=xhci,addr=0x5,conditional-intr-mapping=on,p2=7,p3=7 "
        << "-device usb-kbd,bus=xhci.0 "
        << "-device usb-tablet,bus=xhci.0 ";

    // Networking on explicit PCI slot 0x3 with hostfwd for WSM agent (4445) & SSH (2222)
    cmd << "-netdev user,id=net0,ipv6=off,"
        << "hostfwd=tcp:127.0.0.1:" << cfg.agent_port << "-:" << cfg.agent_port << ","
        << "hostfwd=tcp:127.0.0.1:" << cfg.ssh_forward_port << "-:22 "
        << "-device virtio-net-pci,netdev=net0,addr=0x3 ";

    // DirectSound + VirtIO audio on explicit PCI slot 0x7
    cmd << "-audiodev dsound,id=snd0 "
        << "-device virtio-sound-pci,id=audio,audiodev=snd0,addr=0x7,streams=1 ";

    // QMP control socket on localhost TCP + guest serial log
    cmd << "-qmp tcp:127.0.0.1:" << cfg.qmp_port << ",server=on,wait=off "
        << "-serial file:\"" << cfg.log_dir << "\\" << cfg.name << "-serial.log\"";

    return cmd.str();
}

} // namespace wsm::core
