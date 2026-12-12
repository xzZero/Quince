// Storage move (dynamic resources M1-M3, P3 D1 on Linux): checks, hashed copy, verify, atomic
// symlink switch, resume after a crash at each step, cancel, rollback, share protection and
// link-safe cleanup. Runs on a sandbox under $TMPDIR with small fake disks; never on Quince's
// real storage.
#include "wsm/job_runner.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using nlohmann::json;
using namespace wsm::runtime;

namespace {

fs::path g_sandbox;   // $TMPDIR/quince-move-<pid>; HOME is g_sandbox/home

std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

void write_bytes(const fs::path& p, size_t n, unsigned seed) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) { seed = seed * 1103515245u + 12345u; s[i] = static_cast<char>(seed >> 16); }
    std::ofstream(p, std::ios::binary) << s;
}

bool is_link_path(const fs::path& p) {
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
}

bool points_to(const fs::path& link, const fs::path& target) {
    std::error_code ec;
    return is_link_path(link) && fs::read_symlink(link, ec) == target && !ec;
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Fixture {
    fs::path base, root, old_target, sentinel;
    // disk: the fake disk's size; 9 MiB in the copy test crosses the 8 MiB copy chunk.
    // old_dir: the storage folder setup made; beta.1/beta.2 installs have "WSMac-Runtime" (FU-1).
    explicit Fixture(const std::string& name, bool links = true, size_t disk = 64u << 10, const char* old_dir = "Quince-Runtime") {
        base = g_sandbox / ("move-" + name);
        remove_tree_no_follow(base);
        root = base / "app";
        old_target = base / "old" / old_dir;
        sentinel = base / "sentinel";
        fs::create_directories(root / "runtime/config");
        fs::create_directories(root / "runtime/reims-ctl");
        fs::create_directories(root / "cache");
        fs::create_directories(sentinel);
        std::ofstream(sentinel / "keep.txt") << "outside";
        if (links) {   // what setup's select_runtime_storage leaves (without its 59.7 GB check)
            for (const char* n : {"vms", "installers", "tmp"}) {
                fs::create_directories(old_target / n);
                make_storage_link(link(n), old_target / n);
            }
            std::ofstream(root / "runtime/config/storage-path.txt") << old_target.string() << "\n";
        }
        fs::create_directories(root / "runtime/reims-ctl/installers");
        fs::create_directories(root / "cache/tmp");
        const auto vm = root / "runtime/reims-ctl/vms/a";
        fs::create_directories(vm / "logs");
        write_bytes(vm / "disk.qcow2", disk, 7);
        fs::permissions(vm / "disk.qcow2", fs::perms::owner_read | fs::perms::owner_write);
        std::ofstream(vm / "vm.toml") << "name = \"a\"\n";
        std::ofstream(vm / "qmp.sock") << "socket";
        std::ofstream(vm / "qemu.pid") << "0";
        fs::create_directory_symlink(sentinel, vm / "link");
        write_bytes(root / "runtime/reims-ctl/installers/x.img", 16u << 10, 9);
        std::ofstream(root / "runtime/reims-ctl/installers/abc.txt") << "abc";
        std::ofstream(root / "cache/tmp/t.txt") << "temp";
    }
    ~Fixture() {
        std::error_code ec;   // a test may leave a folder read-only
        for (auto it = fs::recursive_directory_iterator(base, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (it->is_directory(ec) && !it->is_symlink(ec)) fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
        remove_tree_no_follow(base);
    }
    fs::path link(const char* n) const {
        return std::string(n) == "tmp" ? root / "cache/tmp" : root / "runtime/reims-ctl" / n;
    }
    fs::path to() const { return base / "new" / "Quince-Runtime"; }
};

MoveEnv test_env(bool same_volume = false) {
    MoveEnv e;
    e.free_bytes = [](const fs::path&) { return uint64_t(1) << 50; };
    e.volume_fs = [](const fs::path&) { return std::string("ext4"); };
    e.fixed_drive = [](const fs::path&) { return true; };
    e.same_volume = [same_volume](const fs::path&, const fs::path&) { return same_volume; };
    return e;
}

std::string state_of(const fs::path& root) {
    const auto j = read_move_journal(root);
    return j ? j->value("state", "") : "";
}

// What quinced sees at the first sign-in from the new place (M1): VM "a" runs (this process
// stands in for its QEMU) with disk open. mark_move_proven then counts it.
void prove_with(const Fixture& f, const fs::path& disk) {
    const auto pid_file = f.root / "runtime/reims-ctl/vms/a/qemu.pid";
    std::ofstream(pid_file, std::ios::trunc) << getpid();
    const int fd = ::open(disk.c_str(), O_RDONLY | O_CLOEXEC);
    mark_move_proven(f.root);
    if (fd >= 0) ::close(fd);
    fs::remove(pid_file);
}
void prove(const Fixture& f) { prove_with(f, f.to() / "vms/a/disk.qcow2"); }

// Every storage link exists and leads to the old place or the new one, never anywhere else.
fs::path new_link(const fs::path& link) { return fs::path(link).concat(".quince-new"); }

bool links_old_or_new(const Fixture& f, bool plain) {
    for (const char* n : {"vms", "installers", "tmp"}) {
        const auto l = f.link(n);
        if (points_to(l, f.to() / n)) continue;
        if (plain ? (!is_link_path(l) && fs::is_directory(l)) : points_to(l, f.old_target / n)) continue;
        std::cerr << "link " << l << " is neither old nor new\n";
        return false;
    }
    return true;
}

int checks() {
    {   // M1 refuses_bad_destination, refuses_share_overlap, refuses_low_space
        Fixture f("check");
        const auto env = test_env();
        const std::vector<fs::path> shares = {f.base / "share", f.base / "p3" / "Quince-Runtime" / "inner"};
        CHECK(check_move_destination(f.root, f.base / "new", shares, env).empty());
        CHECK(check_move_destination(f.root, f.base / "new/", shares, env).empty());
        CHECK(!check_move_destination(f.root, "/", shares, env).empty());
        CHECK(!check_move_destination(f.root, "relative/dir", shares, env).empty());
        CHECK(!check_move_destination(f.root, f.root / "sub", shares, env).empty());           // inside Quince's root
        CHECK(!check_move_destination(f.root, f.old_target / "sub", shares, env).empty());     // inside the storage
        CHECK(!check_move_destination(f.root, f.base / "old", shares, env).empty());           // the storage itself
        CHECK(!check_move_destination(f.root, f.base / "share" / "x", shares, env).empty());   // under a share
        CHECK(!check_move_destination(f.root, f.base / "p3", shares, env).empty());            // above a share
        fs::create_directories(f.base / "full" / "Quince-Runtime");
        std::ofstream(f.base / "full" / "Quince-Runtime" / "x") << "x";
        CHECK(!check_move_destination(f.root, f.base / "full", shares, env).empty());          // not empty
        // Linux: system folders, protected folders, folders of another user, symlinks.
        CHECK(!check_move_destination(f.root, "/usr/local/quince", shares, env).empty());
        CHECK(!check_move_destination(f.root, "/etc/quince", shares, env).empty());
        CHECK(!check_move_destination(f.root, "/tmp", shares, env).empty());   // I2: cleared at boot, shared by all users
        CHECK(!check_move_destination(f.root, "/tmp/quince-x", shares, env).empty());
        CHECK(!check_move_destination(f.root, "/var/tmp/quince-x", shares, env).empty());
        CHECK(!check_move_destination(f.root, g_sandbox / "home" / ".ssh" / "x", shares, env).empty());
        CHECK(!check_move_destination(f.root, g_sandbox / "home" / ".config" / "autostart", shares, env).empty());
        if (geteuid() != 0) {
            CHECK(check_move_destination(f.root, "/var", shares, env).find("own") != std::string::npos);
            CHECK(!check_move_destination(f.root, "/var/quince-not-writable", shares, env).empty());
        }
        fs::create_directories(f.base / "elsewhere");
        fs::create_directory_symlink(f.base / "elsewhere", f.base / "j-else");
        CHECK(check_move_destination(f.root, f.base / "j-else", shares, env).find("symbolic link") != std::string::npos);
        fs::create_directories(f.base / "runtime-link");
        fs::create_directory_symlink(f.base / "elsewhere", f.base / "runtime-link" / "Quince-Runtime");
        CHECK(check_move_destination(f.root, f.base / "runtime-link", shares, env).find("symbolic link") != std::string::npos);
        // The drive: its filesystem (named in the refusal), internal, free space for used + 10 %.
        for (const char* bad : {"vfat", "exfat", "ntfs3", "fuseblk", "nfs", "cifs", "tmpfs", "overlay", "squashfs"}) {
            auto other = env;
            other.volume_fs = [bad](const fs::path&) { return std::string(bad); };
            CHECK(check_move_destination(f.root, f.base / "new", shares, other).find(bad) != std::string::npos);
        }
        for (const char* good : {"ext4", "xfs", "btrfs"}) {
            auto other = env;
            other.volume_fs = [good](const fs::path&) { return std::string(good); };
            CHECK(check_move_destination(f.root, f.base / "new", shares, other).empty());
        }
        auto usb = env; usb.fixed_drive = [](const fs::path&) { return false; };
        CHECK(check_move_destination(f.root, f.base / "new", shares, usb).find("internal") != std::string::npos);
        const uint64_t used = storage_used_bytes(f.root);
        CHECK(used == (64u << 10) + (16u << 10) + 3 + fs::file_size(f.root / "runtime/reims-ctl/vms/a/vm.toml"));
        auto low = env; low.free_bytes = [used](const fs::path&) { return used + used / 10 - 1; };
        CHECK(check_move_destination(f.root, f.base / "new", shares, low).find("free space") != std::string::npos);
        auto enough = env; enough.free_bytes = [used](const fs::path&) { return used + used / 10; };
        CHECK(check_move_destination(f.root, f.base / "new", shares, enough).empty());
        // A move is always a copy (the original is never renamed), so the same drive needs the space too.
        auto same = low; same.same_volume = [](const fs::path&, const fs::path&) { return true; };
        CHECK(!check_move_destination(f.root, f.base / "new", shares, same).empty());
    }
    {   // M1 refuses_running_vm
        Fixture f("running");
        std::ofstream(f.root / "runtime/reims-ctl/vms/a/qemu.pid") << getpid();
        const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("Stop a first") == 0);
        CHECK(!read_move_journal(f.root) && !fs::exists(f.base / "new"));
    }
    {   // real_move_env on the sandbox's own drive
        const auto env = real_move_env();
        CHECK(env.free_bytes(g_sandbox) > 0);
        CHECK(!env.volume_fs(g_sandbox).empty());
        CHECK(env.same_volume(g_sandbox, g_sandbox / "not-made-yet"));
        CHECK(env.volume_fs("/proc") != "ext4" && !env.volume_fs("/proc").empty());
    }
    return 0;
}

int full_copy_and_cleanup() {
    Fixture f("copy", true, 9u << 20);
    const auto to = f.to();
    const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
    const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
    CHECK(r.at("ok") == true && r.at("same_volume") == false);
    CHECK(fs::path(r.at("path").get<std::string>()) == to);
    // copy_hashes_and_skips: bytes and modes copied; links, sockets and pid files are not.
    CHECK(read_all(to / "vms/a/disk.qcow2") == disk);
    CHECK((fs::status(to / "vms/a/disk.qcow2").permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
    CHECK((fs::status(to).permissions() & fs::perms::all) == fs::perms::owner_all);   // a new folder is 0700
    CHECK((fs::status(f.base / "new").permissions() & fs::perms::all) == fs::perms::owner_all);
    CHECK(fs::exists(to / "vms/a/vm.toml") && fs::exists(to / "installers/x.img") && fs::is_directory(to / "vms/a/logs"));
    CHECK(!fs::exists(to / "vms/a/qmp.sock") && !fs::exists(to / "vms/a/qemu.pid") && !fs::exists(fs::symlink_status(to / "vms/a/link")));
    CHECK(fs::is_directory(to / "tmp") && fs::is_empty(to / "tmp"));
    // switch_retargets_three_links: each is a symlink to the new place.
    for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), to / n));
    CHECK(!fs::exists(fs::symlink_status(fs::path(f.link("vms")).concat(".quince-new"))));
    CHECK(runtime_storage_path(f.root) == to);
    CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);   // through the link
    // The old copy is kept (D2) and stays protected with the new one.
    CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk);
    const auto j = *read_move_journal(f.root);
    CHECK(j.at("state") == "switched" && j.at("proven") == false);
    bool abc = false;   // SHA-256 of "abc" (FIPS 180-2 B.1)
    for (const auto& file : j.at("files"))
        abc = abc || (file.at("rel") == "installers/abc.txt" &&
                      file.at("sha256") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(abc);
    const auto prot = move_protected_paths(f.root);
    CHECK(std::find(prot.begin(), prot.end(), f.old_target) != prot.end() && std::find(prot.begin(), prot.end(), to) != prot.end());
    const auto shared = share_protected_paths(f.root, f.base / "bin", f.base / "ui");
    CHECK(std::find(shared.begin(), shared.end(), f.old_target) != shared.end());   // never served to macOS
    CHECK(std::find(shared.begin(), shared.end(), to) != shared.end());             // the new place too
    CHECK(!move_blocks_start(f.root));   // macOS may start from the new place
    // cleanup_only_after_proven
    CHECK(cleanup_move(f.root).at("ok") == false && fs::exists(f.old_target / "vms/a/disk.qcow2"));
    // M1: a running VM proves it only with a disk of the new place open.
    mark_move_proven(f.root);
    CHECK(read_move_journal(f.root)->at("proven") == false);   // nothing runs
    prove_with(f, f.old_target / "vms/a/disk.qcow2");
    CHECK(read_move_journal(f.root)->at("proven") == false);   // running from the old copy
    prove(f);
    CHECK(read_move_journal(f.root)->at("proven") == true);
    // cleanup_never_follows_links, cleanup_deletes_only_journal_files (M1): what the move copied
    // goes; a file it never listed (a user's note, QEMU's pid and socket) stays.
    std::ofstream(f.old_target / "vms/a/user-note.txt") << "mine";
    const auto c = cleanup_move(f.root);
    CHECK(c.at("ok") == true && c.at("freed_bytes").get<uint64_t>() >= (9u << 20) + (16u << 10));
    CHECK(!fs::exists(f.old_target / "vms/a/disk.qcow2") && !fs::exists(f.old_target / "installers"));
    CHECK(fs::exists(f.old_target / "vms/a/user-note.txt") && fs::exists(f.old_target / "vms/a/qemu.pid"));
    CHECK(fs::exists(f.sentinel / "keep.txt"));
    CHECK(!read_move_journal(f.root) && move_protected_paths(f.root).empty());
    CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
    // A second move needs no journal; a resume or rollback without one is refused.
    CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == false);
    CHECK(rollback_move(f.root).at("ok") == false);
    return 0;
}

