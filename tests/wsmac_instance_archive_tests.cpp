// P3 L2: registering a VM in WSMac's reims-ctl registry, and exporting and importing an instance
// as a tar written by Windows' own tar.exe. No secrets travel; member names are checked first.
#include "wsm/instance_archive.hpp"

#include <windows.h>
#include <aclapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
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

// One ACE, not inherited (a protected DACL): what restrict_to_current_account leaves.
static bool owner_only(const fs::path& p) {
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl, nullptr, &sd) != ERROR_SUCCESS)
        return false;
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    ACL_SIZE_INFORMATION info{};
    const bool ok = acl && GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED) &&
                    GetAclInformation(acl, &info, sizeof(info), AclSizeInformation) && info.AceCount == 1;
    LocalFree(sd);
    return ok;
}

// A qcow2 v3 header: magic, version, backing file offset at 8, incompatible features at 72.
static std::string qcow2(uint64_t backing_offset = 0, uint64_t incompatible = 0) {
    std::string h(104, '\0');
    h.replace(0, 4, "QFI\xfb");
    h[7] = 3;
    for (int i = 0; i < 8; ++i) {
        h[8 + i] = static_cast<char>(backing_offset >> (56 - 8 * i));
        h[72 + i] = static_cast<char>(incompatible >> (56 - 8 * i));
    }
    return h;
}

// One ustar member (type '0' file, '1' hard link, '2' symlink), padded to 512 bytes (M1).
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

