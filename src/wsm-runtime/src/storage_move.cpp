#include "wsm/storage_move.hpp"

#include "wsm/drive_kind.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/vm_paths.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <linux/magic.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <memory>

namespace wsm::runtime {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kNames[3] = {"vms", "installers", "tmp"};
constexpr const char* kRuntimeDir = "Quince-Runtime";
constexpr size_t kChunk = 8u << 20;

fs::path link_path(const fs::path& root, int i) {
    return i == 2 ? root / "cache" / "tmp" : root / "runtime" / "reims-ctl" / kNames[i];
}
// The switch's temporary symlink beside a storage link.
fs::path new_link_path(const fs::path& link) { return fs::path(link).concat(".quince-new"); }

std::string u8(const fs::path& p) { return p.string(); }
fs::path from_u8(const std::string& s) { return fs::path(s); }

bool is_link(const fs::path& p) {
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
}
bool lexists(const fs::path& p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0;
}

// a equals b or lies under it, by component.
bool same_or_under(const fs::path& a, const fs::path& b) {
    const auto rel = a.lexically_normal().lexically_relative(b.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}
// The path as Linux resolves it (symlinks, "..") with any missing tail; every overlap check
// compares these (H1).
fs::path real(const fs::path& p) {
    const auto f = share_final_path(p);
    return f ? fs::path(*f) : p;
}
bool overlap(const fs::path& a, const fs::path& b) {
    const auto x = real(a), y = real(b);
    return same_or_under(x, y) || same_or_under(y, x);
}

// FIPS 180-4 SHA-256. No crypto library is a dependency of quince-core, and the copy needs only this.
class Sha256 {
public:
    void add(const void* data, size_t n) {
        const auto* p = static_cast<const unsigned char*>(data);
        total_ += n;
        while (n) {
            const size_t take = std::min(n, size_t(64) - used_);
            std::memcpy(buf_ + used_, p, take);
            used_ += take; p += take; n -= take;
            if (used_ == 64) { block(buf_); used_ = 0; }
        }
    }
    std::string hex() {
        const uint64_t bits = total_ * 8;
        const unsigned char pad = 0x80, zero = 0;
        add(&pad, 1);
        while (used_ != 56) add(&zero, 1);
        unsigned char len[8];
        for (int i = 0; i < 8; ++i) len[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
        add(len, 8);
        static const char* digits = "0123456789abcdef";
        std::string s;
        for (uint32_t v : h_)
            for (int i = 28; i >= 0; i -= 4) s += digits[(v >> i) & 15];
        return s;
    }

private:
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const unsigned char* b) {
        static constexpr uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(b[4 * i]) << 24 | uint32_t(b[4 * i + 1]) << 16 | uint32_t(b[4 * i + 2]) << 8 | b[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h_[0], bb = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
            h = g; g = f; f = e; e = d + t1; d = c; c = bb; bb = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += bb; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }
    uint32_t h_[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char buf_[64]{};
    size_t used_ = 0;
    uint64_t total_ = 0;
};

struct Fd {
    int fd;
    explicit Fd(int f) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { if (fd >= 0) ::close(fd); }
};

// The files and folders a move copies: regular files and folders only. No symlinks (their target
// is not ours to copy), sockets, fifos, devices, or QEMU's pid and socket files.
void walk(const fs::path& base, const fs::path& rel, json& files, json& dirs) {
    std::error_code ec;
    for (fs::directory_iterator it(base / rel, ec), end; !ec && it != end; it.increment(ec)) {
        const auto st = it->symlink_status(ec);
        if (ec) { ec.clear(); continue; }
        const fs::path r = rel / it->path().filename();
        if (fs::is_directory(st)) {
            dirs.push_back(u8(r));
            walk(base, r, files, dirs);
        } else if (fs::is_regular_file(st) && r.filename() != "qemu.pid" && r.extension() != ".sock") {
            files.push_back({{"rel", u8(r)}, {"size", static_cast<uint64_t>(it->file_size(ec))}, {"sha256", ""}, {"done", false}});
        }
    }
}

// Atomically (temp file, fsync, rename, fsync of the folder), 0600.
bool save(const fs::path& root, const json& j) { return wsm::core::write_secret_file(move_journal_path(root), j.dump(1)); }
bool write_storage_path(const fs::path& root, const fs::path& target) {
    return wsm::core::write_secret_file(root / "runtime" / "config" / "storage-path.txt", u8(target) + "\n");
}

json fail(const std::string& why) { return {{"ok", false}, {"error", why}}; }

struct Ctl {
    JobControl* c;
    const MoveEnv& env;
    bool cancelled() const { return c && c->cancelled(); }
    void progress(int percent, const std::string& stage) const { if (c) c->progress(percent, stage); }
    void cancellable(bool can) const { if (c) c->set_cancellable(can); }
    bool step(const char* s) const { return !env.keep_going || env.keep_going(s); }
};

// The storage-relative path "vms/a/disk.qcow2" under the move's source.
fs::path source_of(const json& j, const std::string& rel) {
    const auto r = from_u8(rel);
    const auto top = r.begin()->string();
    for (int i = 0; i < 3; ++i)
        if (top == kNames[i]) return from_u8(j.at("src")[i].get<std::string>()) / r.lexically_relative(*r.begin());
    return {};
}

bool write_all(int fd, const char* p, size_t n) {
    while (n) {
        const ssize_t put = ::write(fd, p, n);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
        p += put; n -= static_cast<size_t>(put);
    }
    return true;
}

// A source file's identity when it was copied: size, mtime (ns) and inode (C1). Any change after
// the copy (a VM that started anyway, a user's edit) means the copy is stale.
json stat_json(const struct stat& st) {
    return json::array({static_cast<uint64_t>(st.st_size), static_cast<uint64_t>(st.st_mtim.tv_sec) * 1000000000ull + static_cast<uint64_t>(st.st_mtim.tv_nsec),
                        static_cast<uint64_t>(st.st_ino)});
}
bool source_unchanged(const json& j, const json& f) {
    struct stat st{};
    return f.contains("src_stat") && ::lstat(source_of(j, f.at("rel").get<std::string>()).c_str(), &st) == 0 && stat_json(st) == f.at("src_stat");
}

// The VM whose qemu.pid in vms names a live process. Read in the old storage itself, not through
// the link (running_instance), which may already lead to the new place.
std::optional<std::string> running_in(const fs::path& vms) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(vms, ec)) {
        std::ifstream f(e.path() / "qemu.pid");
        pid_t pid = 0;
        if ((f >> pid) && pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM)) return e.path().filename().string();
    }
    return std::nullopt;
}

// RENAME_EXCHANGE (the switch of a plain folder) fails on NFS and some other filesystems: tried in
// dir before the switch begins, so a switch never stops half way for it (I3).
bool exchange_works(const fs::path& dir) {
    const auto a = dir / ".quince-probe-a", b = dir / ".quince-probe-b";
    ::unlink(a.c_str());
    ::unlink(b.c_str());
    const bool ok = ::symlink("a", a.c_str()) == 0 && ::symlink("b", b.c_str()) == 0 &&
                    ::renameat2(AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), RENAME_EXCHANGE) == 0;
    ::unlink(a.c_str());
    ::unlink(b.c_str());
    return ok;
}