// L-13: the old tree goes, and a symlink inside it is removed itself, never what it leads to.
int cleanup_leaves_link_targets() {
    const fs::path home = g_sandbox / "home";
    fs::create_directories(home / "Documents");
    std::ofstream(home / "Documents" / "thesis.txt") << "the user's own";
    {
        Fixture f("l13");
        fs::remove(f.root / "runtime/reims-ctl/vms/a/qemu.pid");
        fs::remove(f.root / "runtime/reims-ctl/vms/a/qmp.sock");
        fs::create_directory_symlink(home, f.root / "runtime/reims-ctl/vms/a/home");
        CHECK(move_storage(f.root, f.base / "new", {}, test_env(), nullptr).at("ok") == true);
        CHECK(cleanup_move(f.root).at("ok") == false);   // not proven yet
        prove(f);
        CHECK(cleanup_move(f.root).at("ok") == true);
        CHECK(!fs::exists(fs::symlink_status(f.old_target)) && !fs::exists(fs::symlink_status(f.base / "old" / "Quince-Runtime")));
        CHECK(read_all(home / "Documents" / "thesis.txt") == "the user's own");
        CHECK(fs::exists(f.sentinel / "keep.txt"));
        CHECK(fs::exists(f.to() / "vms/a/disk.qcow2"));
    }
    {   // remove_tree_no_follow itself
        const auto t = g_sandbox / "tree";
        fs::create_directories(t / "a" / "b");
        std::ofstream(t / "a" / "b" / "f") << "x";
        fs::create_directory_symlink(home, t / "a" / "home");
        fs::create_symlink(home / "Documents" / "thesis.txt", t / "a" / "b" / "file-link");
        uint64_t bytes = 0;
        CHECK(remove_tree_no_follow(t, &bytes) && bytes == 1);
        CHECK(!fs::exists(fs::symlink_status(t)));
        CHECK(read_all(home / "Documents" / "thesis.txt") == "the user's own");
        CHECK(remove_tree_no_follow(t));   // nothing there: done
    }
    return 0;
}

