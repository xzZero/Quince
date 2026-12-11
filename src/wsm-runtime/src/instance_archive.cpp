#include "wsm/instance_archive.hpp"

#include "wsm/macos_profile.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/vm_toml.hpp"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace wsm::runtime {
namespace {

const std::vector<std::string>& member_names() {
    static const std::vector<std::string> names = {"disk.qcow2", "opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml",
                                                         "wsmac-instance.json"};
    return names;
}

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

fs::path tar_exe() {
    wchar_t sys[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    return fs::path(std::wstring(sys, n > 0 && n < MAX_PATH ? n : 0)) / "tar.exe";
}

void remove_members(const fs::path& dir) {
    std::error_code ec;
    for (const auto& n : member_names()) fs::remove(dir / n, ec);
    fs::remove(dir, ec);   // only if now empty
}

// Security review H1: an export's vm.toml is never used. This one is WSMac's own, the shape
// `reims-ctl create` writes (relative member names, no extra args, environment, GPU file or USB),
// with only range-checked sizes from the export's. L-320: the MAC is always new and the SSH port is
// the caller's, so the copy never shares either with its source.
std::string imported_vm_toml(std::string_view name, const VmToml& from, int ssh_port) {
    const int cpus = from.cpus >= 2 && from.cpus <= 16 ? from.cpus : 4;
    const uint64_t mib = from.memory_mib >= 4096 && from.memory_mib <= 65536 ? from.memory_mib / 256 * 256 : 5120;
    std::random_device rd;   // QEMU's locally administered prefix, as reims-ctl's own
    char mac[18];
    std::snprintf(mac, sizeof(mac), "52:54:00:%02x:%02x:%02x", rd() & 0xff, rd() & 0xff, rd() & 0xff);
    std::ostringstream t;
    t << "name = \"" << name << "\"\nprofile = \"q35-x86_64\"\ncpus = " << cpus << "\nmemory_mib = " << mib
      << "\ndisk = \"disk.qcow2\"\ndisk_format = \"qcow2\"\ngraphics = \"reims-vgpu\"\n\n[audio]\nenabled = true\n\n"
         "[network]\nenabled = true\nmac = \"" << mac << "\"\n";
    if (ssh_port > 0) t << "ssh_port = " << ssh_port << "\n";
    t << "\n[q35]\nopencore = \"opencore.qcow2\"\nopencore_format = \"qcow2\"\nfirmware_code = \"OVMF_CODE.fd\"\n"
         "firmware_vars = \"OVMF_VARS.fd\"\ndisk_port = 3\n\n[extra_env]\nREIMS_VGPU_WINDOW = \"0\"\n";
    return t.str();
}

// Security review H1: a qcow2 member with a backing file or an external data file would make QEMU
// (and qemu-img) open a host path the export's author chose. The header is checked before
// qemu-img sees the file, then qemu-img's own view.
bool qcow2_member_ok(const fs::path& p, const ImageInfo& info, std::string& err) {
    err = "The export's " + p.filename().string() + " isn't a plain qcow2 image.";
    unsigned char h[104] = {};
    std::ifstream f(p, std::ios::binary);
    if (!f.read(reinterpret_cast<char*>(h), sizeof(h))) return false;
    const auto be64 = [&h](int at) { uint64_t v = 0; for (int i = 0; i < 8; ++i) v = v << 8 | h[at + i]; return v; };
    const uint64_t version = be64(0) & 0xffffffffu;
    if (std::memcmp(h, "QFI\xfb", 4) != 0 || (version != 2 && version != 3) || be64(8) != 0) return false;
    if (version == 3 && (be64(72) & 4) != 0) return false;   // incompatible feature bit 2: external data file
    std::string out, info_err;
    if (!info(p, out, info_err)) { err = info_err; return false; }
    const auto j = nlohmann::json::parse(out, nullptr, false);
    if (!j.is_object() || !j.contains("format") || j["format"] != "qcow2") return false;
    if (j.contains("backing-filename") || j.contains("full-backing-filename") || j.contains("backing-filename-format")) return false;
    if (const auto fs_it = j.find("format-specific"); fs_it != j.end() && fs_it->is_object())
        if (const auto d = fs_it->find("data"); d != fs_it->end() && d->is_object() && d->contains("data-file")) return false;
    err.clear();
    return true;
}

} // namespace

bool register_vm(const fs::path& registry_file, std::string_view name, const fs::path& dir, std::string& err) {
    if (!valid_instance_name(name)) { err = "Invalid instance name."; return false; }
    const std::string d = dir.string();
    if (d.empty() || d.find_first_of("'\"\r\n") != std::string::npos) { err = "The instance folder's path can't be used."; return false; }
    std::string text = read_text(registry_file);
    for (std::istringstream in(text); !in.eof();) {
        std::string line;
        std::getline(in, line);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "name = \"" + std::string(name) + "\"" || line == "name = '" + std::string(name) + "'") {
            err = "An instance named " + std::string(name) + " already exists.";
            return false;
        }
    }
    std::ofstream f(registry_file, std::ios::binary | std::ios::app);
    f << (text.empty() || text.back() == '\n' ? "" : "\n") << (text.empty() ? "" : "\n")
      << "[[vm]]\nname = \"" << name << "\"\ndir = '" << d << "'\n";
    if (!f.flush()) { err = "WSMac couldn't write " + registry_file.string() + "."; return false; }
    return true;
}

