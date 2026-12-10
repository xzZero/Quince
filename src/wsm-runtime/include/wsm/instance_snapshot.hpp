#pragma once
// P4 M4.3 (decision D-4): offline snapshots of a stopped instance. A snapshot is a qcow2
// internal snapshot of disk.qcow2 (qemu-img snapshot) plus a copy of OVMF_VARS.fd (the UEFI
// variables, boot order included) in <vm_dir>\snapshots\<name>.OVMF_VARS.fd. No live savevm:
// reims-vgpu's device state is not known to migrate. opencore.qcow2 is written once by setup and
// not snapshotted. Snapshot names follow valid_instance_name.
#include "wsm/vm_paths.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// Runs qemu-img with these arguments (wsmacd: run_reims with the bundled qemu-img; tests record).
// Returns the exit code; output gets stdout and stderr.
using RunTool = std::function<int(const std::string& args, std::string& output)>;

// The snapshot tags in `qemu-img snapshot -l` output ("Snapshot list:", a header line starting
// with "ID", then one line per snapshot: ID TAG ...). Empty output gives an empty list.
std::vector<std::string> parse_snapshot_list(const std::string& qemu_img_l_output);

std::filesystem::path snapshot_vars_file(const VmPaths& vm, std::string_view snap);

// Lists the snapshots of the instance's disk.
bool snapshot_list(const VmPaths& vm, const RunTool& run, std::vector<std::string>& out, std::string& err);
// snapshot -c <snap> "<disk.qcow2>", then copies OVMF_VARS.fd. Refuses an existing name
// ("A snapshot named <snap> exists.") and a bad one. On a failed copy the new snapshot is removed.
bool snapshot_create(const VmPaths& vm, std::string_view snap, const RunTool& run, std::string& err);
// A missing vars copy is an error before snapshot -a runs; after -a the copy goes back.
bool snapshot_restore(const VmPaths& vm, std::string_view snap, const RunTool& run, std::string& err);
// snapshot -d, then removes the vars copy.
bool snapshot_delete(const VmPaths& vm, std::string_view snap, const RunTool& run, std::string& err);

} // namespace wsm::runtime