// Stops the job once `at` has been reached `nth` times, as if quinced had died there.
MoveEnv crash_at(const std::string& at, int nth = 1) {
    auto env = test_env();
    auto seen = std::make_shared<int>(0);
    env.keep_going = [at, nth, seen](const std::string& step) { return !(step == at && ++*seen == nth); };
    return env;
}

int resume_from_each_state() {
    for (const auto& [step, nth] : std::vector<std::pair<std::string, int>>{{"file", 1}, {"copied", 1}, {"switching", 1}, {"link", 1}, {"link", 2}, {"link-dir", 1}, {"link-dir", 3}}) {
        Fixture f("resume-" + step + std::to_string(nth));
        const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
        const auto r = move_storage(f.root, f.base / "new", {}, crash_at(step, nth), nullptr);
        CHECK(r.at("ok") == false);
        CHECK(!state_of(f.root).empty() && state_of(f.root) != "switched");
        CHECK(move_blocks_start(f.root) && move_block_reason(f.root) == kMoveUnfinished);
        CHECK(!move_protected_paths(f.root).empty());
        CHECK(links_old_or_new(f, false));
        CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk);   // the original is never touched
        if (step == "file") std::ofstream(f.to() / "vms/a/disk.qcow2.part") << "half";
        const auto again = resume_move(f.root, test_env(), nullptr);
        if (again.at("ok") != true) std::cerr << step << nth << ": " << again.dump() << "\n";
        CHECK(again.at("ok") == true);
        CHECK(state_of(f.root) == "switched");
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
        CHECK(!fs::exists(f.to() / "vms/a/disk.qcow2.part"));
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.to() / n));
    }
    {   // D1: stopped at "link" after the first of three links; every link is old or new after
        // each rename, in the crashed run and in the resume.
        Fixture f("link-steps");
        bool all_ok = true;
        int links = 0;
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "link" || step == "link-dir") all_ok = links_old_or_new(f, false) && all_ok;
            return !(step == "link" && ++links == 1);
        };
        CHECK(move_storage(f.root, f.base / "new", {}, env, nullptr).at("ok") == false);
        CHECK(state_of(f.root) == "switching" && points_to(f.link("vms"), f.to() / "vms"));
        CHECK(points_to(f.link("installers"), f.old_target / "installers") && points_to(f.link("tmp"), f.old_target / "tmp"));
        auto check_env = test_env();
        check_env.keep_going = [&](const std::string& step) {
            if (step == "link" || step == "link-dir") all_ok = links_old_or_new(f, false) && all_ok;
            return true;
        };
        CHECK(resume_move(f.root, check_env, nullptr).at("ok") == true);
        CHECK(all_ok);
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.to() / n));
    }
    {   // verify_catches_mismatch: a changed byte in the copy fails the check; the source and links stay
        Fixture f("verify");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("copied"), nullptr).at("ok") == false);
        const auto copy = f.to() / "installers/x.img";
        { std::fstream x(copy, std::ios::in | std::ios::out | std::ios::binary); x.seekp(100); x.put('\x5a' ^ read_all(copy)[100]); }
        const auto bad = resume_move(f.root, test_env(), nullptr);
        CHECK(bad.at("ok") == false && bad.at("error").get<std::string>().find("didn't match") != std::string::npos);
        CHECK(points_to(f.link("vms"), f.old_target / "vms") && state_of(f.root) == "copying");
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);   // copied again
        CHECK(read_all(copy) == read_all(f.old_target / "installers/x.img"));
    }
    return 0;
}

