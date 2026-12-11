#pragma once
// What kind of drive a volume sits on, for the setup wizard's speed advice. macOS's
// install (and later every app launch) is thousands of small reads and writes: on a USB stick or
// a hard disk the 92 % step took 80 minutes instead of about 25 on NVMe (D: test, 2026-12-05).
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <filesystem>
#include <fstream>

#include <cstdint>
#include <string>

namespace wsm::runtime {

// "nvme", "ssd", "hdd", "usb" or "" (unknown) for the disk behind sysfs device maj:min.
// sys is "/sys" (a fake tree in tests). A partition resolves to its parent disk.
inline std::string drive_kind_of_dev(unsigned maj, unsigned min, const std::filesystem::path& sys = "/sys") {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dev = fs::canonical(sys / "dev/block" / (std::to_string(maj) + ":" + std::to_string(min)), ec);
    if (ec) return {};
    if (fs::exists(dev / "partition", ec)) dev = dev.parent_path();
    const fs::path root = fs::canonical(sys, ec);
    const std::string rel = dev.lexically_relative(root).generic_string();  // judge the sysfs part only
    if (rel.find("/usb") != std::string::npos) return "usb";
    if (dev.filename().string().rfind("nvme", 0) == 0) return "nvme";
    std::ifstream f(dev / "queue/rotational");
    std::string rot;
    if (!(f >> rot)) return {};
    return rot == "1" ? "hdd" : "ssd";
}

// Same, for the filesystem holding path.
inline std::string drive_kind(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return {};
    return drive_kind_of_dev(major(st.st_dev), minor(st.st_dev));
}

inline bool drive_kind_is_fast(const std::string& kind) { return kind == "nvme" || kind == "ssd"; }

}  // namespace wsm::runtime
