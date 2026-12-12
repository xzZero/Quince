#include "wsm/instance_archive.hpp"

#include "sha256.hpp"
#include "wsm/child_processes.hpp"

#include "wsm/macos_profile.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/vm_toml.hpp"

#include <nlohmann/json.hpp>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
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

// The five members a checksum covers: all but wsmac-instance.json, which holds the sums.
std::vector<std::string> summed_names() { return {member_names().begin(), member_names().end() - 1}; }

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

void remove_members(const fs::path& dir) {
    std::error_code ec;
    for (const auto& n : member_names()) fs::remove(dir / n, ec);
    fs::remove(dir, ec);   // only if now empty
}

// Spawns exe (absolute) with args through run_reims: an argv, no shell, LC_ALL=C. '"' is refused
// because split_reims_args quotes with it.
bool run_tool(const char* exe, const std::vector<std::string>& args, std::string& err, std::string* output) {
    std::string line;
    for (const auto& a : args) {
        if (a.find('"') != std::string::npos) { err = "A path holds a double quote."; return false; }
        line += (line.empty() ? "\"" : " \"") + a + "\"";
    }
    // TAR_OPTIONS would add options to every tar run; POSIXLY_CORRECT changes how GNU tools parse.
    const ReimsRun r = run_reims(exe, "/", line, std::chrono::hours(10), nullptr, {}, {"TAR_OPTIONS", "POSIXLY_CORRECT"});
    if (output) *output = r.output;
    if (!r.started || r.timed_out || r.exit_code != 0) {
        err = fs::path(exe).filename().string() + " failed: " + r.output;
        return false;
    }
    return true;
}

// `sha256sum` of the five summed members in dir, by name. Its lines come in argument order; a
// leading '\' marks an escaped file name.
bool sha256_members(const fs::path& dir, std::map<std::string, std::string>& sums, std::string& err) {
    std::vector<std::string> paths;
    for (const auto& n : summed_names()) paths.push_back((dir / n).string());
    std::string out;
    if (!run_tool("/usr/bin/sha256sum", paths, err, &out)) return false;
    std::istringstream in(out);
    sums.clear();
    for (const auto& n : summed_names()) {
        std::string l;
        if (!std::getline(in, l)) break;
        if (!l.empty() && l[0] == '\\') l.erase(0, 1);
        if (l.size() < 64 || l.find_first_not_of("0123456789abcdef") < 64) break;
        sums[n] = l.substr(0, 64);
    }
    if (sums.size() != summed_names().size()) { err = "sha256sum gave an unexpected answer."; return false; }
    return true;
}

// wsmac-instance.json's "sha256": exactly the five summed members, each 64 lower-case hex digits.
bool sums_shaped(const nlohmann::json& s) {
    bool shaped = s.is_object() && s.size() == summed_names().size();
    for (const auto& n : summed_names()) {
        const auto v = shaped ? s.find(n) : s.end();
        shaped = shaped && v != s.end() && v->is_string() && v->get<std::string>().size() == 64 &&
                 v->get<std::string>().find_first_not_of("0123456789abcdef") == std::string::npos;
    }
    return shaped;
}

// Free bytes where dir will be: statvfs of its nearest existing ancestor.
uint64_t free_bytes_for(fs::path p) {
    std::error_code ec;
    while (!fs::exists(p, ec) && p.has_parent_path() && p != p.parent_path()) p = p.parent_path();
    struct statvfs v{};
    return ::statvfs(p.c_str(), &v) == 0 ? static_cast<uint64_t>(v.f_bavail) * v.f_frsize : 0;
}

// Security review H1: an export's vm.toml is never used. This one is Quince's own, the shape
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
// qemu-img sees the file, then qemu-img's own view, with its virtual size.
bool qcow2_member_ok(const fs::path& p, const ImageInfo& info, uint64_t max_disk_bytes, std::string& err) {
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
    if (const auto vs = j.find("virtual-size"); vs != j.end() && (!vs->is_number_unsigned() || vs->get<uint64_t>() > max_disk_bytes)) {
        err = "The export's " + p.filename().string() + " is too large.";
        return false;
    }
    err.clear();
    return true;
}

// Security review M1: every member must be a regular file (GNU tar shows 'h' for a hard link, 'l'
// for a symlink, and 'c', 'b', 'p', 'd' for the rest).
bool archive_types_ok(const std::vector<ArchiveMember>& members, std::string& err) {
    for (const auto& m : members)
        if (m.type != '-' || m.name.find(" -> ") != std::string::npos || m.name.find(" link to ") != std::string::npos) {
            err = "The export holds a link or a folder, not only files.";
            return false;
        }
    return true;
}

} // namespace

