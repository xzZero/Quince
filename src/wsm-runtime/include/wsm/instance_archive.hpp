#pragma once
// Instance export, import and registration (P3 L2). An export is a tar written by Windows' own
// tar.exe with exactly six members. It is private data (security review L5): the macOS disk holds
// the guest account, its files and the auto-login password (obfuscated, /etc/kcpassword), and
// vm.toml holds host paths (with the Windows user name), the GPU and the MAC address. WSMac's own
// host-side SSH key, shares and Windows credentials are not in it.
#include "wsm/vm_paths.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// Appends one [[vm]] table (name, dir as a TOML literal string) to reims-ctl's registry
// (docs/reims-ctl-contract.md: reims-ctl has no import verb). Refuses a bad or existing name and a
// dir holding a quote; the file is then unchanged.
bool register_vm(const std::filesystem::path& registry_file, std::string_view name, const std::filesystem::path& dir,
                 std::string& err);

// Security review L4: an instance registered in place (`--import-in-place`) lives in the user's own
// folder, so unregistering it never deletes files: reims-ctl `delete --keep-files`. The mark is a
// file in WSMac's own folder for the instance; unregister_args removes nothing.
bool mark_in_place(const VmPaths& vm, std::string& err);
std::string unregister_args(const VmPaths& vm);   // delete_args(vm, keep_files = marked in place)
std::filesystem::path in_place_mark(const VmPaths& vm);

// Exactly disk.qcow2, opencore.qcow2, OVMF_CODE.fd, OVMF_VARS.fd, vm.toml and wsmac-instance.json.
// Alpha T2: OVMF_CODE.fd is the firmware the imported vm.toml boots from; like opencore.qcow2 it
// runs only inside the VM.
bool archive_members_ok(const std::vector<std::string>& members, std::string& err);
// Security review M1: every member in dir is a regular file, not a link or other reparse point.
bool extracted_members_ok(const std::filesystem::path& dir, std::string& err);

// Runs %SystemRoot%\System32\tar.exe with these arguments (10 h limit). Arguments must not hold '"'.
bool run_tar(const std::vector<std::string>& args, std::string& err, std::string* output = nullptr);
bool list_archive(const std::filesystem::path& tar, std::vector<std::string>& members, std::string& err);

// Writes a compacted copy of src to dst (qemu-img convert -c in wsmacd; a copy in tests).
using Compact = std::function<bool(const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err)>;

// vm must be stopped. file ends in .tar, its folder exists and it does not ("The file already exists.").
bool export_instance(const VmPaths& vm, std::string_view macos, const std::filesystem::path& file, const Compact& compact,
                     std::string& err);
// `qemu-img info --output=json <image>` (wsmacd runs the bundled qemu-img; tests give the text).
using ImageInfo = std::function<bool(const std::filesystem::path& image, std::string& json, std::string& err)>;

// Checks the members' names and types (regular files only, M1) before extracting into dir (new or
// empty), refuses a reparse point among the extracted files, checks format 1 ("This export needs
// a newer WSMac."), refuses a qcow2 member with a backing file or an external data file (header and
// info), and writes a fresh vm.toml from WSMac's template: only cpus and memory are taken from the
// export's, range-checked (security review H1); the MAC is new and ssh_port is the caller's free
// port (L-320). On failure only what it extracted is removed.
bool import_instance(const std::filesystem::path& file, std::string_view name, const std::filesystem::path& dir,
                     const ImageInfo& info, int ssh_port, std::string& err);
// P4 V2 (decision D-5): a full copy of the stopped instance src as dst (dst.vm_dir() must not
// exist). copy_disk writes disk.qcow2 (wsmacd: qemu-img convert -O qcow2, no -c; the source's
// snapshots are not copied); opencore.qcow2 and the OVMF files are copied as they are; vm.toml is
// WSMac's own with dst's name, a new MAC and ssh_port (as an import's, L-320). From src's config
// folder only guest\ (key, password, pinned host key), the ready marker, macos and devtools are
// copied, so the clone needs no repair; setup-running never is. On any failure dst's folders are
// removed.
bool clone_instance(const VmPaths& src, const VmPaths& dst, const Compact& copy_disk, int ssh_port, std::string& err);

// The macOS slug in dir's wsmac-instance.json when WSMac knows it, else "" (L-320: unknown, never Tahoe).
std::string exported_macos(const std::filesystem::path& dir);

} // namespace wsm::runtime
