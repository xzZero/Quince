#include "wsm/host_probe.hpp"

#include <fcntl.h>
#include <linux/kvm.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

namespace wsm::core {

namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string read_first_line(const std::filesystem::path& p) {
    std::ifstream f(p);
    std::string line;
    std::getline(f, line);
    line.erase(line.find_last_not_of(" \t\r") + 1);   // sysfs and version files can end in spaces or \r
    return line;
}

std::string read_os_version() {
    // os-release(5): /etc/os-release, else /usr/lib/os-release.
    std::ifstream f("/etc/os-release");
    if (!f) f.open("/usr/lib/os-release");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("PRETTY_NAME=", 0) != 0) continue;
        std::string v = line.substr(12);
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) v = v.substr(1, v.size() - 2);
        return v;
    }
    return "Linux";
}

uint32_t parse_hex(const std::string& s) { return static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 16)); }

} // namespace

KvmCapabilities probe_kvm(const char* device) {
    KvmCapabilities caps{};
    struct stat st{};
    if (stat(device, &st) != 0) {
        caps.error_detail = std::strerror(errno);
        caps.failed_step = "device";
        return caps;
    }
    caps.device_present = true;
    const int fd = open(device, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        // Only a permission error is fixed by the kvm group; anything else is a device problem.
        caps.failed_step = errno == EACCES || errno == EPERM ? "access" : "device";
        caps.error_detail = std::strerror(errno);
        return caps;
    }
    const int version = ioctl(fd, KVM_GET_API_VERSION, 0);
    close(fd);
    if (version != 12) {
        caps.error_detail = version < 0 ? std::strerror(errno) : "KVM API version " + std::to_string(version);
        caps.failed_step = "api";
        return caps;
    }
    caps.device_usable = true;
    return caps;
}

std::string kvm_unavailable_message(const KvmCapabilities& caps) {
    if (caps.device_usable) return "";
    if (caps.failed_step == "device")
        return "This computer has no /dev/kvm. Turn on CPU virtualization in BIOS/UEFI (\"Intel Virtualization Technology\" / "
               "\"VT-x\" on Intel, \"SVM Mode\" / \"AMD-V\" on AMD), then load the kvm module (sudo modprobe kvm_intel or kvm_amd).";
    if (caps.failed_step == "access")
        return "You are not allowed to use /dev/kvm (" + caps.error_detail + "). Run \"sudo usermod -aG kvm $USER\", then log out and back in.";
    return "/dev/kvm opened but is not a working KVM device (" + caps.error_detail +
           "). Check that the kvm kernel modules are loaded and that no other hypervisor holds the CPU virtualization features.";
}

bool host_is_arm64() {
    utsname u{};
    return uname(&u) == 0 && std::strcmp(u.machine, "aarch64") == 0;
}

bool runtime_emulated() {
    if (host_is_arm64()) return true;
    const char* v = std::getenv("REIMS_ACCEL");
    return v && strcasecmp(v, "tcg") == 0;
}

uint64_t host_total_ram_bytes() {
    struct sysinfo si{};
    return sysinfo(&si) == 0 ? static_cast<uint64_t>(si.totalram) * si.mem_unit : 0;
}

uint64_t host_avail_ram_bytes() {
    // sysinfo's freeram leaves out reclaimable page cache; MemAvailable is the figure that matters for a VM.
    std::ifstream f("/proc/meminfo");
    std::string key;
    uint64_t kb = 0;
    while (f >> key >> kb) {
        if (key == "MemAvailable:") return kb * 1024;
        f.ignore(256, '\n');
    }
    struct sysinfo si{};
    return sysinfo(&si) == 0 ? static_cast<uint64_t>(si.freeram) * si.mem_unit : 0;
}

std::string host_cpu_name(const std::filesystem::path& cpuinfo) {
    std::ifstream f(cpuinfo);
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("model name", 0) != 0) continue;
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const auto start = line.find_first_not_of(" \t", colon + 1);
        return start == std::string::npos ? std::string() : line.substr(start);
    }
    return "Unknown CPU";
}