bool read_registry(const fs::path& file, std::string& text, std::string& err) {
    text.clear();
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) return true;   // reims-ctl reads a missing registry as no VMs
    bool ok = fd >= 0;
    char buf[65536];
    for (ssize_t n; ok && (n = ::read(fd, buf, sizeof buf)) != 0;) {
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = false;
        else text.append(buf, static_cast<size_t>(n));
    }
    if (fd >= 0) ::close(fd);
    if (!ok) { text.clear(); err = "Quince couldn't read " + file.string() + "."; }
    return ok;
}

bool write_registry(const fs::path& file, const std::string& text, std::string& err) {
    err = "Quince couldn't write " + file.string() + ".";
    std::error_code ec, lec;   // lec: a missing file is no error here
    // A registry that is a symlink keeps it: the file it leads to is replaced (reims-ctl's own save
    // would replace the link with a file).
    const fs::path target = fs::is_symlink(fs::symlink_status(file, lec)) ? fs::canonical(file, ec) : file;
    if (ec) return false;
    struct stat st{};
    const mode_t mode = ::stat(target.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0644;
    static std::atomic<unsigned> seq{0};
    const fs::path tmp = target.string() + ".quince-" + std::to_string(::getpid()) + "-" + std::to_string(seq++);
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = ::fchmod(fd, mode) == 0;
    for (size_t at = 0; ok && at < text.size();) {
        const ssize_t n = ::write(fd, text.data() + at, text.size() - at);
        if (n < 0 && errno == EINTR) continue;
        ok = n > 0;
        if (ok) at += static_cast<size_t>(n);
    }
    ok = ok && ::fsync(fd) == 0;
    ok = ::close(fd) == 0 && ok;
    ok = ok && ::rename(tmp.c_str(), target.c_str()) == 0;
    if (!ok) { ::unlink(tmp.c_str()); return false; }
    err.clear();
    return true;
}

bool register_vm(const fs::path& registry_file, std::string_view name, const fs::path& dir, std::string& err) {
    if (!valid_instance_name(name)) { err = "Invalid instance name."; return false; }
    const std::string d = dir.string();
    if (d.empty() || d.find_first_of("'\"\r\n") != std::string::npos) { err = "The instance folder's path can't be used."; return false; }
    std::string old;
    if (!read_registry(registry_file, old, err)) return false;   // I1: never rewrite what wasn't read
    std::string text;   // the registry without a top-level "vm = []"
    for (std::istringstream in(old); !in.eof();) {
        std::string line;
        std::getline(in, line);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "name = \"" + std::string(name) + "\"" || line == "name = '" + std::string(name) + "'") {
            err = "An instance named " + std::string(name) + " already exists.";
            return false;
        }
        // L-810: reims-ctl saves an empty registry as "vm = []"; beside a [[vm]] table it is a duplicate key.
        std::string s;
        for (const char c : line) if (c != ' ' && c != '\t') s += c;
        if (s == "vm=[]") continue;
        if (!in.eof() || !line.empty()) text += line + "\n";
    }
    while (!text.empty() && text.front() == '\n') text.erase(0, 1);
    text += (text.empty() ? "" : "\n") + std::string("[[vm]]\nname = \"") + std::string(name) + "\"\ndir = '" + d + "'\n";
    return write_registry(registry_file, text, err);
}

fs::path in_place_mark(const VmPaths& vm) { return vm.config_dir() / ("imported-in-place-" + vm.name); }
fs::path instance_dir_mark(const VmPaths& vm) { return vm.config_dir() / ("instance-dir-" + vm.name); }

bool mark_in_place(const VmPaths& vm, std::string& err) {
    std::error_code ec;
    fs::create_directories(vm.config_dir(), ec);
    std::ofstream f(in_place_mark(vm), std::ios::binary | std::ios::trunc);
    if (!(f << "1\n").flush()) { err = "Quince couldn't record that " + vm.name + " is in your own folder."; return false; }
    return true;
}