fs::path in_place_mark(const VmPaths& vm) { return vm.config_dir() / ("imported-in-place-" + vm.name); }

bool mark_in_place(const VmPaths& vm, std::string& err) {
    std::error_code ec;
    fs::create_directories(vm.config_dir(), ec);
    std::ofstream f(in_place_mark(vm), std::ios::binary | std::ios::trunc);
    if (!(f << "1\n").flush()) { err = "WSMac couldn't record that " + vm.name + " is in your own folder."; return false; }
    return true;
}

std::string unregister_args(const VmPaths& vm) {
    std::error_code ec;
    return delete_args(vm, fs::exists(in_place_mark(vm), ec));
}

bool archive_members_ok(const std::vector<std::string>& members, std::string& err) {
    const auto& want = member_names();
    std::set<std::string> seen;
    for (const auto& m : members) {
        if (std::find(want.begin(), want.end(), m) == want.end()) { err = "The export holds an unexpected file: " + m; return false; }
        seen.insert(m);
    }
    if (seen.size() != want.size() || members.size() != want.size()) { err = "The export is incomplete."; return false; }
    return true;
}

bool extracted_members_ok(const fs::path& dir, std::string& err) {
    for (const auto& n : member_names()) {
        std::error_code ec;
        const DWORD attrs = GetFileAttributesW((dir / n).c_str());
        if (fs::symlink_status(dir / n, ec).type() != fs::file_type::regular || attrs == INVALID_FILE_ATTRIBUTES ||
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            err = "The export's " + n + " isn't a plain file.";
            return false;
        }
    }
    return true;
}

// Security review M1: `tar -tvf` lines; every member must be a regular file (mode starts with '-';
// bsdtar shows 'l' for a symlink and 'h' for a hard link).
static bool archive_types_ok(const fs::path& tar, std::string& err) {
    std::string out;
    if (!run_tar({"-tvf", tar.string()}, err, &out)) return false;
    std::istringstream in(out);
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.empty()) continue;
        if (l[0] != '-' || l.find(" -> ") != std::string::npos || l.find(" link to ") != std::string::npos) {
            err = "The export holds a link or a folder, not only files.";
            return false;
        }
    }
    return true;
}

bool run_tar(const std::vector<std::string>& args, std::string& err, std::string* output) {
    std::string line;
    for (const auto& a : args) {
        if (a.find('"') != std::string::npos) { err = "A path holds a double quote."; return false; }
        line += (line.empty() ? "\"" : " \"") + a + "\"";
    }
    const ReimsRun r = run_reims(tar_exe().string(), fs::temp_directory_path().string(), line, std::chrono::hours(10));
    if (output) *output = r.output;
    if (!r.started || r.timed_out || r.exit_code != 0) { err = "tar failed: " + r.output; return false; }
    return true;
}

bool list_archive(const fs::path& tar, std::vector<std::string>& members, std::string& err) {
    std::string out;
    if (!run_tar({"-tf", tar.string()}, err, &out)) return false;
    members.clear();
    std::istringstream in(out);
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty()) members.push_back(l);
    }
    return true;
}

bool export_instance(const VmPaths& vm, std::string_view macos, const fs::path& file, const Compact& compact, std::string& err) {
    std::error_code ec;
    if (file.extension() != ".tar") { err = "The export file must end in .tar."; return false; }
    if (!fs::is_directory(file.parent_path(), ec)) { err = "The export folder doesn't exist."; return false; }
    if (fs::exists(file, ec)) { err = "The file already exists."; return false; }
    // Staged next to the target, so the compacted disk lands on the drive that has room for it.
    const fs::path stage = file.parent_path() / (".wsmac-export-" + std::to_string(GetCurrentProcessId()) + "-" + vm.name);
    if (fs::exists(stage, ec)) { err = "A previous export left " + stage.string() + "; remove it first."; return false; }
    fs::create_directories(stage, ec);
    bool ok = !ec && compact(vm.vm_dir() / "disk.qcow2", stage / "disk.qcow2", err);
    for (const char* n : {"opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml"})
        if (ok && !fs::copy_file(vm.vm_dir() / n, stage / n, ec)) { err = std::string("Couldn't copy ") + n + "."; ok = false; }
    if (ok) {
        std::ofstream(stage / "wsmac-instance.json", std::ios::binary)
            << nlohmann::json{{"format", 1}, {"macos", std::string(macos)}, {"exported_from", vm.name}}.dump() << "\n";
        const fs::path part = file.string() + ".part";
        std::vector<std::string> args = {"-cf", part.string(), "-C", stage.string()};
        args.insert(args.end(), member_names().begin(), member_names().end());
        ok = run_tar(args, err) && (fs::rename(part, file, ec), !ec);
        if (!ok) fs::remove(part, ec);
    }
    remove_members(stage);
    return ok;
}