int rollback_and_cancel() {
    {   // rollback_removes_only_journal_files
        Fixture f("rollback");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("file", 2), nullptr).at("ok") == false);
        std::ofstream(f.to() / "mine.txt") << "user";
        CHECK(rollback_move(f.root).at("ok") == true);
        CHECK(fs::exists(f.to() / "mine.txt"));
        CHECK(!fs::exists(f.to() / "vms"));
        CHECK(!read_move_journal(f.root) && points_to(f.link("vms"), f.old_target / "vms"));
        CHECK(fs::exists(f.old_target / "vms/a/disk.qcow2"));
    }
    {   // D1: a rollback from "copied" deletes the new copy and leaves the old bytes identical
        Fixture f("rollback-copied");
        const auto disk = read_all(f.old_target / "vms/a/disk.qcow2");
        const auto img = read_all(f.old_target / "installers/x.img");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("copied"), nullptr).at("ok") == false);
        CHECK(state_of(f.root) == "copied" && fs::exists(f.to() / "vms/a/disk.qcow2"));
        CHECK(rollback_move(f.root).at("ok") == true);
        CHECK(!fs::exists(f.to()) && !read_move_journal(f.root));
        CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk && read_all(f.old_target / "installers/x.img") == img);
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.old_target / n));
    }
    for (bool links : {true, false}) {   // I3: a switch that fails half way is rolled back, link by link
        Fixture f(std::string("rollback-switching-") + (links ? "links" : "plain"), links);
        const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("link"), nullptr).at("ok") == false);
        CHECK(state_of(f.root) == "switching" && points_to(f.link("vms"), f.to() / "vms"));
        if (!links) {   // the next link's keep is in the way: resume can't finish
            fs::create_directories(fs::path(f.link("installers")).concat(".pre-move"));
            CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == false);
            fs::remove(fs::path(f.link("installers")).concat(".pre-move"));
        }
        CHECK(move_blocks_start(f.root));
        const auto r = rollback_move(f.root);
        if (r.at("ok") != true) std::cerr << r.dump() << "\n";
        CHECK(r.at("ok") == true && !read_move_journal(f.root) && !fs::exists(f.to()));
        for (const char* n : {"vms", "installers", "tmp"}) {
            if (links) CHECK(points_to(f.link(n), f.old_target / n));
            else CHECK(!is_link_path(f.link(n)) && fs::is_directory(f.link(n)) && !fs::exists(fs::symlink_status(fs::path(f.link(n)).concat(".pre-move"))));
        }
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
        CHECK(links ? runtime_storage_path(f.root) == f.old_target : !fs::exists(f.root / "runtime/config/storage-path.txt"));
        CHECK(!move_blocks_start(f.root));
    }
    {   // fix round 2: the old storage gone while switching: rollback refuses and deletes nothing
        Fixture f("rollback-old-gone");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("link"), nullptr).at("ok") == false);
        CHECK(state_of(f.root) == "switching");
        CHECK(remove_tree_no_follow(f.old_target / "vms"));   // src[0]
        const auto r = rollback_move(f.root);
        CHECK(r.at("ok") == false && r.at("error") == "The old storage folder is gone; resume the move instead.");
        CHECK(state_of(f.root) == "switching" && fs::exists(f.to() / "vms/a/disk.qcow2") && fs::exists(f.to() / "installers/x.img"));
        CHECK(points_to(f.link("vms"), f.to() / "vms"));
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
        CHECK(fs::exists(f.root / "runtime/reims-ctl/vms/a/disk.qcow2"));
    }
    {   // I3: rolled back after the links were switched and the new place recorded, before "switched"
        Fixture f("rollback-recorded");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("link", 3), nullptr).at("ok") == false);
        std::ofstream(f.root / "runtime/config/storage-path.txt", std::ios::trunc) << f.to().string() << "\n";
        CHECK(rollback_move(f.root).at("ok") == true && runtime_storage_path(f.root) == f.old_target);
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.old_target / n));
    }
    {   // L-321 T2: a copy rollback that can't delete a copied file says so and keeps the journal
        Fixture f("rollback-locked");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("copied"), nullptr).at("ok") == false);
        fs::permissions(f.to() / "vms/a", fs::perms::owner_read | fs::perms::owner_exec);
        const auto r = rollback_move(f.root);
        fs::permissions(f.to() / "vms/a", fs::perms::owner_all);
        if (geteuid() != 0) {
            CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("partial copy") != std::string::npos);
            CHECK(state_of(f.root) == "copied");   // still listed, so a second roll back can finish
            CHECK(rollback_move(f.root).at("ok") == true);
        }
        CHECK(!fs::exists(f.to()) && !read_move_journal(f.root));
        CHECK(points_to(f.link("vms"), f.old_target / "vms"));
    }
    {   // cancel_during_copy_rolls_back
        Fixture f("cancel");
        JobRunner jobs;
        std::atomic<uint64_t> id{0};
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "file") { while (!id) sleep_ms(1); jobs.cancel(id); }
            return true;
        };
        id = jobs.start_controlled("storage-move", [&](JobControl& c) {
            return move_storage(f.root, f.base / "new", {}, env, &c);
        }, true);
        json st;
        for (int i = 0; i < 500; ++i) { st = *jobs.status(id); if (st.at("state") != "running") break; sleep_ms(20); }
        CHECK(st.at("state") == "done" && st.at("result").at("ok") == false && st.at("result").at("error") == "Cancelled.");
        CHECK(!read_move_journal(f.root) && !fs::exists(f.to() / "vms"));
        CHECK(points_to(f.link("vms"), f.old_target / "vms"));
    }
    if (geteuid() != 0) {   // L1: a cancel whose rollback fails says so, and keeps the journal
        Fixture f("cancel-stuck");
        JobRunner jobs;
        std::atomic<uint64_t> id{0};
        bool once = false;
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "file" && !once) {
                once = true;
                while (!id) sleep_ms(1);
                for (const char* d : {"vms/a", "installers"})   // the delete now fails
                    fs::permissions(f.to() / d, fs::perms::owner_read | fs::perms::owner_exec);
                jobs.cancel(id);
            }
            return true;
        };
        id = jobs.start_controlled("storage-move", [&](JobControl& c) {
            return move_storage(f.root, f.base / "new", {}, env, &c);
        }, true);
        json st;
        for (int i = 0; i < 500; ++i) { st = *jobs.status(id); if (st.at("state") != "running") break; sleep_ms(20); }
        CHECK(st.at("state") == "done" && st.at("result").at("ok") == false);
        CHECK(st.at("result").at("error").get<std::string>().find("partial copy") != std::string::npos);
        CHECK(read_move_journal(f.root).has_value());
        CHECK(points_to(f.link("vms"), f.old_target / "vms"));
    }
    {   // cancel_refused_after_switching
        Fixture f("nocancel");
        JobRunner jobs;
        std::atomic<uint64_t> id{0};
        std::atomic<int> refused{0};
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "switching") { while (!id) sleep_ms(1); if (jobs.cancel(id) == JobRunner::Cancel::NotCancellable) refused = 1; }
            return true;
        };
        id = jobs.start_controlled("storage-move", [&](JobControl& c) {
            return move_storage(f.root, f.base / "new", {}, env, &c);
        }, true);
        json st;
        for (int i = 0; i < 500; ++i) { st = *jobs.status(id); if (st.at("state") != "running") break; sleep_ms(20); }
        CHECK(refused == 1 && st.at("result").at("ok") == true && state_of(f.root) == "switched");
    }
    return 0;
}

