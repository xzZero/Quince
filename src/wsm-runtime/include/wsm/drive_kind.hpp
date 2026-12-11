#pragma once
// What kind of drive a volume sits on, for the setup wizard's speed advice. macOS's
// install (and later every app launch) is thousands of small reads and writes: on a USB stick or
// a hard disk the 92 % step took 80 minutes instead of about 25 on NVMe (D: test, 2026-12-05).
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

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

struct MountEntry {
    std::string point, source;   // mount point; device (or "tmpfs", ...) after mountinfo's " - fstype"
    bool read_only = false;
};

// /proc/self/mountinfo's mounts, octal escapes (\040 for a space) decoded.
inline std::vector<MountEntry> read_mounts(const std::filesystem::path& mountinfo = "/proc/self/mountinfo") {
    auto unescape = [](const std::string& f) {
        std::string out;
        for (size_t i = 0; i < f.size(); ++i) {
            if (f[i] == '\\' && i + 3 < f.size() && std::isdigit(static_cast<unsigned char>(f[i + 1]))) {
                out.push_back(static_cast<char>(std::stoi(f.substr(i + 1, 3), nullptr, 8)));
                i += 3;
            } else {
                out.push_back(f[i]);
            }
        }
        return out;
    };
    std::vector<MountEntry> mounts;
    std::ifstream in(mountinfo);
    for (std::string line; std::getline(in, line);) {
        std::istringstream fields(line);
        std::vector<std::string> f;
        for (std::string w; fields >> w;) f.push_back(w);
        const auto dash = std::find(f.begin(), f.end(), "-");
        if (f.size() < 6 || dash == f.end() || f.end() - dash < 3) continue;
        MountEntry m{unescape(f[4]), unescape(*(dash + 2)), false};
        std::istringstream opts(f[5]);
        for (std::string o; std::getline(opts, o, ',');) m.read_only = m.read_only || o == "ro";
        mounts.push_back(m);
    }
    return mounts;
}

// The mount point holding path: its longest mount-point prefix ("" when none matches).
inline std::string mount_point_of(const std::filesystem::path& path, const std::vector<MountEntry>& mounts) {
    std::string best;
    for (const auto& m : mounts) {
        const auto rel = path.lexically_relative(m.point);
        const bool inside = !rel.empty() && *rel.begin() != "..";
        if (inside && m.point.size() >= best.size()) best = m.point;
    }
    return best;
}

// drive_kind_of_dev of the block device a mount comes from ("" for a non-device source).
inline std::string source_drive_kind(const std::string& source) {
    struct stat st{};
    if (source.rfind("/dev/", 0) != 0 || stat(source.c_str(), &st) != 0 || !S_ISBLK(st.st_mode)) return {};
    return drive_kind_of_dev(major(st.st_rdev), minor(st.st_rdev));
}

// Same, for the filesystem holding path. btrfs (and others on an anonymous st_dev without a sysfs
// node) resolve through the mount's source device.
inline std::string drive_kind(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return {};
    if (auto kind = drive_kind_of_dev(major(st.st_dev), minor(st.st_dev)); !kind.empty()) return kind;
    const auto mounts = read_mounts();
    std::error_code ec;   // canonical: a storage folder behind a symlink is judged by its target
    const auto point = mount_point_of(std::filesystem::weakly_canonical(path, ec), mounts);
    for (auto it = mounts.rbegin(); it != mounts.rend(); ++it)   // the last mount on a point is the visible one
        if (it->point == point) return source_drive_kind(it->source);
    return {};
}

inline bool drive_kind_is_fast(const std::string& kind) { return kind == "nvme" || kind == "ssd"; }

// The fastest other writable block-device filesystem with at least `needed` bytes free ("" if
// none) whose mount point this user can write: NVMe before SATA SSD, then the most free space.
// Returns its mount point.
inline std::string faster_drive_with_space(const std::string& current, uint64_t needed, std::string* kind_out = nullptr,
                                           uint64_t* free_out = nullptr, const std::vector<MountEntry>& mounts = read_mounts()) {
    std::string best, best_kind;
    uint64_t best_free = 0;
    struct stat cur{};
    const bool have_cur = stat(current.c_str(), &cur) == 0;
    for (const auto& m : mounts) {
        if (m.read_only || m.point == current || access(m.point.c_str(), W_OK) != 0) continue;
        struct stat st{};
        if (stat(m.point.c_str(), &st) != 0 || (have_cur && st.st_dev == cur.st_dev)) continue;   // same filesystem
        const std::string kind = source_drive_kind(m.source);
        if (!drive_kind_is_fast(kind)) continue;
        struct statvfs v{};
        if (statvfs(m.point.c_str(), &v) != 0) continue;
        const uint64_t free_bytes = static_cast<uint64_t>(v.f_bavail) * v.f_frsize;
        if (free_bytes < needed) continue;
        const bool better = best.empty() || (kind == "nvme" && best_kind != "nvme") ||
                            (kind == best_kind && free_bytes > best_free);
        if (better) { best = m.point; best_kind = kind; best_free = free_bytes; }
    }
    if (kind_out) *kind_out = best_kind;
    if (free_out) *free_out = best_free;
    return best;
}

}  // namespace wsm::runtime