GpuAdapterInfo probe_primary_gpu(const std::filesystem::path& drm) {
    GpuAdapterInfo info{};
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(drm, ec)) {
        const auto n = e.path().filename().string();
        // card0, card1 ... but not card0-HDMI-A-1 (connectors)
        if (n.rfind("card", 0) != 0 || n.find('-') != std::string::npos) continue;
        const auto dev = e.path() / "device";
        if (read_first_line(dev / "boot_vga") != "1") continue;
        info.vendor_id = parse_hex(read_first_line(dev / "vendor"));
        info.device_id = parse_hex(read_first_line(dev / "device"));
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04x:%04x", info.vendor_id, info.device_id);
        info.name = buf;
        break;
    }
    return info;
}

HostSystemReport probe_host_system(const std::string& wsm_root) {
    HostSystemReport r{};
    r.os_version = read_os_version();
    r.cpu_name = host_cpu_name();
    r.wsm_root = wsm_root;
    r.logical_cpus = std::thread::hardware_concurrency();
    r.total_ram_bytes = host_total_ram_bytes();
    r.avail_ram_bytes = host_avail_ram_bytes();
    std::error_code ec;
    // A root not made yet (before setup) has no space() of its own: ask its nearest existing parent.
    auto dir = std::filesystem::absolute(wsm_root, ec);   // a relative root walks up to the cwd, not to ""
    while (!dir.empty() && !std::filesystem::exists(dir, ec) && dir.has_parent_path() && dir.parent_path() != dir) dir = dir.parent_path();
    const auto sp = std::filesystem::space(dir, ec);
    if (!ec) r.storage_free_bytes = sp.available;
    r.kvm = probe_kvm();
    r.primary_gpu = probe_primary_gpu();
    return r;
}

std::string host_report_to_json(const HostSystemReport& r) {
    auto b = [](bool v) { return v ? "true" : "false"; };
    std::ostringstream oss;
    oss << "{\n"
        << "  \"os_version\": \"" << json_escape(r.os_version) << "\",\n"
        << "  \"cpu_name\": \"" << json_escape(r.cpu_name) << "\",\n"
        << "  \"logical_cpus\": " << r.logical_cpus << ",\n"
        << "  \"total_ram_mb\": " << (r.total_ram_bytes / (1024ULL * 1024ULL)) << ",\n"
        << "  \"avail_ram_mb\": " << (r.avail_ram_bytes / (1024ULL * 1024ULL)) << ",\n"
        << "  \"wsm_root\": \"" << json_escape(r.wsm_root) << "\",\n"
        << "  \"storage_free_gb\": " << (r.storage_free_bytes / (1024ULL * 1024ULL * 1024ULL)) << ",\n"
        << "  \"kvm\": {\n"
        << "    \"device_present\": " << b(r.kvm.device_present) << ",\n"
        << "    \"device_usable\": " << b(r.kvm.device_usable) << ",\n"
        << "    \"failed_step\": \"" << json_escape(r.kvm.failed_step) << "\",\n"
        << "    \"error_detail\": \"" << json_escape(r.kvm.error_detail) << "\"\n"
        << "  },\n"
        << "  \"gpu\": {\n"
        << "    \"name\": \"" << json_escape(r.primary_gpu.name) << "\",\n"
        << "    \"vendor_id\": " << r.primary_gpu.vendor_id << ",\n"
        << "    \"device_id\": " << r.primary_gpu.device_id << "\n"
        << "  }\n"
        << "}";
    return oss.str();
}