// M2: plain folders before the move (no storage chosen at setup). Each is swapped for its link in
// one rename (RENAME_EXCHANGE) and kept as <link>.pre-move; a crash at any step resumes.
int switch_crash_plain_folders() {
    for (const auto& [step, nth] : std::vector<std::pair<std::string, int>>{{"link-dir", 1}, {"link-dir", 2}, {"link-exchanged", 1}, {"link-exchanged", 3}, {"link", 1}, {"link", 3}}) {
        Fixture f("plain-" + step + std::to_string(nth), false);
        const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
        bool all_ok = true;
        auto env = crash_at(step, nth);
        auto inner = env.keep_going;
        env.keep_going = [&, inner](const std::string& s) {
            if (s == "link" || s == "link-dir") all_ok = links_old_or_new(f, true) && all_ok;
            return inner(s);
        };
        CHECK(move_storage(f.root, f.base / "new", {}, env, nullptr).at("ok") == false);
        CHECK(links_old_or_new(f, true));
        if (step == "link-exchanged")   // stopped between the exchange and the keep: the old folder waits at .quince-new
            CHECK(fs::is_directory(fs::symlink_status(new_link(f.link(nth == 1 ? "vms" : "tmp")))));
        const auto again = resume_move(f.root, test_env(), nullptr);
        if (again.at("ok") != true) std::cerr << again.dump() << "\n";
        CHECK(again.at("ok") == true && state_of(f.root) == "switched");
        CHECK(all_ok);
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.to() / n));
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
        CHECK(read_all(fs::path(f.link("vms")).concat(".pre-move") / "a/disk.qcow2") == disk);   // the old copy, once
        CHECK(read_all(fs::path(f.link("tmp")).concat(".pre-move") / "t.txt") == "temp");
        prove(f);
        CHECK(cleanup_move(f.root).at("ok") == true);
        CHECK(!fs::exists(fs::path(f.link("vms")).concat(".pre-move") / "a/disk.qcow2"));
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
    }
    {   // a .pre-move left by an earlier move is never replaced
        Fixture f("plain-premove", false);
        fs::create_directories(fs::path(f.link("vms")).concat(".pre-move") / "older");
        const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
        CHECK(r.at("ok") == false && fs::is_directory(fs::path(f.link("vms")).concat(".pre-move") / "older"));
        CHECK(links_old_or_new(f, true) && fs::exists(f.root / "runtime/reims-ctl/vms/a/disk.qcow2"));
    }
    return 0;
}