bool record_instance_dir(const VmPaths& vm, const fs::path& dir, std::string& err) {
    std::error_code ec;
    fs::create_directories(vm.config_dir(), ec);
    // write_registry's temp file and rename: a crash never leaves a half-written record.
    if (!dir.is_absolute() || !write_registry(instance_dir_mark(vm), dir.string() + "\n", err)) {
        err = "Quince couldn't record " + vm.name + "'s folder.";
        return false;
    }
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
        struct stat st{};
        // st_nlink 1: a hard link would let a later write reach a file outside dir.
        if (::lstat((dir / n).c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != ::getuid()) {
            err = "The export's " + n + " isn't a plain file.";
            return false;
        }
    }
    return true;
}

bool run_tar(const std::vector<std::string>& args, std::string& err, std::string* output) {
    return run_tool("/usr/bin/tar", args, err, output);
}

bool list_archive(const fs::path& tar, std::vector<std::string>& members, std::string& err) {
    std::string out;
    if (!run_tar({"-tf", tar.string()}, err, &out)) return false;
    members.clear();
    std::istringstream in(out);
    for (std::string l; std::getline(in, l);)
        if (!l.empty()) members.push_back(l);
    return true;
}

bool list_archive_verbose(const fs::path& tar, std::vector<ArchiveMember>& out, std::string& err) {
    std::string text;
    if (!run_tar({"--list", "--verbose", "--numeric-owner", "-f", tar.string()}, err, &text)) return false;
    out.clear();
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        if (l.empty()) continue;
        // mode owner/group size date time name: the name is the rest after the fifth field.
        std::istringstream f(l);
        std::string mode, owner, size, date, time, name;
        f >> mode >> owner >> size >> date >> time;
        std::getline(f >> std::ws, name);
        // A size that isn't a plain number (a device's "8,1") stays the largest, so it is refused.
        ArchiveMember m{name, mode.empty() ? '?' : mode[0], UINT64_MAX};
        if (!size.empty() && size.size() < 20 && size.find_first_not_of("0123456789") == std::string::npos) m.size = std::stoull(size);
        out.push_back(std::move(m));
    }
    return true;
}

std::string archive_size_error(const std::vector<ArchiveMember>& m, uint64_t archive_bytes, uint64_t free_bytes,
                               uint64_t max_disk_bytes, const fs::path& dir) {
    const std::map<std::string, uint64_t> caps = {{"disk.qcow2", max_disk_bytes}, {"opencore.qcow2", 1ull << 30},
                                                  {"OVMF_CODE.fd", 64ull << 20},   {"OVMF_VARS.fd", 64ull << 20},
                                                  {"vm.toml", 1ull << 20},         {"wsmac-instance.json", 1ull << 20}};
    uint64_t sum = 1ull << 30;
    for (const auto& x : m) {
        // A GNU sparse member claims its full size while the tar holds only its data (the sparse bomb).
        if (x.size > archive_bytes) return "The export's " + x.name + " claims more data than the file holds.";
        const auto cap = caps.find(x.name);
        if (cap == caps.end() || x.size > cap->second) return "The export's " + x.name + " is too large.";
        sum += x.size;   // no overflow: six members, each at most archive_bytes
    }
    if (sum > free_bytes) {
        constexpr uint64_t gb = 1000000000ull;
        return "Not enough free space in " + dir.string() + ": " + std::to_string((sum + gb - 1) / gb) + " GB needed, " +
               std::to_string(free_bytes / gb) + " GB free.";
    }
    return {};
}

