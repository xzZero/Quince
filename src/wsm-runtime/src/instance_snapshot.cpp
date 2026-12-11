#include "wsm/instance_snapshot.hpp"

#include <algorithm>
#include <sstream>
#include <system_error>

namespace wsm::runtime {
namespace {

namespace fs = std::filesystem;

std::string disk_arg(const VmPaths& vm) { return "\"" + (vm.vm_dir() / "disk.qcow2").string() + "\""; }

bool known(const VmPaths& vm, std::string_view snap, const RunTool& run, bool& exists, std::string& err) {
    std::vector<std::string> list;
    if (!snapshot_list(vm, run, list, err)) return false;
    exists = std::find(list.begin(), list.end(), snap) != list.end();
    return true;
}

bool tool(const RunTool& run, const std::string& args, const char* what, std::string& err) {
    std::string out;
    if (run(args, out) == 0) return true;
    err = std::string("qemu-img couldn't ") + what + ": " + out;
    return false;
}

} // namespace

std::vector<std::string> parse_snapshot_list(const std::string& text) {
    std::vector<std::string> tags;
    std::istringstream in(text);
    std::string line;
    bool header = false;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string id, tag;
        if (!(words >> id)) continue;
        if (id == "ID") { header = true; continue; }
        if (!header || !(words >> tag)) continue;   // "Snapshot list:" and anything before the header
        if (std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; })) tags.push_back(tag);
    }
    return tags;
}

fs::path snapshot_vars_file(const VmPaths& vm, std::string_view snap) {
    return vm.vm_dir() / "snapshots" / (std::string(snap) + ".OVMF_VARS.fd");
}

bool snapshot_list(const VmPaths& vm, const RunTool& run, std::vector<std::string>& out, std::string& err) {
    std::string text;
    if (run("snapshot -l " + disk_arg(vm), text) != 0) {
        err = "qemu-img couldn't list the snapshots: " + text;
        return false;
    }
    out = parse_snapshot_list(text);
    return true;
}

bool snapshot_create(const VmPaths& vm, std::string_view snap, const RunTool& run, std::string& err) {
    if (!valid_instance_name(snap)) { err = "Invalid snapshot name."; return false; }
    bool exists = false;
    if (!known(vm, snap, run, exists, err)) return false;
    if (exists) { err = "A snapshot named " + std::string(snap) + " exists."; return false; }
    if (!tool(run, "snapshot -c " + std::string(snap) + " " + disk_arg(vm), "make the snapshot", err)) return false;
    std::error_code ec;
    fs::create_directories(snapshot_vars_file(vm, snap).parent_path(), ec);
    if (!fs::copy_file(vm.vm_dir() / "OVMF_VARS.fd", snapshot_vars_file(vm, snap), fs::copy_options::overwrite_existing, ec)
        || (fs::permissions(snapshot_vars_file(vm, snap), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec), ec)) {
        err = "The UEFI variables couldn't be saved with the snapshot: " + ec.message();
        std::string ignored;
        tool(run, "snapshot -d " + std::string(snap) + " " + disk_arg(vm), "remove the half-made snapshot", ignored);
        return false;
    }
    return true;
}

bool snapshot_restore(const VmPaths& vm, std::string_view snap, const RunTool& run, std::string& err) {
    if (!valid_instance_name(snap)) { err = "Invalid snapshot name."; return false; }
    bool exists = false;
    if (!known(vm, snap, run, exists, err)) return false;
    if (!exists) { err = "No snapshot named " + std::string(snap) + "."; return false; }
    std::error_code ec;
    if (!fs::is_regular_file(snapshot_vars_file(vm, snap), ec)) {
        err = "The snapshot's UEFI variables are missing; nothing was changed.";
        return false;
    }
    if (!tool(run, "snapshot -a " + std::string(snap) + " " + disk_arg(vm), "go back to the snapshot", err)) return false;
    if (!fs::copy_file(snapshot_vars_file(vm, snap), vm.vm_dir() / "OVMF_VARS.fd", fs::copy_options::overwrite_existing, ec)) {
        err = "The disk is back at the snapshot, but its UEFI variables couldn't be copied back: " + ec.message();
        return false;
    }
    return true;
}

bool snapshot_delete(const VmPaths& vm, std::string_view snap, const RunTool& run, std::string& err) {
    if (!valid_instance_name(snap)) { err = "Invalid snapshot name."; return false; }
    bool exists = false;
    if (!known(vm, snap, run, exists, err)) return false;
    if (!exists) { err = "No snapshot named " + std::string(snap) + "."; return false; }
    if (!tool(run, "snapshot -d " + std::string(snap) + " " + disk_arg(vm), "delete the snapshot", err)) return false;
    std::error_code ec;
    fs::remove(snapshot_vars_file(vm, snap), ec);
    return true;
}

} // namespace wsm::runtime
