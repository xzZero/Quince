#include "wsm/host_probe.hpp"

#include <fcntl.h>
#include <linux/kvm.h>
#include <sys/ioctl.h>
#include <sys/sysinfo.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <strings.h>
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
    const auto sp = std::filesystem::space(wsm_root, ec);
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

} // namespace wsm::core
