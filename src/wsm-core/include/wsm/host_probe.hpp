#pragma once
#include "wsm/paths.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace wsm::core {

struct KvmCapabilities {
    bool device_present = false;  // /dev/kvm exists
    bool device_usable = false;   // open(O_RDWR) and KVM_GET_API_VERSION == 12
    std::string failed_step;      // "device", "access", "api" or "" (ready)
    std::string error_detail;     // strerror text or the version seen
};

struct GpuAdapterInfo {
    std::string name;  // "vvvv:dddd" (PCI ids)
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
};

struct HostSystemReport {
    std::string os_version;
    std::string cpu_name;
    uint32_t logical_cpus = 0;
    uint64_t total_ram_bytes = 0;
    uint64_t avail_ram_bytes = 0;
    KvmCapabilities kvm;
    GpuAdapterInfo primary_gpu;
    std::string wsm_root;
    uint64_t storage_free_bytes = 0;
};

KvmCapabilities probe_kvm(const char* device = "/dev/kvm");
// What to tell the user when probe_kvm says KVM can't run a VM ("" when it can).
std::string kvm_unavailable_message(const KvmCapabilities& caps);
bool host_is_arm64();
// Whether the macOS runtime runs emulated by QEMU's TCG rather than on KVM: on arm64 hosts, or
// where REIMS_ACCEL=tcg asks for it. Several times slower.
bool runtime_emulated();
uint64_t host_total_ram_bytes();
uint64_t host_avail_ram_bytes();
// The first "model name" of cpuinfo ("Unknown CPU" if none).
std::string host_cpu_name(const std::filesystem::path& cpuinfo = "/proc/cpuinfo");
// The card with device/boot_vga == 1 (empty info if none).
GpuAdapterInfo probe_primary_gpu(const std::filesystem::path& drm = "/sys/class/drm");
struct NvidiaRoots {
    std::filesystem::path sys = "/sys";
    std::filesystem::path lib_modules = "/lib/modules";
    std::filesystem::path libdir = "/usr/lib/x86_64-linux-gnu";
};
struct NvidiaCheck {
    std::string state;        // "none" | "no-module" | "not-loaded" | "mismatch" | "ok"
    std::string pci;          // "0000:01:00.0"
    std::string kernel;       // the running release passed in
    std::string module;       // <sys>/module/nvidia/version, "" if not loaded
    std::string userspace;    // <v> of <libdir>/libnvidia-glcore.so.<v>, "" if none
    std::vector<std::string> module_kernels;  // sorted releases with an nvidia.ko
    std::string power;        // "<power/control>/<power/runtime_status>", e.g. "on/active"; "" if both absent
    std::vector<std::string> env_overrides;   // names of the Vulkan/PRIME override variables that are set (also to "")
};
NvidiaCheck check_nvidia(const NvidiaRoots& roots, const std::string& kernel_release,
                         const std::function<const char*(const char*)>& get_env);
std::vector<std::string> nvidia_doctor_lines(const NvidiaCheck&);   // empty for "none"
// Whether doctor prints nvidia_doctor_lines()[i] as "fail: ". Only line 0, the state line, can fail
// (no-module, mismatch); the lines after it name set override variables, advice that is never a fail.
bool nvidia_line_fails(const NvidiaCheck&, size_t i);
HostSystemReport probe_host_system(const std::string& wsm_root = wsm::core::resolve_wsm_root());
std::string host_report_to_json(const HostSystemReport& r);

} // namespace wsm::core