static int run(const fs::path& root) {
    using namespace wsm::runtime;
    std::string err;

    // register_vm: one [[vm]] table appended; the existing bytes stay as they are.
    const fs::path reg = root / "vms.toml";
    const std::string original = "[[vm]]\nname = \"wsmac-default\"\ndir = 'X:\\vms\\wsmac-default'\n";
    std::ofstream(reg, std::ios::binary) << original;
    CHECK(register_vm(reg, "copy-1", "Y:\\vms\\copy-1", err));
    const std::string after = slurp(reg);
    CHECK(after.rfind(original, 0) == 0);
    CHECK(after.find("[[vm]]\nname = \"copy-1\"\ndir = 'Y:\\vms\\copy-1'\n") != std::string::npos);
    CHECK(!register_vm(reg, "wsmac-default", "Z:\\x", err) && slurp(reg) == after);   // duplicate
    CHECK(!register_vm(reg, "copy-2", "Z:\\a\"b", err) && slurp(reg) == after);
    CHECK(!register_vm(reg, "copy-2", "Z:\\a'b", err) && slurp(reg) == after);
    CHECK(!register_vm(reg, "Bad", "Z:\\x", err) && slurp(reg) == after);

    // Member names: exactly the six, nothing outside the folder. Alpha T2: OVMF_CODE.fd is one, since
    // the imported vm.toml boots from it.
    const std::vector<std::string> members6 = {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml", "wsmac-instance.json"};
    CHECK(archive_members_ok(members6, err));
    auto with = [&](std::string extra) { auto v = members6; v.push_back(std::move(extra)); return v; };
    CHECK(!archive_members_ok(with("../evil"), err));
    CHECK(!archive_members_ok(with("/etc/passwd"), err));
    CHECK(!archive_members_ok(with("C:\\x"), err));
    CHECK(!archive_members_ok(with("guest/id_ed25519"), err));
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
        << "name = \"src-1\"\nprofile = \"q35-x86_64\"\ncpus = 6\nmemory_mib = 999999\ndisk = 'C:\\Users\\victim\\x.img'\n"
           "disk_format = \"raw\"\nextra_args = [\"-drive\", \"file=C:/evil\"]\n[gpu]\ndriver_file = '\\\\host\\share\\icd.json'\n"
           "[network]\nenabled = true\nmac = \"52:54:00:12:34:56\"\nssh_port = 53223\n"
           "[q35]\nopencore = 'C:\\oc.img'\nfirmware_code = 'C:\\code.fd'\nfirmware_vars = 'C:\\vars.fd'\n"
           "[extra_env]\nVK_DRIVER_FILES = '\\\\host\\share\\icd.json'\n[[usb]]\nid = \"1234:5678\"\n";
    std::ofstream(vm.vm_dir() / "qemu.log", std::ios::binary) << "not exported";
    int compacted = 0;
    const Compact copy = [&](const fs::path& src, const fs::path& dst, std::string&) {
        ++compacted;
        return fs::copy_file(src, dst);
    };
    const fs::path tar = root / "out.tar";
    CHECK(export_instance(vm, "tahoe", tar, copy, err));
    CHECK(compacted == 1 && fs::exists(tar));
    std::vector<std::string> listed;
    CHECK(list_archive(tar, listed, err));
    CHECK(std::set<std::string>(listed.begin(), listed.end()) == std::set<std::string>(members6.begin(), members6.end()) && listed.size() == 6);
    CHECK(!export_instance(vm, "tahoe", tar, copy, err) && err == "The file already exists.");
    CHECK(!export_instance(vm, "tahoe", root / "out.zip", copy, err));
    CHECK(!export_instance(vm, "tahoe", root / "missing" / "x.tar", copy, err));

    // Import it as copy-1: a fresh vm.toml from WSMac's template; only range-checked cpus and memory
    // come from the export (H1). L-320: the MAC is new and the SSH port is the caller's, never the source's.
    const fs::path dir = root / "vms" / "copy-1";
    CHECK(import_instance(tar, "copy-1", dir, fake_info, 53300, err));
    const std::string toml = slurp(dir / "vm.toml");
    CHECK(toml.find("name = \"copy-1\"") != std::string::npos && toml.find("src-1") == std::string::npos);
    CHECK(toml.find("cpus = 6\n") != std::string::npos && toml.find("memory_mib = 5120\n") != std::string::npos);
    CHECK(toml.find("52:54:00:12:34:56") == std::string::npos && toml.find("53223") == std::string::npos);
    CHECK(toml.find("mac = \"52:54:00:") != std::string::npos && toml.find("ssh_port = 53300\n") != std::string::npos);
    // L-320: the export's macOS when WSMac knows the slug; "" otherwise (never a Tahoe default).
    CHECK(exported_macos(dir) == "tahoe");
    const std::string meta_before = slurp(dir / "wsmac-instance.json");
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
    for (const char* bad : {"victim", "raw", "evil", "extra_args", "driver_file", "host", "VK_", "C:\\", "usb"})
        CHECK(toml.find(bad) == std::string::npos);
    CHECK(slurp(dir / "disk.qcow2") == qcow2() + "disk" && fs::exists(dir / "OVMF_VARS.fd"));
    CHECK(!import_instance(tar, "copy-2", dir, fake_info, 53300, err));   // a folder that is not empty

    // qcow2 members that make QEMU open another host file are refused, and nothing is left behind.
    const auto stage_tar = [&](const std::string& tag, const std::string& disk, const std::string& oc) {
        const fs::path st = root / ("stage-" + tag);
        fs::create_directories(st);
        std::ofstream(st / "disk.qcow2", std::ios::binary) << disk;
        std::ofstream(st / "opencore.qcow2", std::ios::binary) << oc;
        std::ofstream(st / "OVMF_VARS.fd", std::ios::binary) << "vars";
        std::ofstream(st / "OVMF_CODE.fd", std::ios::binary) << "code";
        std::ofstream(st / "vm.toml", std::ios::binary) << "name = \"x\"\n";
        std::ofstream(st / "wsmac-instance.json", std::ios::binary) << "{\"format\":1,\"macos\":\"tahoe\",\"exported_from\":\"x\"}";
        const fs::path t = root / (tag + ".tar");
        std::string e;
        run_tar({"-cf", t.string(), "-C", st.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml", "wsmac-instance.json"}, e);
        return t;
    };
    const fs::path bad_dir = root / "vms" / "bad";
    CHECK(!import_instance(stage_tar("backing", qcow2(512), qcow2()), "bad", bad_dir, fake_info, 53300, err) && !fs::exists(bad_dir));
    CHECK(!import_instance(stage_tar("datafile", qcow2(), qcow2(0, 4)), "bad", bad_dir, fake_info, 53300, err) && !fs::exists(bad_dir));
    CHECK(!import_instance(stage_tar("notqcow", "raw", qcow2()), "bad", bad_dir, fake_info, 53300, err) && !fs::exists(bad_dir));
    const fs::path good = stage_tar("good", qcow2(), qcow2());
    CHECK(import_instance(good, "ok-1", root / "vms" / "ok-1", fake_info, 53300, err));
    for (const char* j : {"{\"format\":\"qcow2\",\"backing-filename\":\"C:/x\"}",
                          "{\"format\":\"qcow2\",\"full-backing-filename\":\"\\\\\\\\h\\\\s\"}",
                          "{\"format\":\"qcow2\",\"format-specific\":{\"type\":\"qcow2\",\"data\":{\"data-file\":\"C:/x\"}}}",
                          "{\"format\":\"raw\"}", "not json"}) {
        info_json = j;
        CHECK(!import_instance(good, "bad", bad_dir, fake_info, 53300, err) && !fs::exists(bad_dir));
    }
    const ImageInfo failing = [](const fs::path&, std::string&, std::string& e) { e = "qemu-img failed"; return false; };
    CHECK(!import_instance(good, "bad", bad_dir, failing, 53300, err) && !fs::exists(bad_dir));

    // A newer export format is refused, and nothing is left behind.
    const fs::path stage = root / "stage2";
    fs::create_directories(stage);
    for (const auto& n : members6) std::ofstream(stage / n, std::ios::binary) << "x";
    std::ofstream(stage / "wsmac-instance.json", std::ios::binary) << "{\"format\":2,\"macos\":\"tahoe\",\"exported_from\":\"x\"}";
    const fs::path tar2 = root / "v2.tar";
    CHECK(run_tar({"-cf", tar2.string(), "-C", stage.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml",
                   "wsmac-instance.json"}, err));
    const fs::path dir2 = root / "vms" / "copy-2";
    CHECK(!import_instance(tar2, "copy-2", dir2, fake_info, 53300, err) && err == "This export needs a newer WSMac.");
    CHECK(!fs::exists(dir2));

    // An unexpected member is refused before anything is extracted.
    std::ofstream(stage / "extra.txt", std::ios::binary) << "x";
    const fs::path tar3 = root / "extra.tar";
    CHECK(run_tar({"-cf", tar3.string(), "-C", stage.string(), "disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml",
                   "wsmac-instance.json", "extra.txt"}, err));
    const fs::path dir3 = root / "vms" / "copy-3";
    CHECK(!import_instance(tar3, "copy-3", dir3, fake_info, 53300, err) && !fs::exists(dir3));

    // M1: only regular-file members. A symlink or hard link named like a member is refused before
    // anything is extracted, and the file it points at is untouched.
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
    CHECK(import_instance(plain, "plain-1", root / "vms" / "plain-1", fake_info, 53300, err));   // the crafted format itself is fine
    const fs::path m1_dir = root / "vms" / "m1";
    CHECK(!import_instance(crafted("symlink", tar_entry("vm.toml", '2', "", victim.generic_string())), "m1", m1_dir, fake_info, 53300, err));
    CHECK(!fs::exists(m1_dir) && slurp(victim) == "name = \"keep\"\nprecious\n");
    CHECK(!import_instance(crafted("hardlink", tar_entry("vm.toml", '1', "", "disk.qcow2")), "m1", m1_dir, fake_info, 53300, err));
    CHECK(!fs::exists(m1_dir));

    // After extraction, a reparse point among the members is refused (here a junction).
    const fs::path ext = root / "extracted";
    fs::create_directories(ext);
    for (const char* n : {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml", "wsmac-instance.json"})
        std::ofstream(ext / n, std::ios::binary) << "x";
    CHECK(extracted_members_ok(ext, err));
    fs::remove(ext / "vm.toml");
    fs::create_directories(root / "junction-target");
    const std::string mk = "cmd /c mklink /J \"" + (ext / "vm.toml").string() + "\" \"" + (root / "junction-target").string() + "\" >nul";
    CHECK(std::system(mk.c_str()) == 0 && fs::exists(ext / "vm.toml"));
    CHECK(!extracted_members_ok(ext, err));
    fs::remove(ext / "vm.toml");

    // L4: an instance registered in place is unregistered with --keep-files: its folder is the
    // user's, never deleted by WSMac. Others are deleted with their (WSMac-made) folder.
    const auto ip = *vm_paths(root, "inplace-1");
    CHECK(unregister_args(ip) == "delete inplace-1 --yes");
    CHECK(mark_in_place(ip, err));
    CHECK(unregister_args(ip) == "delete inplace-1 --keep-files --yes");
    CHECK(unregister_args(*vm_paths(root, "other-1")) == "delete other-1 --yes");

    // P4 V2: a clone of src-1 has the five VM files, WSMac's own vm.toml with the new name, a new
    // MAC and the given port, and the guest key folder; setup-running is never copied.
    fs::create_directories(vm.guest_dir());
    std::ofstream(vm.guest_dir() / "known_hosts") << "[wsmac-guest] ssh-ed25519 AAAA\n";
    std::ofstream(vm.guest_dir() / "id_ed25519", std::ios::binary) << "PRIVATE KEY (test)";
    std::ofstream(vm.config_dir() / "macos") << "tahoe\n";
    std::ofstream(vm.setup_running()) << "1";
    const auto clone = *vm_paths(root, "clone-1");
    CHECK(clone_instance(vm, clone, copy, 53300, err));
    for (const char* f : {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml"}) CHECK(fs::exists(clone.vm_dir() / f));
    CHECK(!fs::exists(clone.vm_dir() / "qemu.log"));
    const std::string ctoml = slurp(clone.vm_dir() / "vm.toml");
    CHECK(ctoml.find("name = \"clone-1\"") != std::string::npos && ctoml.find("ssh_port = 53300") != std::string::npos);
    CHECK(ctoml.find("52:54:00:12:34:56") == std::string::npos && ctoml.find("C:\\") == std::string::npos);
    CHECK(slurp(clone.guest_dir() / "known_hosts") == slurp(vm.guest_dir() / "known_hosts"));
    // Security review L4: the copied guest key and its folder are the current account's only, at once.
    CHECK(slurp(clone.guest_dir() / "id_ed25519") == "PRIVATE KEY (test)");
    CHECK(owner_only(clone.guest_dir()) && owner_only(clone.guest_dir() / "id_ed25519"));
    CHECK(slurp(clone.config_dir() / "macos") == slurp(vm.config_dir() / "macos") && !fs::exists(clone.setup_running()));
    CHECK(!clone_instance(vm, clone, copy, 53301, err) && err == "An instance named clone-1 exists.");   // dst exists
    // A failing disk copy leaves no folder behind.
    const Compact broken = [](const fs::path&, const fs::path&, std::string& e) { e = "qemu-img couldn't copy the disk: full"; return false; };
    const auto clone2 = *vm_paths(root, "clone-2");
    CHECK(!clone_instance(vm, clone2, broken, 53302, err) && err == "qemu-img couldn't copy the disk: full");
    CHECK(!fs::exists(clone2.vm_dir()) && !fs::exists(clone2.config_dir()));
    return 0;
}

int main() {
    const auto root = fs::temp_directory_path() / ("wsmac-archive-tests-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    const int rc = run(root);
    fs::remove_all(root, ec);
    if (rc == 0) std::cout << "wsmac_instance_archive_tests passed\n";
    return rc;
}
