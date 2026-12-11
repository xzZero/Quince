#pragma once
#include <filesystem>
#include <fstream>
#include <string>

namespace wsm::runtime {

// The virtual machine product this host itself runs in, from the firmware's DMI strings
// ("VMware", "VirtualBox", "QEMU/KVM", ...), or "" on real hardware. WSM inside a VM is nested
// virtualization: the outer hypervisor hides CPU timer features macOS relies on and its virtual
// graphics card has no Vulkan, so setup stops at 42 % or stalls at 92 % (user reports).
// The hypervisor CPUID bit is no use here: it is set on real machines too.
inline std::string host_vm_product(const std::filesystem::path& dmi = "/sys/class/dmi/id") {
    auto read = [&](const char* name) {
        std::ifstream f(dmi / name);
        std::string line;
        std::getline(f, line);
        return line;
    };
    const std::string id = read("sys_vendor") + " | " + read("product_name");
    struct { const char* needle; const char* product; } known[] = {
        {"VMware", "VMware"}, {"VirtualBox", "VirtualBox"}, {"innotek", "VirtualBox"},
        {"Virtual Machine", "Hyper-V"}, {"QEMU", "QEMU/KVM"}, {"KVM", "QEMU/KVM"}, {"Parallels", "Parallels"},
        {"Xen", "Xen"}, {"Amazon EC2", "Amazon EC2"}, {"Google Compute Engine", "Google Cloud"}, {"BHYVE", "bhyve"},
    };
    for (const auto& k : known)
        if (id.find(k.needle) != std::string::npos) return k.product;
    return "";
}

inline std::string nested_vm_note() {
    const std::string vm = host_vm_product();
    if (vm.empty()) return "";
    return " This computer is running in a virtual machine (" + vm + "). Quince needs to run on a real PC: inside "
           "a virtual machine its macOS gets no graphics acceleration and unreliable timers, and setup cannot finish.";
}

}  // namespace wsm::runtime