std::string exported_macos(const fs::path& dir) {
    const auto meta = nlohmann::json::parse(read_text(dir / "wsmac-instance.json"), nullptr, false);
    if (!meta.is_object() || !meta.contains("macos") || !meta["macos"].is_string()) return {};
    const std::string slug = meta["macos"].get<std::string>();
    return macos_profile(slug) ? slug : std::string();
}

bool import_instance(const fs::path& file, std::string_view name, const fs::path& dir, const ImageInfo& info, int ssh_port,
                     std::string& err) {
    if (!valid_instance_name(name)) { err = "Invalid instance name."; return false; }
    std::vector<std::string> members;
    if (!list_archive(file, members, err) || !archive_members_ok(members, err) || !archive_types_ok(file, err)) return false;
    std::error_code ec;
    if (fs::exists(dir, ec) && !fs::is_empty(dir, ec)) { err = "The folder " + dir.string() + " isn't empty."; return false; }
    fs::create_directories(dir, ec);
    std::vector<std::string> args = {"-xf", file.string(), "-C", dir.string()};
    args.insert(args.end(), member_names().begin(), member_names().end());
    if (ec || !run_tar(args, err) || !extracted_members_ok(dir, err)) { remove_members(dir); return false; }
    const auto meta = nlohmann::json::parse(read_text(dir / "wsmac-instance.json"), nullptr, false);
    if (!meta.is_object() || !meta.contains("format") || !meta["format"].is_number_integer() || meta["format"].get<int>() != 1) {
        err = meta.is_object() && meta.contains("format") && meta["format"].is_number_integer() && meta["format"].get<int>() > 1
                  ? "This export needs a newer WSMac." : "This isn't a WSMac export.";
        remove_members(dir);
        return false;
    }
    for (const char* image : {"disk.qcow2", "opencore.qcow2"})
        if (!qcow2_member_ok(dir / image, info, err)) { remove_members(dir); return false; }
    // A fresh vm.toml named as registered (contract); the export's is read for its sizes only.
    const std::string toml = imported_vm_toml(name, read_vm_toml(dir / "vm.toml").value_or(VmToml{}), ssh_port);
    std::ofstream out(dir / "vm.toml", std::ios::binary | std::ios::trunc);
    if (!(out << toml).flush()) { err = "WSMac couldn't write the instance's vm.toml."; out.close(); remove_members(dir); return false; }
    return true;
}

bool clone_instance(const VmPaths& src, const VmPaths& dst, const Compact& copy_disk, int ssh_port, std::string& err) {
    std::error_code ec;
    if (fs::exists(dst.vm_dir(), ec)) { err = "An instance named " + dst.name + " exists."; return false; }
    if (!dst.is_default() && fs::exists(dst.config_dir(), ec)) { err = "WSMac's folder for " + dst.name + " exists already."; return false; }
    const auto fail = [&](const std::string& why) {
        err = why;
        std::error_code rec;
        fs::remove_all(dst.vm_dir(), rec);
        if (!dst.is_default()) fs::remove_all(dst.config_dir(), rec);
        return false;
    };
    if (!fs::create_directories(dst.vm_dir(), ec)) return fail("WSMac couldn't make the folder for " + dst.name + ".");
    std::string why;
    if (!copy_disk(src.vm_dir() / "disk.qcow2", dst.vm_dir() / "disk.qcow2", why)) return fail(why);
    for (const char* f : {"opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd"})
        if (!CopyFileW((src.vm_dir() / f).c_str(), (dst.vm_dir() / f).c_str(), TRUE))
            return fail(std::string("WSMac couldn't copy ") + f + ".");
    {
        std::ofstream out(dst.vm_dir() / "vm.toml", std::ios::binary | std::ios::trunc);
        if (!(out << imported_vm_toml(dst.name, read_vm_toml(src.vm_dir() / "vm.toml").value_or(VmToml{}), ssh_port)).flush())
            return fail("WSMac couldn't write the clone's vm.toml.");
    }
    fs::create_directories(dst.config_dir(), ec);
    if (fs::exists(src.guest_dir(), ec)) {
        fs::copy(src.guest_dir(), dst.guest_dir(), fs::copy_options::recursive, ec);
        if (ec) return fail("WSMac couldn't copy the instance's guest key and password.");
        // Security review L4: the copies inherit the instances folder's ACL; the private key must be
        // this account's only from the start, not from its first use.
        const fs::path key = dst.guest_dir() / "id_ed25519";
        if (!restrict_to_current_account(dst.guest_dir(), true) || (fs::exists(key, ec) && !restrict_to_current_account(key)))
            return fail("WSMac couldn't limit the copied guest key to your Windows account.");
    }
    const std::pair<fs::path, fs::path> files[] = {{src.ready_marker(), dst.ready_marker()},
                                                   {src.config_dir() / "macos", dst.config_dir() / "macos"},
                                                   {src.config_dir() / "devtools", dst.config_dir() / "devtools"}};
    for (const auto& [from, to] : files)
        if (fs::exists(from, ec) && !fs::copy_file(from, to, ec))
            return fail("WSMac couldn't copy " + from.filename().string() + ".");
    return true;
}

} // namespace wsm::runtime