// H1: symlinks must not hide an overlap with the storage, the root or a share.
int real_paths() {
    {
        Fixture f("real");
        const auto env = test_env();
        fs::create_directories(f.base / "share");
        const std::vector<fs::path> shares = {f.base / "share"};
        auto link = [&](const char* name, const fs::path& to) { fs::create_directory_symlink(to, f.base / name); };
        link("j-old", f.old_target);
        CHECK(!check_move_destination(f.root, f.base / "j-old" / "sub", shares, env).empty());     // into the old storage
        link("j-share", f.base / "share");
        CHECK(!check_move_destination(f.root, f.base / "j-share", shares, env).empty());           // into the share
        CHECK(!check_move_destination(f.root, f.base / "j-share" / "x", shares, env).empty());
        link("j-root", f.root);
        CHECK(!check_move_destination(f.root, f.base / "j-root" / "x", shares, env).empty());      // into Quince's root
        fs::create_directories(f.base / "elsewhere");
        link("j-else", f.base / "elsewhere");
        CHECK(check_move_destination(f.root, f.base / "j-else" / "x", shares, env).empty());       // a link above is resolved
        const auto r = move_storage(f.root, f.base / "j-else" / "x", shares, env, nullptr);
        CHECK(r.at("ok") == true && fs::path(r.at("path").get<std::string>()) == f.base / "elsewhere/x/Quince-Runtime");
        CHECK(points_to(f.link("vms"), f.base / "elsewhere/x/Quince-Runtime/vms"));
    }
    {   // cleanup refuses when the old copy and the new storage overlap through a link
        Fixture f("cleanup-alias");
        const auto to = f.to();
        CHECK(move_storage(f.root, f.base / "new", {}, test_env(), nullptr).at("ok") == true);
        prove(f);
        CHECK(read_move_journal(f.root)->at("proven") == true);
        fs::create_directory_symlink(to, f.base / "alias");
        auto j = *read_move_journal(f.root);
        const auto saved = j;
        j["old"][0] = (f.base / "alias" / "vms").string();   // old "inside" the new storage
        std::ofstream(move_journal_path(f.root), std::ios::trunc) << j.dump();
        CHECK(cleanup_move(f.root).at("ok") == false && fs::exists(to / "vms/a/disk.qcow2"));
        fs::create_directory_symlink(f.base / "new", f.base / "alias2");
        j = saved;
        j["old"][1] = (f.base / "alias2").string();   // the new storage inside "old"
        std::ofstream(move_journal_path(f.root), std::ios::trunc) << j.dump();
        CHECK(cleanup_move(f.root).at("ok") == false && fs::exists(to / "installers/x.img"));
    }
    {   // M1: a journal that doesn't parse blocks starts and new moves (fail closed)
        Fixture f("broken");
        fs::create_directories(move_journal_path(f.root).parent_path());
        std::ofstream(move_journal_path(f.root)) << "{\"state\":\"copy";
        CHECK(move_blocks_start(f.root));
        CHECK(move_block_reason(f.root).find("damaged") != std::string::npos);
        CHECK(move_storage(f.root, f.base / "new", {}, test_env(), nullptr).at("ok") == false);
        CHECK(!fs::exists(f.base / "new"));
    }
    return 0;
}

