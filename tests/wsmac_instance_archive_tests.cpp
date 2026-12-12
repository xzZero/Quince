// P3 L2, P4 A1: registering a VM in Quince's reims-ctl registry, and exporting and importing an
// instance as a tar written by GNU tar. No secrets travel; every archive is hostile input: names,
// types, sizes, links and checksums are checked.
#include "wsm/instance_archive.hpp"
#include "wsm/reims_runner.hpp"

#include <nlohmann/json.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

static unsigned mode_of(const fs::path& p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0xffffu;
}

// A qcow2 v3 header: magic, version, backing file offset at 8, virtual size at 24, incompatible features at 72.
static std::string qcow2(uint64_t backing_offset = 0, uint64_t incompatible = 0, uint64_t virtual_size = 0) {
    std::string h(104, '\0');
    h.replace(0, 4, "QFI\xfb");
    h[7] = 3;
    for (int i = 0; i < 8; ++i) {
        h[8 + i] = static_cast<char>(backing_offset >> (56 - 8 * i));
        h[24 + i] = static_cast<char>(virtual_size >> (56 - 8 * i));
        h[72 + i] = static_cast<char>(incompatible >> (56 - 8 * i));
    }
    return h;
}

// One ustar member (type '0' file, '1' hard link, '2' symlink), padded to 512 bytes (M1). GNU tar reads ustar.
static std::string tar_entry(const std::string& name, char type, const std::string& data, const std::string& link = "") {
    std::string h(512, '\0');
    h.replace(0, name.size(), name);
    std::snprintf(&h[100], 8, "%07o", 0644);
    std::snprintf(&h[108], 8, "%07o", 0);
    std::snprintf(&h[116], 8, "%07o", 0);
    std::snprintf(&h[124], 12, "%011o", static_cast<unsigned>(type == '0' ? data.size() : 0));
    std::snprintf(&h[136], 12, "%011o", 0);
    h[156] = type;
    h.replace(157, link.size(), link);
    h.replace(257, 8, std::string("ustar\0" "00", 8));
    std::memset(&h[148], ' ', 8);
    unsigned sum = 0;
    for (unsigned char c : h) sum += c;
    std::snprintf(&h[148], 8, "%06o", sum);   // six digits, NUL, then the space already there
    std::string body = type == '0' ? data : "";
    body.resize((body.size() + 511) / 512 * 512, '\0');
    return h + body;
}

// What qemu-img info --output=json says, per image file name (security review H1).
static std::string info_json = "{\"format\":\"qcow2\",\"virtual-size\":1048576,\"format-specific\":{\"type\":\"qcow2\",\"data\":{}}}";
static bool fake_info(const fs::path&, std::string& json, std::string&) { json = info_json; return true; }