enum class Copy { Ok, Failed, Cancelled };

// src -> dst.part (hashed while read, fsynced, the source's mode) -> rename to dst.
Copy copy_hashed(const fs::path& src, const fs::path& dst, const Ctl& ctl, uint64_t& done, uint64_t total, std::string& hex,
                 struct stat& st) {
    Fd in(::open(src.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (in.fd < 0 || ::fstat(in.fd, &st) != 0 || !S_ISREG(st.st_mode)) return Copy::Failed;
    const fs::path part = fs::path(dst).concat(".part");
    Copy result = Copy::Ok;
    {
        Fd out(::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (out.fd < 0) return Copy::Failed;
        Sha256 sha;
        std::unique_ptr<char[]> buf(new char[kChunk]);
        for (;;) {
            if (ctl.cancelled()) { result = Copy::Cancelled; break; }
            const ssize_t got = ::read(in.fd, buf.get(), kChunk);
            if (got < 0 && errno == EINTR) continue;
            if (got < 0) { result = Copy::Failed; break; }
            if (got == 0) break;
            sha.add(buf.get(), static_cast<size_t>(got));
            if (!write_all(out.fd, buf.get(), static_cast<size_t>(got))) { result = Copy::Failed; break; }
            done += static_cast<uint64_t>(got);
            ctl.progress(static_cast<int>(total ? done * 80 / total : 0), "Copying");
        }
        if (result == Copy::Ok && (::fchmod(out.fd, st.st_mode & 07777) != 0 || ::fsync(out.fd) != 0)) result = Copy::Failed;
        if (result == Copy::Ok) hex = sha.hex();
    }
    if (result != Copy::Ok) { ::unlink(part.c_str()); return result; }
    if (::rename(part.c_str(), dst.c_str()) != 0) return Copy::Failed;
    wsm::core::secret_detail::fsync_dir(dst.parent_path());
    return Copy::Ok;
}

// The destination file's SHA-256 read from the disk, not the page cache (its clean pages dropped).
std::string disk_hash(const fs::path& p, uint64_t& size) {
    Fd in(::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (in.fd < 0) return {};
    ::posix_fadvise(in.fd, 0, 0, POSIX_FADV_DONTNEED);
    Sha256 sha;
    std::unique_ptr<char[]> buf(new char[kChunk]);
    size = 0;
    for (;;) {
        const ssize_t got = ::read(in.fd, buf.get(), kChunk);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return {};
        if (got == 0) break;
        sha.add(buf.get(), static_cast<size_t>(got));
        size += static_cast<uint64_t>(got);
    }
    return sha.hex();
}

// Before the switch only: deletes what this move wrote in the destination; the links and the
// original were never touched. Anything else in the destination stays.
json rollback(const fs::path& root, const json& j) {
    const auto to = from_u8(j.at("to").get<std::string>());
    const auto gone = [](const fs::path& p) { return ::unlink(p.c_str()) == 0 || errno == ENOENT || errno == ENOTDIR; };
    bool all = true;
    for (const auto& f : j.at("files")) {
        const auto p = to / from_u8(f.at("rel").get<std::string>());
        all = gone(p) && all;
        all = gone(fs::path(p).concat(".part")) && all;
    }
    // L-321 T2: the journal stays, so the leftover is reported and a second roll back can finish.
    if (!all) return fail("Quince couldn't delete all of the partial copy in " + u8(to) + ". Check the folder's permissions and roll back again.");
    const auto& dirs = j.at("dirs");
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) ::rmdir((to / from_u8(it->get<std::string>())).c_str());
    for (const char* n : kNames) ::rmdir((to / n).c_str());
    ::rmdir(to.c_str());   // only when empty
    std::error_code ec;
    fs::remove(move_journal_path(root), ec);
    return {{"ok", true}};
}

// One storage link to its new target, atomically: a symlink made at <link>.quince-new, then
// rename() over the old link, or for a plain folder (no storage chosen at setup) an exchange of
// the two (RENAME_EXCHANGE), after which the folder is kept as <link>.pre-move. The link is the
// old storage or the new one at every moment, never missing.
std::string switch_link(const fs::path& root, json& j, int i, const fs::path& target, const Ctl& ctl, bool& stopped) {
    const auto link = link_path(root, i), tmp = new_link_path(link);
    const auto old = from_u8(j.at("old")[i].get<std::string>());
    const std::string again = "Quince couldn't switch to the new location. Resume the move.";
    // A crash after the exchange left the old folder at tmp: it becomes the old copy now.
    if (lexists(tmp) && !is_link(tmp)) {
        if (::renameat2(AT_FDCWD, tmp.c_str(), AT_FDCWD, old.c_str(), RENAME_NOREPLACE) != 0)
            return "Quince couldn't keep the old copy at " + u8(old) + ". Resume the move.";
        wsm::core::secret_detail::fsync_dir(link.parent_path());
    }
    std::error_code ec;
    if (is_link(link) && fs::read_symlink(link, ec) == target) return {};   // done by an earlier pass
    ::unlink(tmp.c_str());   // a symlink left by a crashed pass
    if (::symlink(target.c_str(), tmp.c_str()) != 0) return again;
    if (!ctl.step("link-dir")) { stopped = true; return {}; }
    if (is_link(link) || !lexists(link)) {
        if (::rename(tmp.c_str(), link.c_str()) != 0) return again;
    } else {
        struct stat st{};
        if (::lstat(link.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return "Quince couldn't switch to the new location: " + u8(link) + " isn't a folder.";
        if (lexists(old)) return "Quince couldn't switch to the new location: " + u8(old) + " is in the way. Move it elsewhere and resume.";
        if (::renameat2(AT_FDCWD, tmp.c_str(), AT_FDCWD, link.c_str(), RENAME_EXCHANGE) != 0) return again;
        wsm::core::secret_detail::fsync_dir(link.parent_path());
        if (!ctl.step("link-exchanged")) { stopped = true; return {}; }
        if (::renameat2(AT_FDCWD, tmp.c_str(), AT_FDCWD, old.c_str(), RENAME_NOREPLACE) != 0)
            return "Quince couldn't keep the old copy at " + u8(old) + ". Resume the move.";
    }
    wsm::core::secret_detail::fsync_dir(link.parent_path());
    if (!ctl.step("link")) stopped = true;
    return {};
}

// I3: a switch that can't finish goes back. Each switched link returns to the old storage in one
// atomic rename (an exchange for a plain folder, kept as <link>.pre-move), last link first.
std::string unswitch(const fs::path& root, const json& j) {
    const auto to = from_u8(j.at("to").get<std::string>());
    std::error_code ec;
    for (int i = 2; i >= 0; --i) {
        const auto link = link_path(root, i), tmp = new_link_path(link);
        const auto old = from_u8(j.at("old")[i].get<std::string>()), src = from_u8(j.at("src")[i].get<std::string>());
        const std::string again = "Quince couldn't put " + u8(link) + " back. Nothing was deleted; roll back again.";
        if (lexists(tmp) && !is_link(tmp)) {   // exchanged, not kept yet: exchange back
            if (::renameat2(AT_FDCWD, tmp.c_str(), AT_FDCWD, link.c_str(), RENAME_EXCHANGE) != 0) return again;
        } else if (is_link(link) && fs::read_symlink(link, ec) == to / kNames[i]) {
            if (src == link) {   // a plain folder, kept at old
                struct stat st{};
                if (::lstat(old.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return again;
                if (::renameat2(AT_FDCWD, old.c_str(), AT_FDCWD, link.c_str(), RENAME_EXCHANGE) != 0) return again;
                if (is_link(old)) ::unlink(old.c_str());   // the new symlink, now at old
            } else {
                ::unlink(tmp.c_str());
                if (::symlink(src.c_str(), tmp.c_str()) != 0 || ::rename(tmp.c_str(), link.c_str()) != 0) return again;
            }
        }
        if (is_link(tmp)) ::unlink(tmp.c_str());
        wsm::core::secret_detail::fsync_dir(link.parent_path());
    }
    if (runtime_storage_path(root) == to) {   // recorded just before "switched"
        const auto from = from_u8(j.value("from", ""));
        if (from.empty() || from == root / "runtime" / "reims-ctl") fs::remove(root / "runtime" / "config" / "storage-path.txt", ec);
        else if (!write_storage_path(root, from)) return "Quince couldn't record the old location. Roll back again.";
    }
    return {};
}

json run(const fs::path& root, json& j, const Ctl& ctl) {
    const auto to = from_u8(j.at("to").get<std::string>());
    const json interrupted = fail("The storage move was interrupted. Resume it or roll it back.");
    auto cancelled = [&] {
        const auto r = rollback(root, j);
        return r.at("ok") == true ? fail("Cancelled.") : r;   // a failed rollback must not look like a clean cancel
    };
    std::error_code ec;
    // M2: the new location must be the folder the move made, on the same drive; never made again
    // here (an unmounted drive would leave an empty folder on another one).
    struct stat ts{};
    if (::stat(to.c_str(), &ts) != 0 || !S_ISDIR(ts.st_mode))
        return fail("The new location " + u8(to) + " isn't there. Connect its drive and resume, or roll the move back.");
    if (j.contains("to_dev") && j.at("to_dev") != static_cast<uint64_t>(ts.st_dev))
        return fail("The new location " + u8(to) + " is on another drive than when the move began. Connect the right drive and resume, or roll the move back.");
    if (j.at("state") == "copying") {
        ctl.cancellable(true);
        for (const char* n : kNames) fs::create_directories(to / n, ec);
        for (const auto& d : j.at("dirs")) {
            const auto rel = d.get<std::string>();
            fs::create_directories(to / from_u8(rel), ec);
            const auto mode = fs::status(source_of(j, rel), ec).permissions();
            if (!ec) fs::permissions(to / from_u8(rel), mode | fs::perms::owner_all, ec);   // the copy must stay writable by us
        }
        uint64_t total = 0, done = 0;
        for (const auto& f : j.at("files")) {
            total += f.at("size").get<uint64_t>();
            // A crash leaves a half-written .part; it is never the file itself.
            ::unlink((to / from_u8(f.at("rel").get<std::string>())).concat(".part").c_str());
        }
        for (auto& f : j["files"]) {
            if (ctl.cancelled()) return cancelled();
            const auto rel = f.at("rel").get<std::string>();
            const auto dst = to / from_u8(rel);
            if (f.at("done").get<bool>() && fs::file_size(dst, ec) == f.at("size").get<uint64_t>() && !ec && source_unchanged(j, f)) {
                done += f.at("size").get<uint64_t>();
                continue;
            }
            std::string hex;
            struct stat src_st{};
            const Copy c = copy_hashed(source_of(j, rel), dst, ctl, done, total, hex, src_st);
            if (c == Copy::Cancelled) return cancelled();
            if (c == Copy::Failed) return fail("Quince couldn't copy " + rel + ". Check the drive and resume.");
            f["sha256"] = hex;
            f["src_stat"] = stat_json(src_st);
            f["size"] = static_cast<uint64_t>(src_st.st_size);   // a file that changed since the walk
            f["done"] = true;
            if (!save(root, j)) return fail("Quince couldn't save the move's progress.");
            if (!ctl.step("file")) return interrupted;
        }
        j["state"] = "copied";
        if (!save(root, j)) return fail("Quince couldn't save the move's progress.");
        if (!ctl.step("copied")) return interrupted;
    }
    if (j.at("state") == "copied") {
        uint64_t total = 0, done = 0;
        for (const auto& f : j.at("files")) total += f.at("size").get<uint64_t>();
        for (auto& f : j["files"]) {
            if (ctl.cancelled()) return cancelled();
            const auto rel = f.at("rel").get<std::string>();
            uint64_t size = 0;
            const auto hex = disk_hash(to / from_u8(rel), size);
            if (hex.empty() || hex != f.at("sha256").get<std::string>() || size != f.at("size").get<uint64_t>()) {
                f["done"] = false;
                j["state"] = "copying";
                save(root, j);
                return fail("A copied file didn't match the original (" + rel + "). Resume to copy it again, or roll back.");
            }
            done += size;
            ctl.progress(static_cast<int>(80 + (total ? done * 19 / total : 19)), "Checking the copy");
        }
        // C1: nothing may have changed the original since it was copied, and no VM may run there.
        if (const auto running = running_in(from_u8(j.at("src")[0].get<std::string>()))) return fail(one_vm_message(*running));
        for (auto& f : j["files"])
            if (!source_unchanged(j, f)) {
                f["done"] = false;
                j["state"] = "copying";
                save(root, j);
                return fail("A file changed during the move (" + f.at("rel").get<std::string>() + "). Resume to copy it again, or roll back.");
            }
        for (int i = 0; i < 3; ++i)
            if (const auto link = link_path(root, i); lexists(link) && !is_link(link) && !exchange_works(link.parent_path()))
                return fail("The filesystem of " + u8(link.parent_path()) + " can't switch folders in one step, so Quince didn't switch. Roll the move back.");
        {   // M3: the whole copy on the drive before the links lead there
            Fd d(::open(to.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
            if (d.fd < 0 || ::syncfs(d.fd) != 0) return fail("Quince couldn't write the copy out to the drive. Resume the move.");
        }
        ctl.cancellable(false);
        j["state"] = "switching";
        if (!save(root, j)) return fail("Quince couldn't save the move's progress.");
        if (!ctl.step("switching")) return interrupted;
    }
    if (j.at("state") == "switching") {
        ctl.progress(99, "Switching to the new location");
        for (int i = 0; i < 3; ++i) {
            const auto target = to / kNames[i];
            bool stopped = false;
            if (const auto why = switch_link(root, j, i, target, ctl, stopped); !why.empty()) return fail(why);
            if (stopped) return interrupted;
        }
        if (!write_storage_path(root, to)) return fail("Quince couldn't record the new location. Resume the move.");
        j["state"] = "switched";
        if (!save(root, j)) return fail("Quince couldn't save the move's progress.");
    }
    ctl.progress(100, "Done");
    return {{"ok", true}, {"path", u8(to)}, {"same_volume", j.value("same_volume", false)}};
}

// "ext4", "xfs", ... for a statfs f_type; the hex value when unknown.
std::string fs_type_name(long type) {
    switch (static_cast<unsigned long>(type)) {
    case EXT4_SUPER_MAGIC: return "ext4";   // ext2 and ext3 share it
    case XFS_SUPER_MAGIC: return "xfs";
    case BTRFS_SUPER_MAGIC: return "btrfs";
    case MSDOS_SUPER_MAGIC: return "vfat";
    case 0x2011BAB0UL: return "exfat";
    case 0x5346544EUL: return "ntfs";     // the old kernel driver
    case 0x7366746EUL: return "ntfs3";
    case FUSE_SUPER_MAGIC: return "fuseblk";
    case NFS_SUPER_MAGIC: return "nfs";
    case CIFS_SUPER_MAGIC: case SMB2_SUPER_MAGIC: return "cifs";
    case TMPFS_MAGIC: return "tmpfs";
    case OVERLAYFS_SUPER_MAGIC: return "overlay";
    case SQUASHFS_MAGIC: return "squashfs";
    case PROC_SUPER_MAGIC: return "proc";
    case SYSFS_MAGIC: return "sysfs";
    default: {
        char hex[32];
        snprintf(hex, sizeof(hex), "0x%lx", static_cast<unsigned long>(type));
        return hex;
    }
    }
}

// /sys/block/<disk>/removable of the device holding p ("1": a card reader, a USB stick).
bool removable(const fs::path& p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return false;
    std::error_code ec;
    auto dev = fs::canonical("/sys/dev/block/" + std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev)), ec);
    if (ec) return false;   // no device (btrfs subvolume, network): drive_kind judges it
    if (fs::exists(dev / "partition", ec)) dev = dev.parent_path();
    std::ifstream f(dev / "removable");
    char c = 0;
    return (f >> c) && c == '1';
}

} // namespace

MoveEnv real_move_env() {
    MoveEnv e;
    e.free_bytes = [](const fs::path& p) -> uint64_t {
        struct statvfs v{};
        return ::statvfs(existing_ancestor(p).c_str(), &v) == 0 ? uint64_t(v.f_bavail) * v.f_frsize : 0;
    };
    e.volume_fs = [](const fs::path& p) {
        struct statfs s{};
        return ::statfs(existing_ancestor(p).c_str(), &s) == 0 ? fs_type_name(s.f_type) : std::string("unknown");
    };
    e.fixed_drive = [](const fs::path& p) {
        const auto a = existing_ancestor(p);
        return drive_kind(a.string()) != "usb" && !removable(a);
    };
    e.same_volume = [](const fs::path& a, const fs::path& b) {
        struct stat sa{}, sb{};
        return ::stat(existing_ancestor(a).c_str(), &sa) == 0 && ::stat(existing_ancestor(b).c_str(), &sb) == 0 && sa.st_dev == sb.st_dev;
    };
    return e;
}

fs::path move_journal_path(const fs::path& root) { return root / "runtime" / "config" / "storage-move.json"; }

std::optional<json> read_move_journal(const fs::path& root) {
    std::ifstream in(move_journal_path(root), std::ios::binary);
    if (!in) return std::nullopt;
    json j = json::parse(in, nullptr, false);
    if (!j.is_object() || !j.contains("state") || !j.contains("to") || !j.contains("src")) return std::nullopt;
    return j;
}

std::string move_block_reason(const fs::path& root) {
    std::error_code ec;
    if (!fs::exists(move_journal_path(root), ec) && !ec) return {};
    const auto j = read_move_journal(root);
    if (!j) return kMoveJournalDamaged;   // fail closed: the move's state is unknown
    return j->at("state") != "switched" ? kMoveUnfinished : "";
}

bool move_blocks_start(const fs::path& root) { return !move_block_reason(root).empty(); }

MoveLock::MoveLock(const fs::path& root, bool exclusive) {
    const auto path = root / "runtime" / "config" / "storage-move.lock";
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    while (fd_ >= 0 && ::flock(fd_, exclusive ? LOCK_EX : LOCK_SH) != 0) {
        if (errno == EINTR) continue;
        ::close(fd_);
        fd_ = -1;
    }
}
MoveLock::~MoveLock() { if (fd_ >= 0) ::close(fd_); }

void mark_move_proven(const fs::path& root) {
    auto j = read_move_journal(root);
    if (!j || j->at("state") != "switched" || j->value("proven", false)) return;
    // M1: only macOS running from the new place proves it: its QEMU has a file there open.
    const auto name = running_instance(root);
    if (!name) return;
    pid_t pid = 0;
    if (const auto vm = vm_paths(root, *name)) std::ifstream(vm->vm_dir() / "qemu.pid") >> pid;   // L-810: an instance in its own folder too
    const auto vms = real(from_u8(j->at("to").get<std::string>()) / "vms");
    bool from_new = false;
    std::error_code ec;
    for (fs::directory_iterator d("/proc/" + std::to_string(pid) + "/fd", ec), end; pid > 0 && !ec && d != end && !from_new; d.increment(ec)) {
        std::error_code lec;
        const auto target = fs::read_symlink(d->path(), lec);
        from_new = !lec && target.is_absolute() && same_or_under(target, vms);
    }
    if (!from_new) return;
    (*j)["proven"] = true;
    save(root, *j);
}

std::vector<fs::path> move_protected_paths(const fs::path& root) {
    const auto j = read_move_journal(root);
    if (!j) return {};
    std::vector<fs::path> out = {from_u8(j->value("from", "")), from_u8(j->at("to").get<std::string>())};
    for (const auto& p : j->value("old", json::array())) out.push_back(from_u8(p.get<std::string>()));
    out.erase(std::remove_if(out.begin(), out.end(), [](const fs::path& p) { return p.empty(); }), out.end());
    return out;
}

uint64_t storage_used_bytes(const fs::path& root) {
    uint64_t total = 0;
    for (int i = 0; i < 2; ++i) {
        json files = json::array(), dirs = json::array();
        walk(real(link_path(root, i)), {}, files, dirs);
        for (const auto& f : files) total += f.at("size").get<uint64_t>();
    }
    return total;
}

std::string check_move_destination(const fs::path& root, const fs::path& picked,
                                   const std::vector<fs::path>& share_roots, const MoveEnv& env) {
    if (!picked.is_absolute()) return "Choose a folder by its full path.";
    auto lexical = picked.lexically_normal();
    if (!lexical.has_filename() && lexical != lexical.root_path()) lexical = lexical.parent_path();   // "/a/b/"
    if (lexical == lexical.root_path()) return "Choose a folder, not the whole file system.";
    // H1: a link at the folder itself could be pointed elsewhere later; links above it are resolved.
    if (is_link(lexical) || is_link(lexical / kRuntimeDir)) return "Choose a folder that is not a symbolic link.";
    const fs::path chosen = real(lexical);
    if (chosen == chosen.root_path()) return "Choose a folder, not the whole file system.";
    for (const char* sys : {"/bin", "/boot", "/dev", "/etc", "/lib", "/lib32", "/lib64", "/proc", "/root", "/run", "/sbin", "/sys", "/tmp", "/usr", "/var/tmp"})
        if (same_or_under(chosen, sys)) return "Choose a folder in your home folder or on a data drive, not a system folder.";
    const auto target = chosen / kRuntimeDir;
    if (overlap(target, root)) return "Choose a folder outside Quince's own folder.";
    for (int i = 0; i < 3; ++i)
        if (overlap(target, real(link_path(root, i)))) return "Choose a folder outside the current storage.";
    if (overlap(target, runtime_storage_path(root))) return "Choose a folder outside the current storage.";
    for (const auto& s : share_roots)
        if (overlap(target, s)) return "Choose a folder that is not shared with macOS. Quince's storage is never shared.";
    for (const auto& p : share_protected_paths(root, {}, {}))
        if (overlap(target, p)) return "Choose another folder: Quince keeps " + u8(p) + " private.";
    // Owned by this user (or made by Quince, 0700): another user's folder is not ours to fill.
    struct stat st{};
    if (::stat(chosen.c_str(), &st) == 0) {
        if (!S_ISDIR(st.st_mode)) return "Choose a folder, not a file.";
        if (st.st_uid != ::geteuid()) return "Choose a folder you own.";
        if (::access(chosen.c_str(), W_OK) != 0) return "Quince can't write to that folder.";
    } else if (::access(existing_ancestor(chosen).c_str(), W_OK) != 0) {
        return "Quince can't create a folder there. Choose a folder you own.";
    }
    if (::lstat(target.c_str(), &st) == 0 && (!S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()))
        return "The folder already holds a Quince-Runtime that isn't a folder of yours.";
    if (!env.fixed_drive(chosen)) return "Choose a folder on an internal drive. External drives are not supported yet.";
    const auto fs_name = env.volume_fs(chosen);
    if (fs_name != "ext4" && fs_name != "xfs" && fs_name != "btrfs")
        return "Choose a folder on an ext4, XFS or Btrfs drive. This one is " + fs_name + ".";
    std::error_code ec;
    if (fs::exists(target, ec) && !fs::is_empty(target, ec)) return "The folder already holds a Quince-Runtime folder that isn't empty.";
    // Always a copy (the original stays until Cleanup), on the same drive too.
    const uint64_t used = storage_used_bytes(root);
    const uint64_t need = used + used / 10;
    if (env.free_bytes(chosen) < need) {
        char gb[32];
        snprintf(gb, sizeof(gb), "%.1f", static_cast<double>(need) / 1e9);
        return std::string("The drive needs about ") + gb + " GB of free space.";
    }
    return {};
}

json move_storage(const fs::path& root, const fs::path& picked, const std::vector<fs::path>& share_roots,
                  const MoveEnv& env, JobControl* control) {
    json j;
    {
        // C1: no VM start between this running check and the journal (starts hold the lock shared).
        const MoveLock lock(root, true);
        if (!lock.ok()) return fail("Quince couldn't lock its storage for the move.");
        if (const auto running = running_instance(root)) return fail(one_vm_message(*running));
        std::error_code jec;
        if (fs::exists(move_journal_path(root), jec))
            return fail(read_move_journal(root) ? "A storage move is already in progress. Resume it or roll it back." : kMoveJournalDamaged);
        if (const auto why = check_move_destination(root, picked, share_roots, env); !why.empty()) return fail(why);
        auto lexical = picked.lexically_normal();
        if (!lexical.has_filename()) lexical = lexical.parent_path();
        const auto chosen = real(lexical);
        const auto to = chosen / kRuntimeDir;   // the checked, final path
        j = {{"state", "copying"}, {"from", u8(runtime_storage_path(root))}, {"to", u8(to)}, {"proven", false},
                  {"src", json::array()}, {"old", json::array()}, {"files", json::array()}, {"dirs", json::array()}};
        for (int i = 0; i < 3; ++i) {
            const auto link = link_path(root, i);
            const bool linked = is_link(link);
            const auto src = linked ? real(link) : link;
            j["src"].push_back(u8(src));
            j["old"].push_back(u8(linked ? src : fs::path(link).concat(".pre-move")));
            // A plain folder is kept beside its link: an old copy left there must not be replaced.
            if (!linked && lexists(fs::path(link).concat(".pre-move")))
                return fail("Move or delete " + u8(fs::path(link).concat(".pre-move")) + " first: it is left from an earlier move.");
        }
        // Paths in files and dirs are storage-relative: "vms/a/disk.qcow2". tmp is a cache: not copied.
        json files = json::array(), dirs = json::array();
        for (int i = 0; i < 2; ++i) {
            dirs.push_back(kNames[i]);
            json f = json::array(), d = json::array();
            walk(from_u8(j["src"][i].get<std::string>()), {}, f, d);
            for (auto& x : f) { x["rel"] = u8(fs::path(kNames[i]) / from_u8(x["rel"].get<std::string>())); files.push_back(x); }
            for (auto& x : d) dirs.push_back(u8(fs::path(kNames[i]) / from_u8(x.get<std::string>())));
        }
        j["files"] = files;
        j["dirs"] = dirs;
        uint64_t bytes = 0;
        for (const auto& f : files) bytes += f.at("size").get<uint64_t>();
        j["old_copy_bytes"] = bytes;
        j["same_volume"] = env.same_volume(from_u8(j["src"][0].get<std::string>()), chosen);   // for the record: a copy either way
        if (!lexists(chosen) && !wsm::core::ensure_private_dir(chosen)) return fail("Quince couldn't create " + u8(chosen) + ".");
        if (!lexists(to) && !wsm::core::ensure_private_dir(to)) return fail("Quince couldn't create " + u8(to) + ".");
        struct stat ts{};
        if (::stat(to.c_str(), &ts) != 0) return fail("Quince couldn't create " + u8(to) + ".");
        j["to_dev"] = static_cast<uint64_t>(ts.st_dev);
        if (!save(root, j)) return fail("Quince couldn't start the move: its progress file can't be written.");
    }
    return run(root, j, Ctl{control, env});
}

json resume_move(const fs::path& root, const MoveEnv& env, JobControl* control) {
    auto j = read_move_journal(root);
    if (!j) return fail("There is no storage move to resume.");
    if (const auto running = running_instance(root)) return fail(one_vm_message(*running));
    if (j->at("state") == "switched")
        return {{"ok", true}, {"path", j->at("to")}, {"same_volume", j->value("same_volume", false)}};
    return run(root, *j, Ctl{control, env});
}

json rollback_move(const fs::path& root) {
    const auto j = read_move_journal(root);
    if (!j) return fail("There is no storage move to roll back.");
    if (j->at("state") == "switching") {
        // Fix round 2: the old storage must still be there to go back to; if not, the new copy is
        // all there is, so nothing is deleted. A plain folder is at its link, its keep, or (exchanged,
        // not kept yet) at <link>.quince-new.
        const auto real_dir = [](const fs::path& p) { struct stat st{}; return ::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); };
        const auto& src = j->at("src");
        for (int i = 0; i < 3; ++i) {
            const auto link = link_path(root, i);
            const auto s = i < static_cast<int>(src.size()) ? from_u8(src[i].get<std::string>()) : fs::path();
            const bool there = s == link ? real_dir(link) || real_dir(fs::path(link).concat(".pre-move")) || real_dir(new_link_path(link))
                                         : !s.empty() && real_dir(s);
            if (!there) return fail("The old storage folder is gone; resume the move instead.");
        }
        if (const auto why = unswitch(root, *j); !why.empty()) return fail(why);
    }
    if (j->at("state") != "copying" && j->at("state") != "copied" && j->at("state") != "switching")
        return fail("The move has already switched to the new location. Resume it to finish.");
    return rollback(root, *j);
}

json cleanup_move(const fs::path& root) {
    const auto j = read_move_journal(root);
    if (!j || j->at("state") != "switched") return fail("There is no old copy to delete.");
    if (!j->value("proven", false)) return fail("Start macOS once from the new location first.");
    const auto to = from_u8(j->at("to").get<std::string>());
    std::vector<fs::path> old;
    for (const auto& p : j->at("old")) old.push_back(from_u8(p.get<std::string>()));
    if (old.size() != 3) return fail("Quince's storage move record is damaged, so nothing was deleted.");
    // H1: compared as Linux resolves them; any overlap and nothing is deleted.
    for (const auto& o : old)
        if (o.empty() || overlap(o, to))
            return fail("The old copy and the new storage overlap, so Quince deleted nothing. Save a diagnostic report.");
    // M1: only the files and folders the move listed; anything else in the old copy stays.
    const auto in_old = [&](const std::string& rel, fs::path& path, int& i) {
        const auto r = from_u8(rel);
        for (i = 0; i < 2; ++i)
            if (*r.begin() == kNames[i]) {
                path = (old[i] / r.lexically_relative(*r.begin())).lexically_normal();
                return true;
            }
        return false;
    };
    uint64_t bytes = 0;
    for (const auto& f : j->value("files", json::array())) {
        fs::path path;
        int i = 0;
        if (!in_old(f.at("rel").get<std::string>(), path, i)) continue;
        struct stat st{};
        if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!same_or_under(real(path), real(old[i]))) continue;   // a folder on the way was swapped for a link
        if (::unlink(path.c_str()) != 0) return fail("Quince couldn't delete all of the old copy. Check its permissions and try again.");
        bytes += static_cast<uint64_t>(st.st_size);
    }
    const auto dirs = j->value("dirs", json::array());
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {   // deepest first; a folder that isn't empty stays
        fs::path path;
        int i = 0;
        if (!in_old(it->get<std::string>(), path, i) || is_link(path)) continue;
        // L-13: a symlink the move skipped goes itself (unlink), never what it leads to.
        std::error_code ec;
        for (fs::directory_iterator d(path, ec), end; !ec && d != end; d.increment(ec))
            if (d->is_symlink(ec)) ::unlink(d->path().c_str());
        ::rmdir(path.c_str());
    }
    // The old temp folder is Quince's own cache (never copied): it goes whole, links not followed (L-13).
    if (!is_link(old[2]) && !remove_tree_no_follow(old[2])) return fail("Quince couldn't delete all of the old copy's temp folder " + u8(old[2]) + ".");
    for (const auto& o : old) if (!is_link(o)) ::rmdir(o.c_str());   // only when empty
    if (const auto from = from_u8(j->value("from", "")); !from.empty() && !is_link(from)) ::rmdir(from.c_str());
    std::error_code ec;
    fs::remove(move_journal_path(root), ec);
    return {{"ok", true}, {"freed_bytes", bytes}};
}

bool remove_tree_no_follow(const fs::path& path, uint64_t* bytes) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) {   // a file, or a link itself: never its target
        if (::unlink(path.c_str()) != 0) return false;
        if (bytes && S_ISREG(st.st_mode)) *bytes += static_cast<uint64_t>(st.st_size);
        return true;
    }
    bool ok = true;
    std::error_code ec;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) entries.push_back(it->path());
    for (const auto& e : entries) ok = remove_tree_no_follow(e, bytes) && ok;
    return ::rmdir(path.c_str()) == 0 && ok;
}

} // namespace wsm::runtime
