#include "wsm/drive_kind.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/vm_guest_detect.hpp"
#include <unistd.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#define CHECK(c) do { if (!(c)) { std::cerr << "CHECK FAILED line " << __LINE__ << ": " #c "\n"; return 1; } } while (0)

int main() {
    namespace fs = std::filesystem;
    const char* td = std::getenv("TMPDIR");
    const auto parent = fs::path(td ? td : ".");
    const auto base = parent / ("wsm-storage-test-" + std::to_string(getpid()));
    fs::remove_all(base);
    const auto root = base / "app", target = base / "data with spaces";
    fs::create_directories(root);
    std::string error;
    const auto tiny = [](const fs::path&) -> uint64_t { return 10; };   // below the limit: must refuse
    CHECK(!wsm::runtime::select_runtime_storage(root, target, error, tiny) && !fs::exists(root / "runtime/config/storage-path.txt"));
    const auto roomy = [](const fs::path&) -> uint64_t { return 100000000000ull; };   // never the host disk
    if (!wsm::runtime::select_runtime_storage(root, target, error, roomy)) { std::cerr << error << '\n'; return 1; }
    const auto vms = root / "runtime/reims-ctl/vms";
    for (auto suffix : {"runtime/reims-ctl/vms", "runtime/reims-ctl/installers", "cache/tmp"})
        CHECK(fs::is_symlink(root / suffix));
    CHECK(fs::read_symlink(vms) == fs::absolute(target / "vms"));
    std::ofstream(vms / "disk-test.txt") << "preserve";
    std::ofstream(root / "runtime/reims-ctl/installers/download-test.txt") << "download";
    std::ofstream(root / "cache/tmp/temporary-test.txt") << "temporary";
    CHECK(fs::exists(target / "vms/disk-test.txt") && fs::exists(target / "installers/download-test.txt") &&
          fs::exists(target / "tmp/temporary-test.txt") && wsm::runtime::runtime_storage_path(root) == target);
    CHECK(!wsm::runtime::select_runtime_storage(root, base / "other", error));
    CHECK(fs::exists(target / "vms/disk-test.txt"));
    const auto other_root = base / "existing-app";
    fs::create_directories(other_root / "runtime/reims-ctl/vms");
    std::ofstream(other_root / "runtime/reims-ctl/vms/existing.qcow2") << "untouched";
    CHECK(!wsm::runtime::select_runtime_storage(other_root, base / "refused", error));
    CHECK(fs::exists(other_root / "runtime/reims-ctl/vms/existing.qcow2"));
    CHECK(!wsm::runtime::select_runtime_storage(base / "unsafe", base / "unsafe/cache/tmp/child", error));
    CHECK(!wsm::runtime::select_runtime_storage(base / "rootcase", "/", error));
    CHECK(wsm::runtime::make_storage_link(base / "fresh-link", target) && fs::is_symlink(base / "fresh-link"));   // nothing there yet

    // drive_kind_of_dev on a fake sysfs.
    const auto sys = base / "sys";
    auto disk = [&](const char* dev, const char* path, const char* rot, const char* part) {
        const auto d = sys / "devices" / path;
        fs::create_directories(d / "queue");
        std::ofstream(d / "queue/rotational") << rot << "\n";
        fs::create_directories(sys / "dev/block");
        const auto link = sys / "dev/block" / dev;
        fs::create_symlink(fs::path("../../devices") / path / part, link);
        return d;
    };
    disk("259:0", "pci/nvme/nvme0/nvme0n1", "0", "");
    fs::create_directories(sys / "devices/pci/nvme/nvme0/nvme0n1/nvme0n1p1");
    std::ofstream(sys / "devices/pci/nvme/nvme0/nvme0n1/nvme0n1p1/partition") << "1\n";
    fs::create_symlink("../../devices/pci/nvme/nvme0/nvme0n1/nvme0n1p1", sys / "dev/block/259:1");
    disk("8:0", "pci/ata1/host0/block/sda", "1", "");
    disk("8:16", "pci/ata2/host1/block/sdb", "0", "");
    disk("8:32", "pci/usb1/1-1/host6/block/sdc", "0", "");
    CHECK(wsm::runtime::drive_kind_of_dev(259, 0, sys) == "nvme");
    CHECK(wsm::runtime::drive_kind_of_dev(259, 1, sys) == "nvme");  // partition resolves to its disk
    CHECK(wsm::runtime::drive_kind_of_dev(8, 0, sys) == "hdd");
    CHECK(wsm::runtime::drive_kind_of_dev(8, 16, sys) == "ssd");
    CHECK(wsm::runtime::drive_kind_of_dev(8, 32, sys) == "usb");
    CHECK(wsm::runtime::drive_kind_of_dev(1, 1, sys).empty());
    CHECK(wsm::runtime::drive_kind("/nonexistent/quince").empty());
    CHECK(wsm::runtime::drive_kind_is_fast("nvme") && !wsm::runtime::drive_kind_is_fast("hdd"));

    // C2: mountinfo parsing (escapes, read-only, the source after " - "), and the mount holding a path.
    std::ofstream(base / "mountinfo") <<
        "22 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw\n"
        "30 22 0:40 / /mnt/my\\040data rw shared:9 master:2 - btrfs /dev/nvme0n1p3 rw,ssd\n"
        "31 22 7:0 / /snap/core/1 ro,nodev - squashfs /dev/loop0 ro\n"
        "32 22 0:25 / /run rw - tmpfs tmpfs rw\n"
        "garbage\n";
    const auto mounts = wsm::runtime::read_mounts(base / "mountinfo");
    CHECK(mounts.size() == 4);
    CHECK(mounts[1].point == "/mnt/my data" && mounts[1].source == "/dev/nvme0n1p3" && !mounts[1].read_only);
    CHECK(mounts[2].read_only && mounts[3].source == "tmpfs");
    CHECK(wsm::runtime::mount_point_of("/mnt/my data/vms", mounts) == "/mnt/my data");
    CHECK(wsm::runtime::mount_point_of("/mnt/my datax", mounts) == "/");
    CHECK(wsm::runtime::mount_point_of("/home/u", mounts) == "/");
    CHECK(wsm::runtime::source_drive_kind("tmpfs").empty());
    std::string fast_kind = "x";
    uint64_t fast_free = 1;
    CHECK(wsm::runtime::faster_drive_with_space("/", 1, &fast_kind, &fast_free, {{"/run", "tmpfs", false}}).empty() &&
          fast_kind.empty() && fast_free == 0);

    // host_vm_product on a fake DMI tree.
    fs::create_directories(base / "dmi");
    std::ofstream(base / "dmi/sys_vendor") << "QEMU\n";
    std::ofstream(base / "dmi/product_name") << "Standard PC (Q35 + ICH9, 2009)\n";
    CHECK(wsm::runtime::host_vm_product(base / "dmi") == "QEMU/KVM");
    std::ofstream(base / "dmi/sys_vendor", std::ios::trunc) << "Dell Inc.\n";
    std::ofstream(base / "dmi/product_name", std::ios::trunc) << "Precision 5520\n";
    CHECK(wsm::runtime::host_vm_product(base / "dmi").empty());
    CHECK(wsm::runtime::host_vm_product(base / "nodmi").empty());

    CHECK(base.parent_path() == parent && base.filename().string().rfind("wsm-storage-test-", 0) == 0);
    fs::remove_all(base);  // removes the symlinks, not their targets' contents outside base
    std::cout << "PASS: VM, installer and temporary files redirected; existing runtime and unsafe targets protected\n";
}
