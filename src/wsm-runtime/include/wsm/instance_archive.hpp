#pragma once
// Instance export, import and registration (P3 L2, P4 A1). An export is a tar written by GNU tar
// (pax, owner 0/0, mode 0600) with exactly six members. It is private data (security review L5):
// the macOS disk holds the guest account, its files and the auto-login password (obfuscated,
// /etc/kcpassword), and vm.toml holds host paths (with the Linux user name), the GPU and the MAC
// address. Quince's own host-side SSH key and shares are not in it. Every archive is hostile
// input (L-402: the checksums show damage, not tampering).
#include "wsm/vm_paths.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// Appends one [[vm]] table (name, dir as a TOML literal string) to reims-ctl's registry
// (docs/reims-ctl-contract.md: reims-ctl has no import verb). Refuses a bad or existing name and a
// dir holding a quote; the file is then unchanged. Drops the "vm = []" reims-ctl saves once its registry
// is empty (L-810). Refuses, changing nothing, a registry that exists but can't be read (write_registry).
bool register_vm(const std::filesystem::path& registry_file, std::string_view name, const std::filesystem::path& dir,
                 std::string& err);

// Security review L4: an instance registered in place (`--import-in-place`) lives in the user's own
// folder, so unregistering it never deletes files: reims-ctl `delete --keep-files`. The mark is a
// file in Quince's own folder for the instance; unregister_args removes nothing.
bool mark_in_place(const VmPaths& vm, std::string& err);
std::string unregister_args(const VmPaths& vm);   // delete_args(vm, keep_files = marked in place)
std::filesystem::path in_place_mark(const VmPaths& vm);

// L-810: reims-ctl's registry file, whole. A missing file is empty; any other failure is false (err).
bool read_registry(const std::filesystem::path& file, std::string& text, std::string& err);
// Atomically: a new temp file beside it (O_EXCL, O_NOFOLLOW) with the old file's mode, fsync, rename.
// A registry that is a symlink stays one: the file it leads to is replaced.
bool write_registry(const std::filesystem::path& file, const std::string& text, std::string& err);

// L-810: an instance whose folder is not <root>/runtime/reims-ctl/vms/<name> (imported in place, or
// from a tar into another "dir") records that absolute folder here; VmPaths::vm_dir() reads it.
bool record_instance_dir(const VmPaths& vm, const std::filesystem::path& dir, std::string& err);
std::filesystem::path instance_dir_mark(const VmPaths& vm);

// Exactly disk.qcow2, opencore.qcow2, OVMF_CODE.fd, OVMF_VARS.fd, vm.toml and wsmac-instance.json.
// Alpha T2: OVMF_CODE.fd is the firmware the imported vm.toml boots from; like opencore.qcow2 it
// runs only inside the VM.
bool archive_members_ok(const std::vector<std::string>& members, std::string& err);
// Security review M1: every member in dir is a regular file (lstat), not a link, with st_nlink 1
// and owned by this user.
bool extracted_members_ok(const std::filesystem::path& dir, std::string& err);

// Runs /usr/bin/tar with these arguments through run_reims (no shell, LC_ALL=C, 10 h limit).
// Arguments must not hold '"' (split_reims_args quotes with it).
bool run_tar(const std::vector<std::string>& args, std::string& err, std::string* output = nullptr);
bool list_archive(const std::filesystem::path& tar, std::vector<std::string>& members, std::string& err);
// One `tar --list --verbose --numeric-owner` line: type is the mode's first character, size the
// third field. A link's name holds " -> " or " link to ".
struct ArchiveMember {
    std::string name;
    char type = 0;
    uint64_t size = 0;
};
bool list_archive_verbose(const std::filesystem::path& tar, std::vector<ArchiveMember>& out, std::string& err);
// "" or why the members can't be extracted: a size above archive_bytes (a sparse bomb), above its
// cap (disk.qcow2 max_disk_bytes, opencore.qcow2 1 GiB, OVMF 64 MiB, vm.toml and the json 1 MiB),
// or a sum + 1 GiB above free_bytes (free space in dir).
std::string archive_size_error(const std::vector<ArchiveMember>& m, uint64_t archive_bytes, uint64_t free_bytes,
                               uint64_t max_disk_bytes, const std::filesystem::path& dir = {});

// Writes a compacted copy of src to dst (qemu-img convert -c in quinced; a copy in tests).
using Compact = std::function<bool(const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err)>;

// vm must be stopped. file ends in .tar, its folder exists and it does not ("The file already exists.").
// wsmac-instance.json carries the SHA-256 of the five other members.
bool export_instance(const VmPaths& vm, std::string_view macos, const std::filesystem::path& file, const Compact& compact,
                     std::string& err);
// `qemu-img info --output=json <image>` (quinced runs the bundled qemu-img; tests give the text).
using ImageInfo = std::function<bool(const std::filesystem::path& image, std::string& json, std::string& err)>;

// Checks the members' names, types (regular files only, M1) and sizes before extracting into dir
// (new or empty; L-407: a tar that ends early is "damaged" here); extracts them with extract_members
// (the checksums checked as each member streams out); then refuses a link among the extracted files, makes them 0600, checks format 1
// ("This export needs a newer Quince."), the SHA-256 sums when present (none in a WSMac export),
// refuses a qcow2 member with a backing file or an external data file (header and info) or a
// virtual size above max_disk_bytes, and writes a fresh vm.toml from Quince's template: only cpus
// and memory are taken from the export's, range-checked (security review H1); the MAC is new and
// ssh_port is the caller's free port (L-320). On failure only the six members (and dir if now
// empty) are removed.
bool import_instance(const std::filesystem::path& file, std::string_view name, const std::filesystem::path& dir,
                     const ImageInfo& info, int ssh_port, std::string& err, uint64_t max_disk_bytes);
// L-407: import_instance's extraction, one `tar -xO` pass: each listed member, in the listed (archive)
// order and of its listed size, becomes dir/<name> (new, 0600, never through a link) while it is
// hashed into sums. A member whose hash differs from want's stops it at once, before the members
// after it are read ("The export is damaged: ..."). The caller removes what was written on failure.
bool extract_members(const std::filesystem::path& tar, const std::filesystem::path& dir, const std::vector<ArchiveMember>& listed,
                     const std::map<std::string, std::string>& want, std::map<std::string, std::string>& sums, std::string& err);
// P4 V2 (decision D-5): a full copy of the stopped instance src as dst (dst.vm_dir() must not
// exist). copy_disk writes disk.qcow2 (quinced: qemu-img convert -O qcow2, no -c; the source's
// snapshots are not copied); opencore.qcow2 and the OVMF files are copied as they are; vm.toml is
// Quince's own with dst's name, a new MAC and ssh_port (as an import's, L-320). From src's config
// folder only guest/ (key, password, pinned host key), the ready marker, macos and devtools are
// copied (guest/ 0700, its files 0600), so the clone needs no repair; setup-running never is. On
// any failure dst's folders are removed without following links. L-404: the clone keeps the
// source's macOS host name and serial.
bool clone_instance(const VmPaths& src, const VmPaths& dst, const Compact& copy_disk, int ssh_port, std::string& err);

// The macOS slug in dir's wsmac-instance.json when Quince knows it, else "" (L-320: unknown, never Tahoe).
std::string exported_macos(const std::filesystem::path& dir);

} // namespace wsm::runtime