// Linux: the same drive is a copy too. The original is never renamed, so the old copy stays
// until Cleanup.
int same_volume() {
    Fixture f("same");
    const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
    const auto r = move_storage(f.root, f.base / "new", {}, test_env(true), nullptr);
    CHECK(r.at("ok") == true && r.at("same_volume") == true);
    for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.to() / n));
    CHECK(read_all(f.to() / "vms/a/disk.qcow2") == disk);
    CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk && fs::exists(f.sentinel / "keep.txt"));
    CHECK(state_of(f.root) == "switched");
    return 0;
}

// C1, M2, I5: what changes under a move is caught before the switch.
int changes_under_the_move() {
    {   // a source changed after its file was copied: caught at the switch, copied again on resume
        Fixture f("changed-at-switch");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("copied"), nullptr).at("ok") == false);
        write_bytes(f.old_target / "vms/a/disk.qcow2", 70u << 10, 99);   // as a VM's writes would
        const auto changed = read_all(f.old_target / "vms/a/disk.qcow2");
        const auto r = resume_move(f.root, test_env(), nullptr);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("changed during the move") != std::string::npos);
        CHECK(state_of(f.root) == "copying" && points_to(f.link("vms"), f.old_target / "vms"));
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
        CHECK(read_all(f.to() / "vms/a/disk.qcow2") == changed);
    }
    {   // a source changed after "done" while copying: a resume copies it again, not only by size
        Fixture f("changed-done");
        auto env = test_env();
        bool once = false;
        env.keep_going = [&](const std::string& step) {
            if (step != "file" || once) return true;
            once = true;
            return false;
        };
        CHECK(move_storage(f.root, f.base / "new", {}, env, nullptr).at("ok") == false);
        const auto j = *read_move_journal(f.root);
        std::string done_rel;
        for (const auto& file : j.at("files")) if (file.at("done") == true) done_rel = file.at("rel").get<std::string>();
        CHECK(!done_rel.empty());
        const auto src = f.old_target / done_rel;
        const auto size = fs::file_size(src);
        { std::fstream x(src, std::ios::in | std::ios::out | std::ios::binary); x.seekp(0); x.put('Q'); x.put('Z'); }   // same size
        const auto mtime = fs::last_write_time(src);
        fs::last_write_time(src, mtime + std::chrono::seconds(5));
        CHECK(fs::file_size(src) == size);
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
        CHECK(read_all(f.to() / done_rel) == read_all(src));
    }
    {   // a VM running in the old storage at the switch: refused, nothing switched
        Fixture f("running-at-switch");
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "copied") std::ofstream(f.old_target / "vms/a/qemu.pid", std::ios::trunc) << getpid();
            return true;
        };
        const auto r = move_storage(f.root, f.base / "new", {}, env, nullptr);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("Stop a first") == 0);
        CHECK(state_of(f.root) == "copied");
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.old_target / n));
        std::ofstream(f.old_target / "vms/a/qemu.pid", std::ios::trunc) << "0";
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
    }
    {   // C1: a move waits for a VM start that holds the lock, so it sees that VM
        Fixture f("lock");
        std::atomic<bool> moved{false};
        std::thread t;
        {
            const MoveLock start(f.root, false);
            CHECK(start.ok());
            t = std::thread([&] { move_storage(f.root, f.base / "new", {}, test_env(), nullptr); moved = true; });
            sleep_ms(200);
            CHECK(!moved && !read_move_journal(f.root));   // waiting on the lock
            std::ofstream(f.root / "runtime/reims-ctl/vms/a/qemu.pid", std::ios::trunc) << getpid();   // "spawned"
        }
        t.join();
        CHECK(!read_move_journal(f.root) && !fs::exists(f.to()));   // it saw the VM and refused
        const MoveLock a(f.root, false), b(f.root, false);   // starts share it
        CHECK(a.ok() && b.ok());
    }
    if (geteuid() != 0) {   // a write failure (the drive full) in the middle of a copy: no .part left
        Fixture f("enospc", true, 256u << 10);
        auto old_handler = ::signal(SIGXFSZ, SIG_IGN);
        struct rlimit was{}, small{};
        ::getrlimit(RLIMIT_FSIZE, &was);
        small = was;
        small.rlim_cur = 128u << 10;   // files may not grow past 128 KiB: the disk copy fails half way
        ::setrlimit(RLIMIT_FSIZE, &small);
        const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
        ::setrlimit(RLIMIT_FSIZE, &was);
        ::signal(SIGXFSZ, old_handler);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("couldn't copy") != std::string::npos);
        CHECK(!fs::exists(f.to() / "vms/a/disk.qcow2.part") && !fs::exists(f.to() / "vms/a/disk.qcow2"));
        CHECK(state_of(f.root) == "copying" && points_to(f.link("vms"), f.old_target / "vms"));
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
        CHECK(read_all(f.to() / "vms/a/disk.qcow2") == read_all(f.old_target / "vms/a/disk.qcow2"));
    }
    {   // M2: the new location gone (an unmounted drive) or on another drive: resume refuses, makes nothing
        Fixture f("to-gone");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("file", 2), nullptr).at("ok") == false);
        fs::rename(f.to(), f.base / "away");
        const auto r = resume_move(f.root, test_env(), nullptr);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("isn't there") != std::string::npos);
        CHECK(!fs::exists(f.to()) && state_of(f.root) == "copying");
        fs::rename(f.base / "away", f.to());
        auto j = *read_move_journal(f.root);
        const auto dev = j.at("to_dev");
        j["to_dev"] = dev.get<uint64_t>() + 1;
        std::ofstream(move_journal_path(f.root), std::ios::trunc) << j.dump();
        CHECK(resume_move(f.root, test_env(), nullptr).at("error").get<std::string>().find("another drive") != std::string::npos);
        j["to_dev"] = dev;
        std::ofstream(move_journal_path(f.root), std::ios::trunc) << j.dump();
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
    }
    return 0;
}