static const std::vector<std::string> members6 = {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml", "wsmac-instance.json"};

static int run(const fs::path& root) {
    using namespace wsm::runtime;
    std::string err;
    constexpr uint64_t kMax = 2ull << 40;   // resources.maxDiskSize default

    // register_vm: one [[vm]] table appended; the existing bytes stay as they are.
    const fs::path reg = root / "vms.toml";
    const std::string original = "[[vm]]\nname = \"quince-default\"\ndir = '" + (root / "vms/quince-default").string() + "'\n";
    std::ofstream(reg, std::ios::binary) << original;
    CHECK(register_vm(reg, "copy-1", root / "vms/copy-1", err));
    const std::string after = slurp(reg);
    CHECK(after.rfind(original, 0) == 0);
    CHECK(after.find("[[vm]]\nname = \"copy-1\"\ndir = '" + (root / "vms/copy-1").string() + "'\n") != std::string::npos);
    CHECK(!register_vm(reg, "quince-default", root / "x", err) && slurp(reg) == after);   // duplicate
    CHECK(!register_vm(reg, "copy-2", root / "a\"b", err) && slurp(reg) == after);
    CHECK(!register_vm(reg, "copy-2", root / "a'b", err) && slurp(reg) == after);
    CHECK(!register_vm(reg, "Bad", root / "x", err) && slurp(reg) == after);
    // L-810: reims-ctl saves an empty registry as "vm = []"; a [[vm]] table after it is a duplicate key.
    std::ofstream(reg, std::ios::binary | std::ios::trunc) << "vm = []\n";
    CHECK(register_vm(reg, "copy-3", root / "vms/copy-3", err));
    CHECK(slurp(reg) == "[[vm]]\nname = \"copy-3\"\ndir = '" + (root / "vms/copy-3").string() + "'\n");
    // L-810 I1: a registry that exists but can't be read is refused and left as it is.
    const std::string three = slurp(reg);
    if (::getuid() != 0) {
        fs::permissions(reg, fs::perms::none);
        CHECK(!register_vm(reg, "copy-4", root / "vms/copy-4", err) && !err.empty());
        fs::permissions(reg, fs::perms::owner_read | fs::perms::owner_write);
        CHECK(slurp(reg) == three);
    }
    // Minor 4: the file's mode stays; a registry that is a symlink stays one, its target replaced; no temp file is left.
    fs::permissions(reg, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read);
    const fs::path link = root / "vms-link.toml";
    fs::create_symlink(reg, link);
    CHECK(register_vm(link, "copy-5", root / "vms/copy-5", err));
    CHECK(fs::is_symlink(link) && mode_of(reg) == 0640 && slurp(reg).find("name = \"copy-5\"") != std::string::npos);
    for (const auto& e : fs::directory_iterator(root)) CHECK(e.path().filename().string().find(".quince-") == std::string::npos);

    // L-810 I2: the folder of an instance comes from Quince's own record, never from an unmarked registry entry.
    {
        const fs::path rc = root / "rc";
        fs::create_directories(rc);
        setenv("REIMS_CTL_CONFIG_DIR", rc.c_str(), 1);
        const fs::path elsewhere = root / "elsewhere";
        std::ofstream(rc / "vms.toml") << "[[vm]]\nname = \"ext-1\"\ndir = '" << elsewhere.string() << "'\n"
                                       << "\n[[vm]]\nname = \"old-1\"\ndir = '" << elsewhere.string() << "'\n"
                                       << "\n[[vm]]\nname = \"old-2\"\ndir = 'relative/dir'\n"
                                       << "\n[[vm]]\nname = \"rec-1\"\ndir = '" << elsewhere.string() << "'\n";
        const auto ext = *vm_paths(root, "ext-1");
        CHECK(ext.vm_dir() == root / "runtime/reims-ctl/vms/ext-1" && instance_dir_conflict(ext).empty());   // unmarked: not followed
        const auto old1 = *vm_paths(root, "old-1"), old2 = *vm_paths(root, "old-2");
        CHECK(mark_in_place(old1, err) && mark_in_place(old2, err));   // marks from before the folder record ("1")
        CHECK(old1.vm_dir() == elsewhere && instance_dir_conflict(old1).empty());   // falls back to an absolute entry
        CHECK(old2.vm_dir() == root / "runtime/reims-ctl/vms/old-2");   // never a relative one
        for (const char* bad : {"", "relative/dir\n"}) {   // an empty or relative record: as if there were none
            std::ofstream(instance_dir_mark(old1), std::ios::trunc) << bad;
            CHECK(old1.vm_dir() == elsewhere);
        }
        fs::remove(instance_dir_mark(old1));
        const auto rec = *vm_paths(root, "rec-1");
        CHECK(record_instance_dir(rec, elsewhere, err) && rec.vm_dir() == elsewhere && instance_dir_conflict(rec).empty());
        CHECK(record_instance_dir(rec, root / "mine", err) && rec.vm_dir() == root / "mine");
        CHECK(instance_dir_conflict(rec).find("Quince recorded " + (root / "mine").string()) != std::string::npos);   // mismatch: refused
        CHECK(!record_instance_dir(rec, "relative", err) && rec.vm_dir() == root / "mine");
        for (const auto& e : fs::directory_iterator(rec.config_dir())) CHECK(e.path().filename().string().find(".quince-") == std::string::npos);   // temp + rename
        // Minor 6: an old mark whose registry can't be read counts as running (fail closed).
        CHECK(!running_instance(root));
        if (::getuid() != 0) {
            fs::permissions(rc / "vms.toml", fs::perms::none);
            const auto r = running_instance(root);
            CHECK(r == std::optional<std::string>("old-1") || r == std::optional<std::string>("old-2"));
            fs::permissions(rc / "vms.toml", fs::perms::owner_read | fs::perms::owner_write);
        }
        unsetenv("REIMS_CTL_CONFIG_DIR");
        fs::remove_all(old1.config_dir());
        fs::remove_all(old2.config_dir());
        fs::remove_all(rec.config_dir());
    }

    // members_exact: exactly the six, nothing outside the folder, no duplicate. Alpha T2: OVMF_CODE.fd
    // is one, since the imported vm.toml boots from it.
    CHECK(archive_members_ok(members6, err));
    auto with = [&](std::string extra) { auto v = members6; v.push_back(std::move(extra)); return v; };
    CHECK(!archive_members_ok(with("../evil"), err));
    CHECK(!archive_members_ok(with("/etc/passwd"), err));
    CHECK(!archive_members_ok(with("C:\\x"), err));
    CHECK(!archive_members_ok(with("guest/id_ed25519"), err));
    CHECK(!archive_members_ok(with("vm.toml"), err));   // a duplicate vm.toml
    CHECK(!archive_members_ok({"disk.qcow2"}, err));   // incomplete

    // Export a stopped instance with small fake files.
    const auto vm = *vm_paths(root, "src-1");
    fs::create_directories(vm.vm_dir());
    std::ofstream(vm.vm_dir() / "disk.qcow2", std::ios::binary) << qcow2() << "disk";
    std::ofstream(vm.vm_dir() / "opencore.qcow2", std::ios::binary) << qcow2() << "oc";
    std::ofstream(vm.vm_dir() / "OVMF_VARS.fd", std::ios::binary) << "vars";
    std::ofstream(vm.vm_dir() / "OVMF_CODE.fd", std::ios::binary) << "code";
    // A hostile vm.toml (H1): host paths, environment, QEMU arguments and an out-of-range size.
    std::ofstream(vm.vm_dir() / "vm.toml", std::ios::binary)
        << "name = \"src-1\"\nprofile = \"q35-x86_64\"\ncpus = 6\nmemory_mib = 999999\ndisk = '/home/victim/x.img'\n"
           "disk_format = \"raw\"\nextra_args = [\"-drive\", \"file=/evil\"]\n[gpu]\ndriver_file = '/host/share/icd.json'\n"
           "[network]\nenabled = true\nmac = \"52:54:00:12:34:56\"\nssh_port = 54223\n"
           "[q35]\nopencore = '/oc.img'\nfirmware_code = '/code.fd'\nfirmware_vars = '/vars.fd'\n"
           "[extra_env]\nVK_DRIVER_FILES = '/host/share/icd.json'\n[[usb]]\nid = \"1234:5678\"\n";
    std::ofstream(vm.vm_dir() / "qemu.log", std::ios::binary) << "not exported";
    // no_share_in_export: a shares file in the root and the instance's guest/ dir never travel.
    std::ofstream(root / "shares.json", std::ios::binary) << "{\"shares\":[\"/home/u\"]}";
    fs::create_directories(vm.guest_dir());
    std::ofstream(vm.guest_dir() / "id_ed25519", std::ios::binary) << "PRIVATE KEY (test)";
    int compacted = 0;
    const Compact copy = [&](const fs::path& src, const fs::path& dst, std::string&) {
        ++compacted;
        return fs::copy_file(src, dst);
    };
    const fs::path tar = root / "out.tar";
    CHECK(export_instance(vm, "tahoe", tar, copy, err));
    CHECK(compacted == 1 && fs::exists(tar) && !fs::exists(root / "out.tar.part"));
    std::vector<std::string> listed;
    CHECK(list_archive(tar, listed, err));
    CHECK(std::set<std::string>(listed.begin(), listed.end()) == std::set<std::string>(members6.begin(), members6.end()) && listed.size() == 6);
    // export_tar_portable: pax, owner 0/0, mode -rw-------.
    std::string tv;
    CHECK(run_tar({"--list", "--verbose", "--numeric-owner", "-f", tar.string()}, err, &tv));
    const auto tv_line = [&](const std::string& n) {
        std::istringstream in(tv);
        for (std::string l; std::getline(in, l);)
            if (l.size() > n.size() && l.compare(l.size() - n.size() - 1, std::string::npos, " " + n) == 0) return l;
        return std::string();
    };
    for (const auto& n : members6) CHECK(tv_line(n).rfind("-rw------- 0/0 ", 0) == 0);
    CHECK(slurp(tar).find("PaxHeaders") != std::string::npos);
    CHECK(tv.find("shares") == std::string::npos && tv.find("guest") == std::string::npos && tv.find("id_ed25519") == std::string::npos);
    std::vector<ArchiveMember> verbose;
    CHECK(list_archive_verbose(tar, verbose, err) && verbose.size() == 6);
    for (const auto& m : verbose)
        CHECK(m.type == '-' && (m.name == "wsmac-instance.json" || m.size == fs::file_size(vm.vm_dir() / m.name)));
    CHECK(!export_instance(vm, "tahoe", tar, copy, err) && err == "The file already exists.");
    CHECK(!export_instance(vm, "tahoe", root / "out.zip", copy, err));
    CHECK(!export_instance(vm, "tahoe", root / "missing" / "x.tar", copy, err));
    // The export is 0600 from its first byte (tar writes into Quince's own .part), and a .part
    // planted as a symlink is refused, its target untouched and the link left alone.
    CHECK(mode_of(tar) == 0600);
    {
        const fs::path planted = root / "planted.tar", target = root / "planted-target.txt";
        std::ofstream(target, std::ios::binary) << "keep";
        fs::create_symlink(target, planted.string() + ".part");
        CHECK(!export_instance(vm, "tahoe", planted, copy, err));
        CHECK(slurp(target) == "keep" && fs::is_symlink(planted.string() + ".part") && !fs::exists(planted));
        fs::remove(planted.string() + ".part");
    }
    CHECK(!fs::exists(root / (".quince-export-" + std::to_string(getpid()) + "-src-1")));

    // Import it as copy-1: a fresh vm.toml from Quince's template; only range-checked cpus and memory
    // come from the export (H1). L-320: the MAC is new and the SSH port is the caller's, never the source's.
    const fs::path dir = root / "vms" / "copy-1";
    CHECK(import_instance(tar, "copy-1", dir, fake_info, 54300, err, kMax));
    const std::string toml = slurp(dir / "vm.toml");
    CHECK(toml.find("name = \"copy-1\"") != std::string::npos && toml.find("src-1") == std::string::npos);
    CHECK(toml.find("cpus = 6\n") != std::string::npos && toml.find("memory_mib = 5120\n") != std::string::npos);
    CHECK(toml.find("52:54:00:12:34:56") == std::string::npos && toml.find("54223") == std::string::npos);
    CHECK(toml.find("mac = \"52:54:00:") != std::string::npos && toml.find("ssh_port = 54300\n") != std::string::npos);
    for (const auto& n : members6) CHECK(mode_of(dir / n) == 0600);
    // L-320: the export's macOS when Quince knows the slug; "" otherwise (never a Tahoe default).
    CHECK(exported_macos(dir) == "tahoe");
    const std::string meta_before = slurp(dir / "wsmac-instance.json");
    CHECK(meta_before.find("\"sha256\":{") != std::string::npos);
    for (const char* m : {R"({"format":1,"macos":"","exported_from":"x"})", R"({"format":1,"macos":"../x"})", R"({"format":1})", "not json"}) {
        std::ofstream(dir / "wsmac-instance.json", std::ios::binary | std::ios::trunc) << m;
        CHECK(exported_macos(dir).empty());
    }
    std::ofstream(dir / "wsmac-instance.json", std::ios::binary | std::ios::trunc) << R"({"format":1,"macos":"sonoma"})";
    CHECK(exported_macos(dir) == "sonoma" && exported_macos(root / "missing").empty());
    std::ofstream(dir / "wsmac-instance.json", std::ios::binary | std::ios::trunc) << meta_before;
    CHECK(toml.find("disk = \"disk.qcow2\"") != std::string::npos && toml.find("opencore = \"opencore.qcow2\"") != std::string::npos);
    CHECK(toml.find("firmware_vars = \"OVMF_VARS.fd\"") != std::string::npos && toml.find("firmware_code = \"OVMF_CODE.fd\"") != std::string::npos);
    CHECK(slurp(dir / "OVMF_CODE.fd") == "code");
    for (const char* bad : {"victim", "raw", "evil", "extra_args", "driver_file", "host", "VK_", "/oc.img", "usb"})
        CHECK(toml.find(bad) == std::string::npos);
    CHECK(slurp(dir / "disk.qcow2") == qcow2() + "disk" && fs::exists(dir / "OVMF_VARS.fd"));
    CHECK(!import_instance(tar, "copy-2", dir, fake_info, 54300, err, kMax));   // a folder that is not empty

    // checksum_mismatch_refused: one byte of vm.toml's data block flipped inside the tar.
    {
        std::string bytes = slurp(tar);
        bool flipped = false;
        for (size_t at = 0; at + 1024 <= bytes.size() && !flipped; at += 512)
            if (std::strcmp(&bytes[at], "vm.toml") == 0 && bytes[at + 156] == '0') { bytes[at + 512] ^= 0x20; flipped = true; }
        CHECK(flipped);
        const fs::path tampered = root / "tampered.tar";
        std::ofstream(tampered, std::ios::binary) << bytes;
        const fs::path d = root / "vms" / "sum-1";
        CHECK(!import_instance(tampered, "sum-1", d, fake_info, 54300, err, kMax));
        CHECK(err == "The export is damaged: vm.toml doesn't match its checksum." && !fs::exists(d));
    }
    // L-407: damage is found as the members stream out. disk.qcow2 is the first member: a flipped byte
    // in it stops the extraction before opencore.qcow2 (the next one) is written.
    {
        std::string bytes = slurp(tar);
        bool flipped = false;
        for (size_t at = 0; at + 1024 <= bytes.size() && !flipped; at += 512)
            if (std::strcmp(&bytes[at], "disk.qcow2") == 0 && bytes[at + 156] == '0') { bytes[at + 512 + 4] ^= 0x20; flipped = true; }
        CHECK(flipped);
        const fs::path damaged = root / "damaged.tar", d = root / "vms" / "early-1";
        std::ofstream(damaged, std::ios::binary) << bytes;
        std::vector<ArchiveMember> members;
        CHECK(list_archive_verbose(damaged, members, err) && members.size() == 6 && members[0].name == "disk.qcow2");
        std::map<std::string, std::string> want, sums;
        const auto recorded = nlohmann::json::parse(meta_before).at("sha256");
        for (const auto& [n, h] : recorded.items()) want[n] = h.get<std::string>();
        CHECK(want.size() == 5);
        fs::create_directories(d);
        CHECK(!extract_members(damaged, d, members, want, sums, err));
        CHECK(err == "The export is damaged: disk.qcow2 doesn't match its checksum.");
        CHECK(fs::exists(d / "disk.qcow2") && !fs::exists(d / "opencore.qcow2"));
        fs::remove_all(d);
        CHECK(!import_instance(damaged, "early-1", d, fake_info, 54300, err, kMax));
        CHECK(err == "The export is damaged: disk.qcow2 doesn't match its checksum." && !fs::exists(d));
        // The undamaged export: every member streams out with the hashes the manifest records.
        fs::create_directories(d);
        CHECK(list_archive_verbose(tar, members, err) && extract_members(tar, d, members, want, sums, err));
        for (const auto& [n, h] : want) CHECK(sums.at(n) == h);
        CHECK(slurp(d / "disk.qcow2") == qcow2() + "disk");
        fs::remove_all(d);
        // More data than listed: the last member listed one byte short.
        auto shorter = members;
        shorter.back().size -= 1;
        fs::create_directories(d);
        CHECK(!extract_members(tar, d, shorter, want, sums, err) && err == "The export is damaged: it holds more data than listed.");
        fs::remove_all(d);
        // tar fails after all the listed data: a tar without wsmac-instance.json (tar is asked for all six).
        const fs::path five = root / "five.tar";
        CHECK(run_tar({"-cf", five.string(), "-C", dir.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml"}, err));
        CHECK(list_archive_verbose(five, members, err) && members.size() == 5);
        fs::create_directories(d);
        CHECK(!extract_members(five, d, members, {}, sums, err));
        CHECK(err.rfind("tar failed: ", 0) == 0 && err.find("wsmac-instance.json") != std::string::npos);
        fs::remove_all(d);
        // A cut-off export (a third of its bytes, mid-block) is refused before anything is written.
        const fs::path cut = root / "cut.tar";
        std::ofstream(cut, std::ios::binary) << slurp(tar).substr(0, fs::file_size(tar) / 3);
        CHECK(!import_instance(cut, "early-1", d, fake_info, 54300, err, kMax));
        CHECK(err == "The export is damaged: the file ends early." && !fs::exists(d));
    }

    // qcow2 members that make QEMU open another host file are refused, and nothing is left behind.
    const auto stage_tar = [&](const std::string& tag, const std::string& disk, const std::string& oc,
                               const std::string& meta = "{\"format\":1,\"macos\":\"tahoe\",\"exported_from\":\"x\"}") {
        const fs::path st = root / ("stage-" + tag);
        fs::create_directories(st);
        std::ofstream(st / "disk.qcow2", std::ios::binary) << disk;
        std::ofstream(st / "opencore.qcow2", std::ios::binary) << oc;
        std::ofstream(st / "OVMF_VARS.fd", std::ios::binary) << "vars";
        std::ofstream(st / "OVMF_CODE.fd", std::ios::binary) << "code";
        std::ofstream(st / "vm.toml", std::ios::binary) << "name = \"x\"\n";
        std::ofstream(st / "wsmac-instance.json", std::ios::binary) << meta;
        const fs::path t = root / (tag + ".tar");
        std::string e;
        run_tar({"-cf", t.string(), "-C", st.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml", "wsmac-instance.json"}, e);
        return t;
    };
    // backing_file_refused: a backing file or external data file in the header or in qemu-img's view.
    const fs::path bad_dir = root / "vms" / "bad";
    CHECK(!import_instance(stage_tar("backing", qcow2(512), qcow2()), "bad", bad_dir, fake_info, 54300, err, kMax) && !fs::exists(bad_dir));
    CHECK(!import_instance(stage_tar("datafile", qcow2(), qcow2(0, 4)), "bad", bad_dir, fake_info, 54300, err, kMax) && !fs::exists(bad_dir));
    CHECK(!import_instance(stage_tar("notqcow", "raw", qcow2()), "bad", bad_dir, fake_info, 54300, err, kMax) && !fs::exists(bad_dir));
    // wsmac_export_accepted: a format-1 json without "sha256" imports.
    const fs::path good = stage_tar("good", qcow2(), qcow2());
    CHECK(import_instance(good, "ok-1", root / "vms" / "ok-1", fake_info, 54300, err, kMax));
    CHECK(import_instance(good, "w-1", root / "vms" / "w-1", fake_info, 54300, err, kMax));
    // A present but malformed "sha256" is not an export of ours or WSMac's.
    for (const char* meta : {R"({"format":1,"macos":"tahoe","sha256":"x"})", R"({"format":1,"macos":"tahoe","sha256":{"vm.toml":"00"}})"}) {
        CHECK(!import_instance(stage_tar("badsum", qcow2(), qcow2(), meta), "bad", bad_dir, fake_info, 54300, err, kMax));
        CHECK(err == "This isn't a Quince or WSMac export." && !fs::exists(bad_dir));
        fs::remove_all(root / "stage-badsum");
        fs::remove(root / "badsum.tar");
    }
    for (const char* j : {"{\"format\":\"qcow2\",\"backing-filename\":\"/home/u/.ssh/id_ed25519\"}",
                          "{\"format\":\"qcow2\",\"full-backing-filename\":\"/x\"}",
                          "{\"format\":\"qcow2\",\"format-specific\":{\"type\":\"qcow2\",\"data\":{\"data-file\":\"/x\"}}}",
                          "{\"format\":\"qcow2\",\"virtual-size\":4398046511104}",   // 4 TiB > maxDiskSize
                          "{\"format\":\"raw\"}", "not json"}) {
        info_json = j;
        CHECK(!import_instance(good, "bad", bad_dir, fake_info, 54300, err, kMax) && !fs::exists(bad_dir));
    }
    const ImageInfo failing = [](const fs::path&, std::string&, std::string& e) { e = "qemu-img failed"; return false; };
    CHECK(!import_instance(good, "bad", bad_dir, failing, 54300, err, kMax) && !fs::exists(bad_dir));
    // The real info text: fake_qemu_img reads the header's virtual size, spawned without a shell.
    const ImageInfo qemu_img = [](const fs::path& image, std::string& json, std::string& e) {
        const auto r = run_reims(WSMAC_FAKE_QEMU_IMG, fs::path(image).parent_path().string(), "info --output=json \"" + image.string() + "\"",
                                 std::chrono::minutes(1));
        json = r.output;
        if (r.exit_code != 0) e = "qemu-img failed";
        return r.exit_code == 0;
    };
    CHECK(import_instance(stage_tar("small", qcow2(0, 0, 64ull << 30), qcow2()), "vs-1", root / "vms" / "vs-1", qemu_img, 54300, err, kMax));
    CHECK(!import_instance(stage_tar("huge", qcow2(0, 0, 3ull << 40), qcow2()), "bad", bad_dir, qemu_img, 54300, err, kMax) && !fs::exists(bad_dir));

    // A newer export format is refused, and nothing is left behind.
    const fs::path stage = root / "stage2";
    fs::create_directories(stage);
    for (const auto& n : members6) std::ofstream(stage / n, std::ios::binary) << "x";
    std::ofstream(stage / "wsmac-instance.json", std::ios::binary) << "{\"format\":2,\"macos\":\"tahoe\",\"exported_from\":\"x\"}";
    const fs::path tar2 = root / "v2.tar";
    CHECK(run_tar({"-cf", tar2.string(), "-C", stage.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml",
                   "wsmac-instance.json"}, err));
    const fs::path dir2 = root / "vms" / "copy-2";
    CHECK(!import_instance(tar2, "copy-2", dir2, fake_info, 54300, err, kMax) && err == "This export needs a newer Quince.");
    CHECK(!fs::exists(dir2));

    // Not a tar: a gzip file (no "ustar" at 257) and a FIFO (which would block the job) are refused
    // before tar reads them.
    {
        const fs::path gz = root / "x.tar.gz";
        // copy-1 holds sha256 sums, so the gzip is longer than one 512-byte block.
        CHECK(run_tar({"-czf", gz.string(), "-C", (root / "vms" / "copy-1").string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd",
                       "vm.toml", "wsmac-instance.json"}, err));
        CHECK(!import_instance(gz, "gz-1", root / "vms/gz-1", fake_info, 54300, err, kMax) && err == "This isn't a Quince or WSMac export.");
        CHECK(!fs::exists(root / "vms/gz-1"));
        const fs::path fifo = root / "fifo.tar";
        CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
        CHECK(!import_instance(fifo, "ff-1", root / "vms/ff-1", fake_info, 54300, err, kMax) && !fs::exists(root / "vms/ff-1"));
        const fs::path link = root / "link.tar";
        fs::create_symlink(good, link);
        CHECK(!import_instance(link, "ln-1", root / "vms/ln-1", fake_info, 54300, err, kMax) && !fs::exists(root / "vms/ln-1"));
    }
    // The import folder is made private.
    CHECK(mode_of(root / "vms" / "ok-1") == 0700);

    // An unexpected member is refused before anything is extracted.
    std::ofstream(stage / "extra.txt", std::ios::binary) << "x";
    const fs::path tar3 = root / "extra.tar";
    CHECK(run_tar({"-cf", tar3.string(), "-C", stage.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml",
                   "wsmac-instance.json", "extra.txt"}, err));
    const fs::path dir3 = root / "vms" / "copy-3";
    CHECK(!import_instance(tar3, "copy-3", dir3, fake_info, 54300, err, kMax) && !fs::exists(dir3));

    // link_members_refused (M1): only regular-file members. A symlink or hard link named like a member
    // is refused before anything is extracted, and the file it points at is untouched.
    info_json = "{\"format\":\"qcow2\"}";
    const fs::path victim = root / "victim.txt";
    std::ofstream(victim, std::ios::binary) << "name = \"keep\"\nprecious\n";
    const auto crafted = [&](const std::string& tag, const std::string& vm_toml_entry) {
        const std::string meta = "{\"format\":1,\"macos\":\"tahoe\",\"exported_from\":\"x\"}";
        const fs::path t = root / (tag + ".tar");
        std::ofstream(t, std::ios::binary) << tar_entry("disk.qcow2", '0', qcow2()) << tar_entry("opencore.qcow2", '0', qcow2())
                                           << tar_entry("OVMF_CODE.fd", '0', "code") << tar_entry("OVMF_VARS.fd", '0', "vars") << vm_toml_entry
                                           << tar_entry("wsmac-instance.json", '0', meta) << std::string(1024, '\0');
        return t;
    };
    const fs::path plain = crafted("plain", tar_entry("vm.toml", '0', "name = \"x\"\n"));
    CHECK(import_instance(plain, "plain-1", root / "vms" / "plain-1", fake_info, 54300, err, kMax));   // the crafted format itself is fine
    const fs::path m1_dir = root / "vms" / "m1";
    CHECK(!import_instance(crafted("symlink", tar_entry("vm.toml", '2', "", victim.generic_string())), "m1", m1_dir, fake_info, 54300, err, kMax));
    CHECK(!fs::exists(m1_dir) && slurp(victim) == "name = \"keep\"\nprecious\n");
    CHECK(!import_instance(crafted("hardlink", tar_entry("vm.toml", '1', "", "disk.qcow2")), "m1", m1_dir, fake_info, 54300, err, kMax));
    CHECK(!fs::exists(m1_dir));
    CHECK(!import_instance(crafted("device", tar_entry("vm.toml", '3', "")), "m1", m1_dir, fake_info, 54300, err, kMax) && !fs::exists(m1_dir));
    CHECK(!import_instance(crafted("dir", tar_entry("vm.toml", '5', "")), "m1", m1_dir, fake_info, 54300, err, kMax) && !fs::exists(m1_dir));

    // sparse_bomb_refused: a GNU sparse disk.qcow2 made with the real tool claims 3 TiB in a small tar.
    {
        const fs::path st = root / "stage-sparse";
        fs::create_directories(st);
        for (const auto& n : members6) std::ofstream(st / n, std::ios::binary) << "x";
        std::ofstream(st / "wsmac-instance.json", std::ios::binary | std::ios::trunc) << "{\"format\":1,\"macos\":\"tahoe\"}";
        fs::resize_file(st / "disk.qcow2", 3ull << 40);   // 3 TiB hole, 0 blocks
        const fs::path sparse_tar = root / "sparse.tar";
        CHECK(run_tar({"-cSf", sparse_tar.string(), "-C", st.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd",
                       "vm.toml", "wsmac-instance.json"}, err));
        fs::remove_all(st);
        CHECK(fs::file_size(sparse_tar) < (1u << 20));
        CHECK(!import_instance(sparse_tar, "bomb-1", root / "vms/bomb-1", fake_info, 54300, err, kMax));
        CHECK(err.find("claims more data than the file holds") != std::string::npos && !fs::exists(root / "vms/bomb-1"));
    }

    // size_over_free_refused, and the per-member caps.
    {
        std::vector<ArchiveMember> m = {{"disk.qcow2", '-', 10ull << 30}, {"opencore.qcow2", '-', 1 << 20}, {"OVMF_CODE.fd", '-', 1 << 20},
                                        {"OVMF_VARS.fd", '-', 1 << 20}, {"vm.toml", '-', 512}, {"wsmac-instance.json", '-', 512}};
        CHECK(archive_size_error(m, 11ull << 30, 5ull << 30, kMax).find("Not enough free space") == 0);
        CHECK(archive_size_error(m, 11ull << 30, 20ull << 30, kMax).empty());
        CHECK(archive_size_error(m, 1ull << 30, 20ull << 30, kMax) == "The export's disk.qcow2 claims more data than the file holds.");
        CHECK(archive_size_error(m, 11ull << 30, 1ull << 40, 8ull << 30) == "The export's disk.qcow2 is too large.");
        auto big = m;
        big[4].size = 2u << 20;
        CHECK(archive_size_error(big, 11ull << 30, 1ull << 40, kMax).find("too large") != std::string::npos);
        big = m;
        big[1].size = (1ull << 30) + 1;
        CHECK(archive_size_error(big, 12ull << 30, 1ull << 40, kMax) == "The export's opencore.qcow2 is too large.");
        big = m;
        big[3].size = (64ull << 20) + 1;
        CHECK(archive_size_error(big, 12ull << 30, 1ull << 40, kMax) == "The export's OVMF_VARS.fd is too large.");
    }

    // After extraction, a link among the members is refused: a symlink, or a hard link to a file outside.
    const fs::path ext = root / "extracted";
    fs::create_directories(ext);
    for (const auto& n : members6) std::ofstream(ext / n, std::ios::binary) << "x";
    CHECK(extracted_members_ok(ext, err));
    fs::remove(ext / "vm.toml");
    fs::create_symlink(victim, ext / "vm.toml");
    CHECK(!extracted_members_ok(ext, err));
    fs::remove(ext / "vm.toml");
    std::ofstream(ext / "vm.toml", std::ios::binary) << "x";
    // hardlink_after_extract_refused
    fs::create_hard_link(ext / "disk.qcow2", root / "outside");
    CHECK(!extracted_members_ok(ext, err));   // st_nlink == 2
    fs::remove(root / "outside");
    CHECK(extracted_members_ok(ext, err));

    // L4: an instance registered in place is unregistered with --keep-files: its folder is the
    // user's, never deleted by Quince. Others are deleted with their (Quince-made) folder.
    const auto ip = *vm_paths(root, "inplace-1");
    CHECK(unregister_args(ip) == "delete inplace-1 --yes");
    CHECK(mark_in_place(ip, err));
    CHECK(unregister_args(ip) == "delete inplace-1 --keep-files --yes");
    CHECK(unregister_args(*vm_paths(root, "other-1")) == "delete other-1 --yes");

    // P4 V2: a clone of src-1 has the five VM files, Quince's own vm.toml with the new name, a new
    // MAC and the given port, and the guest key folder; setup-running is never copied.
    std::ofstream(vm.guest_dir() / "known_hosts") << "[quince-guest] ssh-ed25519 AAAA\n";
    fs::permissions(vm.guest_dir(), fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
    fs::permissions(vm.guest_dir() / "id_ed25519", fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read);
    std::ofstream(vm.config_dir() / "macos") << "tahoe\n";
    std::ofstream(vm.setup_running()) << "1";
    const auto clone = *vm_paths(root, "clone-1");
    CHECK(clone_instance(vm, clone, copy, 54300, err));
    for (const char* f : {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml"}) CHECK(fs::exists(clone.vm_dir() / f));
    CHECK(!fs::exists(clone.vm_dir() / "qemu.log"));
    const std::string ctoml = slurp(clone.vm_dir() / "vm.toml");
    CHECK(ctoml.find("name = \"clone-1\"") != std::string::npos && ctoml.find("ssh_port = 54300") != std::string::npos);
    CHECK(ctoml.find("52:54:00:12:34:56") == std::string::npos && ctoml.find("/oc.img") == std::string::npos);
    CHECK(slurp(clone.guest_dir() / "known_hosts") == slurp(vm.guest_dir() / "known_hosts"));
    // clone_keys_private (security review L4): the copied guest key and its folder are this user's only, at once.
    CHECK(slurp(clone.guest_dir() / "id_ed25519") == "PRIVATE KEY (test)");
    CHECK(mode_of(clone.guest_dir()) == 0700 && mode_of(clone.guest_dir() / "id_ed25519") == 0600 && mode_of(clone.guest_dir() / "known_hosts") == 0600);
    CHECK(slurp(clone.config_dir() / "macos") == slurp(vm.config_dir() / "macos") && !fs::exists(clone.setup_running()));
    CHECK(!clone_instance(vm, clone, copy, 54301, err) && err == "An instance named clone-1 exists.");   // dst exists
    // A failing disk copy leaves no folder behind.
    const Compact broken = [](const fs::path&, const fs::path&, std::string& e) { e = "qemu-img couldn't copy the disk: full"; return false; };
    const auto clone2 = *vm_paths(root, "clone-2");
    CHECK(!clone_instance(vm, clone2, broken, 54302, err) && err == "qemu-img couldn't copy the disk: full");
    CHECK(!fs::exists(clone2.vm_dir()) && !fs::exists(clone2.config_dir()));
    // Parked V2 test: the clone records the source's slug: a default without a record is Tahoe; an unknown source records none.
    const auto def = *vm_paths(root, "quince-default");
    fs::create_directories(def.vm_dir());
    for (const char* f : {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml"}) fs::copy_file(vm.vm_dir() / f, def.vm_dir() / f);
    fs::remove(def.config_dir() / "macos");
    const auto clone3 = *vm_paths(root, "clone-3");
    CHECK(clone_instance(def, clone3, copy, 54303, err) && slurp(clone3.config_dir() / "macos") == "tahoe\n");
    fs::remove(vm.config_dir() / "macos");   // src-1 is not the default: its macOS is unknown
    const auto clone4 = *vm_paths(root, "clone-4");
    CHECK(clone_instance(vm, clone4, copy, 54304, err) && !fs::exists(clone4.config_dir() / "macos"));
    return 0;
}

int main() {
    const auto root = fs::temp_directory_path() / ("wsmac-archive-tests-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    const int rc = run(root);
    fs::remove_all(root, ec);
    if (rc == 0) std::cout << "wsmac_instance_archive_tests passed\n";
    return rc;
}