bool extract_members(const fs::path& tar, const fs::path& dir, const std::vector<ArchiveMember>& listed,
                     const std::map<std::string, std::string>& want, std::map<std::string, std::string>& sums, std::string& err) {
    int out[2];
    if (::pipe2(out, O_CLOEXEC) != 0) { err = "Quince couldn't run tar."; return false; }
    const int log = ::memfd_create("quince-tar-stderr", MFD_CLOEXEC);   // tar's messages, apart from the data
    SpawnOptions o;
    o.stdio = {-1, out[1], log};
    o.env = {{"LC_ALL", "C"}};
    o.unset_env = {"TAR_OPTIONS", "POSIXLY_CORRECT"};   // as run_tool
    std::vector<std::string> argv = {"/usr/bin/tar", "-xOf", tar.string()};
    argv.insert(argv.end(), member_names().begin(), member_names().end());
    const pid_t pid = spawn_owned(argv, o);
    ::close(out[1]);
    if (pid < 0) {
        ::close(out[0]);
        if (log >= 0) ::close(log);
        err = "Quince couldn't run tar.";
        return false;
    }
    std::vector<char> buf(1 << 20);
    bool ok = true;
    sums.clear();
    for (const auto& m : listed) {
        const int fd = ::open((dir / m.name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) { err = "Quince couldn't write the export's " + m.name + "."; ok = false; break; }
        Sha256 h;
        for (uint64_t left = m.size; ok && left > 0;) {
            const ssize_t n = ::read(out[0], buf.data(), static_cast<size_t>(std::min<uint64_t>(left, buf.size())));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { err = "The export is damaged: " + m.name + " ends early."; ok = false; break; }
            h.add(buf.data(), static_cast<size_t>(n));
            left -= static_cast<uint64_t>(n);
            for (ssize_t at = 0; ok && at < n;) {
                const ssize_t w = ::write(fd, buf.data() + at, static_cast<size_t>(n - at));
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) { err = "Quince couldn't write the export's " + m.name + "."; ok = false; }
                else at += w;
            }
        }
        if (::close(fd) != 0 && ok) { err = "Quince couldn't write the export's " + m.name + "."; ok = false; }
        if (!ok) break;
        sums[m.name] = h.hex();
        if (const auto w = want.find(m.name); w != want.end() && w->second != sums[m.name]) {
            err = "The export is damaged: " + m.name + " doesn't match its checksum.";
            ok = false;
            break;
        }
    }
    char extra;
    if (ok && ::read(out[0], &extra, 1) > 0) { err = "The export is damaged: it holds more data than listed."; ok = false; }
    ::close(out[0]);   // a tar still writing gets SIGPIPE
    std::optional<int> rc;
    if (ok) rc = wait_owned(pid, std::chrono::minutes(1));
    else kill_owned(pid, std::chrono::milliseconds(500));
    if (ok && rc != 0) {
        std::string said(4096, '\0');
        const ssize_t n = log >= 0 ? ::pread(log, said.data(), said.size(), 0) : 0;
        said.resize(n > 0 ? static_cast<size_t>(n) : 0);
        if (!rc) kill_owned(pid, std::chrono::milliseconds(500));
        err = "tar failed: " + said;
        ok = false;
    }
    if (log >= 0) ::close(log);
    return ok;
}