// FU-1: an install from beta.1/beta.2 keeps its "WSMac-Runtime" storage as recorded; nothing renames
// it. A move from it makes "Quince-Runtime" at the new place, and an interrupted move resumes.
int legacy_runtime_folder() {
    {
        Fixture f("legacy", true, 64u << 10, "WSMac-Runtime");
        CHECK(runtime_storage_path(f.root) == f.base / "old" / "WSMac-Runtime");   // found and used as is
        const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
        CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk);
        const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
        CHECK(r.at("ok") == true && fs::path(r.at("path").get<std::string>()) == f.base / "new" / "Quince-Runtime");
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.to() / n));
        CHECK(runtime_storage_path(f.root) == f.to() && read_all(f.to() / "vms/a/disk.qcow2") == disk);
        CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk);   // the old copy is kept (D2)
        CHECK(read_move_journal(f.root)->at("from") == f.old_target.string());
    }
    for (const auto& [step, nth] : std::vector<std::pair<std::string, int>>{{"file", 1}, {"switching", 1}, {"link", 2}}) {
        Fixture f("legacy-resume-" + step + std::to_string(nth), true, 64u << 10, "WSMac-Runtime");
        const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at(step, nth), nullptr).at("ok") == false);
        CHECK(read_move_journal(f.root)->at("from") == f.old_target.string());   // the journal names the old folder
        CHECK(resume_move(f.root, test_env(), nullptr).at("ok") == true);
        CHECK(state_of(f.root) == "switched" && runtime_storage_path(f.root) == f.to());
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.to() / n));
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk && read_all(f.old_target / "vms/a/disk.qcow2") == disk);
    }
    {   // a rollback returns to the old folder under its old name
        Fixture f("legacy-rollback", true, 64u << 10, "WSMac-Runtime");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("link", 2), nullptr).at("ok") == false);
        CHECK(rollback_move(f.root).at("ok") == true);
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.old_target / n));
        CHECK(runtime_storage_path(f.root) == f.old_target && fs::exists(f.old_target / "vms/a/disk.qcow2"));
    }
    return 0;
}
} // namespace

int main() {
    const char* tmp = std::getenv("TMPDIR");
    if (!tmp || !*tmp) { std::cerr << "wsmac_storage_move_tests: set TMPDIR to a sandbox\n"; return 2; }
    g_sandbox = fs::path(share_final_path(fs::path(tmp)).value()) / ("quince-move-" + std::to_string(getpid()));
    remove_tree_no_follow(g_sandbox);
    fs::create_directories(g_sandbox / "home");
    setenv("HOME", (g_sandbox / "home").c_str(), 1);   // share_protected_paths reads it
    setenv("XDG_CONFIG_HOME", (g_sandbox / "home" / ".config").c_str(), 1);
    setenv("XDG_DATA_HOME", (g_sandbox / "home" / ".local/share").c_str(), 1);
    int rc = checks();
    if (!rc) rc = full_copy_and_cleanup();
    if (!rc) rc = cleanup_leaves_link_targets();
    if (!rc) rc = resume_from_each_state();
    if (!rc) rc = rollback_and_cancel();
    if (!rc) rc = same_volume();
    if (!rc) rc = switch_crash_plain_folders();
    if (!rc) rc = real_paths();
    if (!rc) rc = changes_under_the_move();
    if (!rc) rc = legacy_runtime_folder();
    remove_tree_no_follow(g_sandbox);
    if (!rc) std::cout << "wsmac_storage_move_tests passed\n";
    return rc;
}