namespace {

namespace fs = std::filesystem;

// The entries of dir, sorted; none on any error. increment(ec): a range-for's ++ can throw.
std::vector<fs::path> entries(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

bool has_module(const fs::path& rel_dir) {
    std::error_code ec;
    auto is_ko = [&](const fs::path& p) { return p.filename().string().rfind("nvidia.ko", 0) == 0 && fs::is_regular_file(p, ec); };
    // one level below kernel/nvidia-*: nvidia-595/bits/nvidia.ko.sig does not count
    for (const auto& d : entries(rel_dir / "kernel")) {
        if (d.filename().string().rfind("nvidia-", 0) != 0) continue;
        for (const auto& f : entries(d))
            if (is_ko(f)) return true;
    }
    for (const auto& f : entries(rel_dir / "updates/dkms"))
        if (is_ko(f)) return true;
    return false;
}

}  // namespace

NvidiaCheck check_nvidia(const NvidiaRoots& roots, const std::string& kernel_release,
                         const std::function<const char*(const char*)>& get_env) {
    NvidiaCheck c;
    c.kernel = kernel_release;
    std::error_code ec;
    for (const auto& d : entries(roots.sys / "bus/pci/devices")) {
        if (read_first_line(d / "vendor") == "0x10de" && read_first_line(d / "class").rfind("0x03", 0) == 0) {
            c.pci = d.filename().string();
            const auto control = read_first_line(d / "power/control"), status = read_first_line(d / "power/runtime_status");
            if (!control.empty() || !status.empty()) c.power = control + "/" + status;
            break;
        }
    }
    if (c.pci.empty()) { c.state = "none"; return c; }

    for (const auto& r : entries(roots.lib_modules))
        if (fs::is_directory(r, ec) && has_module(r)) c.module_kernels.push_back(r.filename().string());
    c.module = read_first_line(roots.sys / "module/nvidia/version");
    // Several glcore versions (an upgrade not yet cleaned up): the module's own wins, else the first.
    static const std::string pre = "libnvidia-glcore.so.";
    for (const auto& f : entries(roots.libdir)) {
        const auto n = f.filename().string();
        if (n.rfind(pre, 0) != 0) continue;
        if (c.userspace.empty() || n.substr(pre.size()) == c.module) c.userspace = n.substr(pre.size());
    }
    for (const char* n : {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DEVICE_SELECT",
                          "MESA_VK_DEVICE_SELECT", "DRI_PRIME", "__NV_PRIME_RENDER_OFFLOAD", "__VK_LAYER_NV_optimus"})
        if (get_env(n)) c.env_overrides.push_back(n);

    // A loaded module wins over the .ko search: it may live outside kernel/nvidia-* and updates/dkms.
    if (!c.module.empty()) c.state = !c.userspace.empty() && c.userspace != c.module ? "mismatch" : "ok";
    else if (!std::binary_search(c.module_kernels.begin(), c.module_kernels.end(), kernel_release)) c.state = "no-module";
    else c.state = "not-loaded";
    return c;
}

bool nvidia_line_fails(const NvidiaCheck& c, size_t i) {
    return i == 0 && (c.state == "no-module" || c.state == "mismatch");
}

std::vector<std::string> nvidia_doctor_lines(const NvidiaCheck& c) {
    std::vector<std::string> out;
    if (c.state == "none") return out;
    const std::string head = "NVIDIA " + c.pci + ": ";
    if (c.state == "no-module") {
        std::string ks;
        for (const auto& k : c.module_kernels) ks += (ks.empty() ? "" : ", ") + k;
        out.push_back(head + "no nvidia module for kernel " + c.kernel + " (modules for: " + (ks.empty() ? "none" : ks) +
                      "). Run: sudo apt install linux-generic-hwe-24.04 linux-modules-nvidia-580-generic-hwe-24.04 (kernel and module together), then reboot into the kernel that has one. VMs use the Intel GPU until then.");
    } else if (c.state == "not-loaded") {
        out.push_back(head + "the module for " + c.kernel + " is installed but not loaded. Reboot, or run: sudo modprobe nvidia_drm");
    } else if (c.state == "mismatch") {
        out.push_back(head + "kernel module " + c.module + ", userspace " + c.userspace + ". Reboot to load the matching module.");
    } else {
        out.push_back(head + "driver " + c.module + " on " + c.kernel + (c.power.empty() ? "" : ", power " + c.power));
    }
    for (const auto& n : c.env_overrides)
        out.push_back(n + " is set; it can hide or reorder Vulkan GPUs for reims. Unset it for quinced.");
    return out;
}

}  // namespace wsm::core