bool export_instance(const VmPaths& vm, std::string_view macos, const fs::path& file, const Compact& compact, std::string& err) {
    std::error_code ec;
    if (file.extension() != ".tar") { err = "The export file must end in .tar."; return false; }
    if (!fs::is_directory(file.parent_path(), ec)) { err = "The export folder doesn't exist."; return false; }
    if (fs::exists(fs::symlink_status(file, ec))) { err = "The file already exists."; return false; }
    // Staged next to the target, so the compacted disk lands on the drive that has room for it.
    const fs::path stage = file.parent_path() / (".quince-export-" + std::to_string(::getpid()) + "-" + vm.name);
    if (fs::exists(fs::symlink_status(stage, ec))) { err = "A previous export left " + stage.string() + "; remove it first."; return false; }
    if (!wsm::core::ensure_private_dir(stage)) { err = "Quince couldn't make " + stage.string() + "."; return false; }
    bool ok = compact(vm.vm_dir() / "disk.qcow2", stage / "disk.qcow2", err);
    for (const char* n : {"opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd", "vm.toml"})
        if (ok && !fs::copy_file(vm.vm_dir() / n, stage / n, ec)) { err = std::string("Couldn't copy ") + n + "."; ok = false; }
    std::map<std::string, std::string> sums;
    if (ok) ok = sha256_members(stage, sums, err);
    if (ok) {
        std::ofstream(stage / "wsmac-instance.json", std::ios::binary)
            << nlohmann::json{{"format", 1}, {"macos", std::string(macos)}, {"exported_from", vm.name}, {"sha256", sums}}.dump() << "\n";
        const fs::path part = file.string() + ".part";
        // pax, owner 0/0, mode 0600: none of this host's accounts or modes travel.
        std::vector<std::string> args = {"-cf", part.string(), "--format=posix", "--numeric-owner", "--owner=0", "--group=0",
                                         "--mode=0600", "-C", stage.string()};
        args.insert(args.end(), member_names().begin(), member_names().end());
        // Quince makes .part itself, 0600 and never through a link; tar writes into it and keeps the mode.
        const int made = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (made < 0) {
            err = "Quince couldn't create " + part.string() + (errno == EEXIST ? ": it already exists." : ".");
            ok = false;
        } else {
            ::close(made);
            ok = run_tar(args, err);
            if (ok && ::renameat2(AT_FDCWD, part.c_str(), AT_FDCWD, file.c_str(), RENAME_NOREPLACE) != 0) {
                err = errno == EEXIST ? "The file already exists." : "Quince couldn't rename " + part.string() + ".";
                ok = false;
            }
            if (!ok) fs::remove(part, ec);   // ours: made with O_EXCL above
        }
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
                     std::string& err, uint64_t max_disk_bytes) {
    if (!valid_instance_name(name)) { err = "Invalid instance name."; return false; }
    // 0. A regular file (lstat: a FIFO would block the job, a link is not followed) that starts as a
    // tar (ustar magic at 257: no compressed or foreign archive reaches tar's auto-detection).
    struct stat listed_st{};
    if (::lstat(file.c_str(), &listed_st) != 0 || !S_ISREG(listed_st.st_mode)) {
        err = "Quince couldn't read " + file.string() + " as a file.";
        return false;
    }
    {
        char head[512] = {};
        std::ifstream f(file, std::ios::binary);
        if (!f.read(head, sizeof head) || std::memcmp(head + 257, "ustar", 5) != 0) { err = "This isn't a Quince or WSMac export."; return false; }
    }
    // 1-2. Names, types and sizes, from one listing, before anything is written.
    std::vector<ArchiveMember> listed;
    if (!list_archive_verbose(file, listed, err)) {
        // L-407: a cut-off export fails here, before anything is written.
        if (err.find("Unexpected EOF") != std::string::npos) err = "The export is damaged: the file ends early.";
        return false;
    }
    std::vector<std::string> names;
    for (const auto& m : listed) names.push_back(m.name);
    if (!archive_members_ok(names, err) || !archive_types_ok(listed, err)) return false;
    std::error_code ec;
    const uint64_t archive_bytes = static_cast<uint64_t>(listed_st.st_size);
    if (auto why = archive_size_error(listed, archive_bytes, free_bytes_for(dir), max_disk_bytes, dir); !why.empty()) {
        err = std::move(why);
        return false;
    }
    const auto st = fs::symlink_status(dir, ec);
    if (fs::exists(st) && (st.type() != fs::file_type::directory || !fs::is_empty(dir, ec))) {
        err = "The folder " + dir.string() + " isn't empty.";
        return false;
    }
    if (!wsm::core::ensure_private_dir(dir)) { err = "Quince couldn't make the folder " + dir.string() + "."; return false; }
    const auto fail = [&] { remove_members(dir); return false; };
    // L-407: the checksums first (wsmac-instance.json is the tar's last member; tar seeks to it), so each
    // member is checked as it streams out, not after the whole export is on disk.
    std::map<std::string, std::string> want, sums;
    {
        std::string text, ignored;
        const auto pre = run_tar({"-xOf", file.string(), "wsmac-instance.json"}, ignored, &text)
                             ? nlohmann::json::parse(text, nullptr, false) : nlohmann::json();
        const auto s = pre.is_object() ? pre.find("sha256") : pre.end();
        if (pre.is_object() && s != pre.end() && sums_shaped(*s))   // else step 7 refuses it after extraction
            for (const auto& n : summed_names()) want[n] = s->at(n).get<std::string>();
    }
    // 3-5. Only the six, written by Quince (new files, 0600, never through a link); each must then be a plain file of ours.
    if (!extract_members(file, dir, listed, want, sums, err) || !extracted_members_ok(dir, err)) return fail();
    // The tar extracted must be the one listed: same file, size and mtime.
    struct stat now_st{};
    if (::lstat(file.c_str(), &now_st) != 0 || now_st.st_dev != listed_st.st_dev || now_st.st_ino != listed_st.st_ino ||
        now_st.st_size != listed_st.st_size || now_st.st_mtim.tv_sec != listed_st.st_mtim.tv_sec ||
        now_st.st_mtim.tv_nsec != listed_st.st_mtim.tv_nsec) {
        err = file.string() + " changed while Quince was importing it.";
        return fail();
    }
    for (const auto& n : member_names())
        if (!restrict_to_current_account(dir / n)) { err = "Quince couldn't make the export's " + n + " private."; return fail(); }
    // 6. Format.
    const auto meta = nlohmann::json::parse(read_text(dir / "wsmac-instance.json"), nullptr, false);
    if (!meta.is_object() || !meta.contains("format") || !meta["format"].is_number_integer() || meta["format"].get<int>() != 1) {
        err = meta.is_object() && meta.contains("format") && meta["format"].is_number_integer() && meta["format"].get<int>() > 1
                  ? "This export needs a newer Quince." : "This isn't a Quince or WSMac export.";
        return fail();
    }
    // 7. Checksums (L-402: they show damage, not tampering). A WSMac export has none.
    if (const auto s = meta.find("sha256"); s == meta.end()) {
        std::cerr << "[instances] " << file.string() << " has no checksums (a WSMac export); imported without them\n";
    } else {
        if (!sums_shaped(*s)) { err = "This isn't a Quince or WSMac export."; return fail(); }
        // sums: hashed as the members were extracted (L-407).
        for (const auto& n : summed_names())
            if (sums[n] != s->at(n).get<std::string>()) { err = "The export is damaged: " + n + " doesn't match its checksum."; return fail(); }
    }
    // 8. The qcow2 members.
    for (const char* image : {"disk.qcow2", "opencore.qcow2"})
        if (!qcow2_member_ok(dir / image, info, max_disk_bytes, err)) return fail();
    // 9. A fresh vm.toml named as registered (contract); the export's is read for its sizes only.
    const std::string toml = imported_vm_toml(name, read_vm_toml(dir / "vm.toml").value_or(VmToml{}), ssh_port);
    std::ofstream out(dir / "vm.toml", std::ios::binary | std::ios::trunc);
    if (!(out << toml).flush()) { err = "Quince couldn't write the instance's vm.toml."; out.close(); return fail(); }
    return true;
}

bool clone_instance(const VmPaths& src, const VmPaths& dst, const Compact& copy_disk, int ssh_port, std::string& err) {
    std::error_code ec;
    if (fs::exists(dst.vm_dir(), ec)) { err = "An instance named " + dst.name + " exists."; return false; }
    if (!dst.is_default() && fs::exists(dst.config_dir(), ec)) { err = "Quince's folder for " + dst.name + " exists already."; return false; }
    const auto fail = [&](const std::string& why) {
        err = why;
        remove_tree_no_follow(dst.vm_dir());
        if (!dst.is_default()) remove_tree_no_follow(dst.config_dir());
        return false;
    };
    if (!fs::create_directories(dst.vm_dir(), ec)) return fail("Quince couldn't make the folder for " + dst.name + ".");
    std::string why;
    if (!copy_disk(src.vm_dir() / "disk.qcow2", dst.vm_dir() / "disk.qcow2", why)) return fail(why);
    for (const char* f : {"opencore.qcow2", "OVMF_CODE.fd", "OVMF_VARS.fd"})
        if (!fs::copy_file(src.vm_dir() / f, dst.vm_dir() / f, fs::copy_options::none, ec))   // fails if the target exists
            return fail(std::string("Quince couldn't copy ") + f + ".");
    {
        std::ofstream out(dst.vm_dir() / "vm.toml", std::ios::binary | std::ios::trunc);
        if (!(out << imported_vm_toml(dst.name, read_vm_toml(src.vm_dir() / "vm.toml").value_or(VmToml{}), ssh_port)).flush())
            return fail("Quince couldn't write the clone's vm.toml.");
    }
    fs::create_directories(dst.config_dir(), ec);
    if (fs::exists(src.guest_dir(), ec)) {
        fs::copy(src.guest_dir(), dst.guest_dir(), fs::copy_options::recursive, ec);
        if (ec) return fail("Quince couldn't copy the instance's guest key and password.");
        // Security review L4: the copies get the umask's modes; the private key must be this user's
        // only from the start, not from its first use.
        bool ok = wsm::core::ensure_private_dir(dst.guest_dir());
        for (auto it = fs::recursive_directory_iterator(dst.guest_dir(), ec); ok && !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            ok = it->is_directory(ec) && !it->is_symlink(ec) ? wsm::core::ensure_private_dir(it->path())
                                                               : restrict_to_current_account(it->path());
        if (!ok || ec) return fail("Quince couldn't make the copied guest key private.");
    }
    const std::pair<fs::path, fs::path> files[] = {{src.ready_marker(), dst.ready_marker()},
                                                   {src.config_dir() / "devtools", dst.config_dir() / "devtools"}};
    for (const auto& [from, to] : files)
        if (fs::exists(from, ec) && !fs::copy_file(from, to, ec))
            return fail("Quince couldn't copy " + from.filename().string() + ".");
    // P4 V2: the macOS slug as export writes it, so the clone of a default with no record (Tahoe) keeps reims Metal.
    if (const std::string macos = instance_macos(src); macos_profile(macos) && !(std::ofstream(dst.config_dir() / "macos") << macos << "\n"))
        return fail("Quince couldn't record the clone's macOS version.");
    return true;
}

} // namespace wsm::runtime
