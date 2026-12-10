// Storage move (dynamic resources M1-M3): checks, hashed copy, verify, junction switch, resume
// after a crash at each step, cancel, rollback, share protection and link-safe cleanup. Runs on
// a temp root only; never on WSMac's real storage.
#include "wsm/job_runner.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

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
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool points_to(const fs::path& link, const fs::path& target) {
    std::error_code ec;
    return fs::equivalent(link, target, ec);
}

struct Fixture {
    fs::path base, root, old_target, sentinel;
    bool linked = false;
    explicit Fixture(const std::string& name, bool junctions = true) {
        // The final path: CI's TEMP is an 8.3 name, and a move records final paths.
        base = fs::path(share_final_path(fs::temp_directory_path()).value()) / ("wsmac-move-" + name + "-" + std::to_string(GetCurrentProcessId()));
        remove_tree_no_follow(base);
        root = base / "app";
        old_target = base / "old" / "WSMac-Runtime";
        sentinel = base / "sentinel";
        fs::create_directories(root);
        fs::create_directories(sentinel);
        std::ofstream(sentinel / "keep.txt") << "outside";
        std::string err;
        if (junctions) select_runtime_storage(root, old_target, err);
        fs::create_directories(root / "runtime/reims-ctl/installers");
        fs::create_directories(root / "cache/tmp");
        const auto vm = root / "runtime/reims-ctl/vms/a";
        fs::create_directories(vm / "logs");
        write_bytes(vm / "disk.qcow2", 9u << 20, 7);   // crosses the 8 MiB chunk
        std::ofstream(vm / "vm.toml") << "name = \"a\"\n";
        std::ofstream(vm / "qmp.sock") << "socket";
        std::ofstream(vm / "qemu.pid") << "0";
        fs::create_directories(vm / "link");
        linked = make_junction(vm / "link", sentinel);
        write_bytes(root / "runtime/reims-ctl/installers/x.img", 1u << 20, 9);
        std::ofstream(root / "cache/tmp/t.txt") << "temp";
    }
    ~Fixture() { remove_tree_no_follow(base); }
    fs::path link(const char* n) const {
        return std::string(n) == "tmp" ? root / "cache/tmp" : root / "runtime/reims-ctl" / n;
    }
};

MoveEnv test_env(bool same_volume = false) {
    MoveEnv e;
    e.free_bytes = [](const fs::path&) { return uint64_t(1) << 50; };
    e.volume_fs = [](const fs::path&) { return std::wstring(L"NTFS"); };
    e.fixed_drive = [](const fs::path&) { return true; };
    e.same_volume = [same_volume](const fs::path&, const fs::path&) { return same_volume; };
    return e;
}

std::string state_of(const fs::path& root) {
    const auto j = read_move_journal(root);
    return j ? j->value("state", "") : "";
}

int checks() {
    {   // M1 refuses_bad_destination, refuses_share_overlap, refuses_low_space
        Fixture f("check");
        CHECK(f.linked);
        const auto env = test_env();
        const std::vector<fs::path> shares = {f.base / "share", f.base / "p3" / "WSMac-Runtime" / "inner"};
        CHECK(check_move_destination(f.root, f.base / "new", shares, env).empty());
        CHECK(!check_move_destination(f.root, "C:\\", shares, env).empty());
        CHECK(!check_move_destination(f.root, "relative\\dir", shares, env).empty());
        CHECK(!check_move_destination(f.root, "\\\\server\\share\\x", shares, env).empty());
        CHECK(!check_move_destination(f.root, f.root / "sub", shares, env).empty());           // inside WSMac
        CHECK(!check_move_destination(f.root, f.old_target / "sub", shares, env).empty());     // inside the storage
        CHECK(!check_move_destination(f.root, f.base / "old", shares, env).empty());           // the storage itself
        CHECK(!check_move_destination(f.root, f.base / "share" / "x", shares, env).empty());   // under a share
        CHECK(!check_move_destination(f.root, f.base / "p3", shares, env).empty());            // above a share
        fs::create_directories(f.base / "full" / "WSMac-Runtime");
        std::ofstream(f.base / "full" / "WSMac-Runtime" / "x") << "x";
        CHECK(!check_move_destination(f.root, f.base / "full", shares, env).empty());          // not empty
        auto fat = env; fat.volume_fs = [](const fs::path&) { return std::wstring(L"FAT32"); };
        CHECK(!check_move_destination(f.root, f.base / "new", shares, fat).empty());
        auto usb = env; usb.fixed_drive = [](const fs::path&) { return false; };
        CHECK(check_move_destination(f.root, f.base / "new", shares, usb).find("internal") != std::string::npos);
        auto low = env; low.free_bytes = [](const fs::path&) { return uint64_t(1); };
        CHECK(!check_move_destination(f.root, f.base / "new", shares, low).empty());
        auto same = low; same.same_volume = [](const fs::path&, const fs::path&) { return true; };
        CHECK(check_move_destination(f.root, f.base / "new", shares, same).empty());          // a rename needs no space
        CHECK(storage_used_bytes(f.root) == (9u << 20) + (1u << 20) + fs::file_size(f.root / "runtime/reims-ctl/vms/a/vm.toml"));
    }
    {   // M1 refuses_running_vm
        Fixture f("running");
        std::ofstream(f.root / "runtime/reims-ctl/vms/a/qemu.pid") << GetCurrentProcessId();
        const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("Stop a first") == 0);
        CHECK(!read_move_journal(f.root));
    }
    return 0;
}

int full_copy_and_cleanup() {
    Fixture f("copy");
    const auto to = f.base / "new" / "WSMac-Runtime";
    const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
    const auto r = move_storage(f.root, f.base / "new", {}, test_env(), nullptr);
    CHECK(r.at("ok") == true && r.at("same_volume") == false);
    CHECK(fs::path(r.at("path").get<std::string>()) == to);
    // copy_hashes_and_skips
    CHECK(read_all(to / "vms/a/disk.qcow2") == disk);
    CHECK(fs::exists(to / "vms/a/vm.toml") && fs::exists(to / "installers/x.img") && fs::is_directory(to / "vms/a/logs"));
    CHECK(!fs::exists(to / "vms/a/qmp.sock") && !fs::exists(to / "vms/a/qemu.pid") && !fs::exists(to / "vms/a/link"));
    CHECK(fs::is_directory(to / "tmp") && fs::is_empty(to / "tmp"));
    // switch_retargets_three_links
    for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), to / n));
    CHECK(runtime_storage_path(f.root) == to);
    CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);   // through the junction
    // The old copy is kept (D2) and stays protected with the new one.
    CHECK(read_all(f.old_target / "vms/a/disk.qcow2") == disk);
    const auto j = *read_move_journal(f.root);
    CHECK(j.at("state") == "switched" && j.at("proven") == false);
    const auto prot = move_protected_paths(f.root);
    CHECK(std::find(prot.begin(), prot.end(), f.old_target) != prot.end() && std::find(prot.begin(), prot.end(), to) != prot.end());
    const auto shared = share_protected_paths(f.root, f.base / "bin", f.base / "ui");
    CHECK(std::find(shared.begin(), shared.end(), f.old_target) != shared.end());   // never served to macOS
    CHECK(std::find(shared.begin(), shared.end(), to) != shared.end());             // the new place too
    CHECK(!move_blocks_start(f.root));   // macOS may start from the new place
    // cleanup_only_after_proven
    CHECK(cleanup_move(f.root).at("ok") == false && fs::exists(f.old_target / "vms/a/disk.qcow2"));
    mark_move_proven(f.root);
    // cleanup_never_follows_links, cleanup_deletes_only_journal_files (M1): what the move copied
    // goes; a file it never listed (a user's note, QEMU's pid and socket, a link) stays.
    std::ofstream(f.old_target / "vms/a/user-note.txt") << "mine";
    const auto c = cleanup_move(f.root);
    CHECK(c.at("ok") == true && c.at("freed_bytes").get<uint64_t>() >= (10u << 20));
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

// Stops the job once `at` has been reached `nth` times, as if wsmacd had died there.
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
        CHECK(move_blocks_start(f.root));
        CHECK(!move_protected_paths(f.root).empty());
        if (step == "link-dir") CHECK(read_move_journal(f.root)->contains("was_junction"));   // M2
        if (step == "file") std::ofstream(f.base / "new/WSMac-Runtime/vms/a/disk.qcow2.part") << "half";
        const auto again = resume_move(f.root, test_env(), nullptr);
        CHECK(again.at("ok") == true);
        CHECK(state_of(f.root) == "switched");
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
        CHECK(!fs::exists(f.base / "new/WSMac-Runtime/vms/a/disk.qcow2.part"));
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.base / "new/WSMac-Runtime" / n));
    }
    {   // verify_catches_mismatch: a changed byte in the copy fails the check; the source and links stay
        Fixture f("verify");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("copied"), nullptr).at("ok") == false);
        const auto copy = f.base / "new/WSMac-Runtime/installers/x.img";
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
        std::ofstream(f.base / "new/WSMac-Runtime/mine.txt") << "user";
        CHECK(rollback_move(f.root).at("ok") == true);
        CHECK(fs::exists(f.base / "new/WSMac-Runtime/mine.txt"));
        CHECK(!fs::exists(f.base / "new/WSMac-Runtime/vms"));
        CHECK(!read_move_journal(f.root) && points_to(f.link("vms"), f.old_target / "vms"));
        CHECK(fs::exists(f.old_target / "vms/a/disk.qcow2"));
    }
    {   // L-321 T2: a copy rollback that can't delete a copied file says so and keeps the journal
        Fixture f("rollback-locked");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("file", 2), nullptr).at("ok") == false);
        const auto copied = f.base / "new/WSMac-Runtime/vms/a/disk.qcow2";
        HANDLE h = CreateFileW(copied.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        const auto r = rollback_move(f.root);
        CloseHandle(h);
        CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("partial copy") != std::string::npos);
        CHECK(state_of(f.root) == "copying");   // still listed, so a second roll back can finish
        CHECK(rollback_move(f.root).at("ok") == true);
        CHECK(!fs::exists(f.base / "new/WSMac-Runtime") && !read_move_journal(f.root));
        CHECK(points_to(f.link("vms"), f.old_target / "vms"));
    }
    {   // cancel_during_copy_rolls_back
        Fixture f("cancel");
        JobRunner jobs;
        std::atomic<uint64_t> id{0};
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "file") { while (!id) Sleep(1); jobs.cancel(id); }
            return true;
        };
        id = jobs.start_controlled("storage-move", [&](JobControl& c) {
            return move_storage(f.root, f.base / "new", {}, env, &c);
        }, true);
        json st;
        for (int i = 0; i < 500; ++i) { st = *jobs.status(id); if (st.at("state") != "running") break; Sleep(20); }
        CHECK(st.at("state") == "done" && st.at("result").at("ok") == false && st.at("result").at("error") == "Cancelled.");
        CHECK(!read_move_journal(f.root) && !fs::exists(f.base / "new/WSMac-Runtime/vms"));
        CHECK(points_to(f.link("vms"), f.old_target / "vms"));
    }
    {   // L1: a cancel whose rollback fails says so, and keeps the journal
        Fixture f("cancel-stuck");
        JobRunner jobs;
        std::atomic<uint64_t> id{0};
        bool once = false;
        auto env = test_env(true);
        env.keep_going = [&](const std::string& step) {
            if (step == "file" && !once) {
                once = true;
                while (!id) Sleep(1);
                fs::create_directories(f.old_target / "vms");   // the put-back now finds a folder in the way
                jobs.cancel(id);
            }
            return true;
        };
        id = jobs.start_controlled("storage-move", [&](JobControl& c) {
            return move_storage(f.root, f.base / "new", {}, env, &c);
        }, true);
        json st;
        for (int i = 0; i < 500; ++i) { st = *jobs.status(id); if (st.at("state") != "running") break; Sleep(20); }
        CHECK(st.at("state") == "done" && st.at("result").at("ok") == false);
        CHECK(st.at("result").at("error").get<std::string>().find("put a folder back") != std::string::npos);
        CHECK(read_move_journal(f.root).has_value());
    }
    {   // cancel_refused_after_switching
        Fixture f("nocancel");
        JobRunner jobs;
        std::atomic<uint64_t> id{0};
        std::atomic<int> refused{0};
        auto env = test_env();
        env.keep_going = [&](const std::string& step) {
            if (step == "switching") { while (!id) Sleep(1); if (jobs.cancel(id) == JobRunner::Cancel::NotCancellable) refused = 1; }
            return true;
        };
        id = jobs.start_controlled("storage-move", [&](JobControl& c) {
            return move_storage(f.root, f.base / "new", {}, env, &c);
        }, true);
        json st;
        for (int i = 0; i < 500; ++i) { st = *jobs.status(id); if (st.at("state") != "running") break; Sleep(20); }
        CHECK(refused == 1 && st.at("result").at("ok") == true && state_of(f.root) == "switched");
    }
    return 0;
}

// M2: wsmacd died between the empty folder and the junction; plain folders before the move.
int switch_crash_plain_folders() {
    for (int nth : {1, 2}) {
        Fixture f("plain" + std::to_string(nth), false);
        const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
        CHECK(move_storage(f.root, f.base / "new", {}, crash_at("link-dir", nth), nullptr).at("ok") == false);
        const auto again = resume_move(f.root, test_env(), nullptr);
        if (again.at("ok") != true) std::cerr << again.dump() << "\n";
        CHECK(again.at("ok") == true && state_of(f.root) == "switched");
        for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), f.base / "new/WSMac-Runtime" / n));
        CHECK(read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2") == disk);
        CHECK(read_all(fs::path(f.link("vms")).concat(L".pre-move") / "a/disk.qcow2") == disk);   // the old copy, once
    }
    return 0;
}

// H1: junctions, symlinks and 8.3 names must not hide an overlap with the storage or a share.
int real_paths() {
    {
        Fixture f("real");
        const auto env = test_env();
        fs::create_directories(f.base / "share");
        const std::vector<fs::path> shares = {f.base / "share"};
        auto junction = [&](const char* name, const fs::path& to) {
            fs::create_directories(f.base / name);
            return make_junction(f.base / name, to);
        };
        CHECK(junction("j-old", f.old_target));
        CHECK(!check_move_destination(f.root, f.base / "j-old" / "sub", shares, env).empty());     // into the old storage
        CHECK(junction("j-share", f.base / "share"));
        CHECK(!check_move_destination(f.root, f.base / "j-share", shares, env).empty());           // into the share
        CHECK(junction("j-root", f.root));
        CHECK(!check_move_destination(f.root, f.base / "j-root" / "x", shares, env).empty());      // into WSMac's root
        fs::create_directories(f.base / "elsewhere");
        CHECK(junction("j-else", f.base / "elsewhere"));
        CHECK(!check_move_destination(f.root, f.base / "j-else" / "x", shares, env).empty());      // any link on the way
        wchar_t s[MAX_PATH]{};
        const DWORD n = GetShortPathNameW(f.old_target.c_str(), s, MAX_PATH);
        if (n && n < MAX_PATH && fs::path(s) != f.old_target)
            CHECK(!check_move_destination(f.root, fs::path(s) / "sub", shares, env).empty());       // an 8.3 alias
        else
            std::cout << "8.3 names are off on this volume: alias case not run\n";
    }
    {   // cleanup refuses when the old copy and the new storage overlap through a link
        Fixture f("cleanup-alias");
        const auto to = f.base / "new" / "WSMac-Runtime";
        CHECK(move_storage(f.root, f.base / "new", {}, test_env(), nullptr).at("ok") == true);
        mark_move_proven(f.root);
        fs::create_directories(f.base / "alias");
        CHECK(make_junction(f.base / "alias", to));
        auto j = *read_move_journal(f.root);
        const auto saved = j;
        const auto u = (f.base / "alias" / "vms").u8string();
        j["old"][0] = std::string(u.begin(), u.end());   // old "inside" the new storage
        std::ofstream(move_journal_path(f.root), std::ios::trunc) << j.dump();
        CHECK(cleanup_move(f.root).at("ok") == false && fs::exists(to / "vms/a/disk.qcow2"));
        fs::create_directories(f.base / "alias2");
        CHECK(make_junction(f.base / "alias2", f.base / "new"));
        j = saved;
        const auto u2 = (f.base / "alias2").u8string();
        j["old"][1] = std::string(u2.begin(), u2.end());   // the new storage inside "old"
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

int same_volume() {
    Fixture f("rename");
    const auto disk = read_all(f.root / "runtime/reims-ctl/vms/a/disk.qcow2");
    const auto r = move_storage(f.root, f.base / "new", {}, test_env(true), nullptr);
    CHECK(r.at("ok") == true && r.at("same_volume") == true);
    const auto to = f.base / "new/WSMac-Runtime";
    for (const char* n : {"vms", "installers", "tmp"}) CHECK(points_to(f.link(n), to / n));
    CHECK(read_all(to / "vms/a/disk.qcow2") == disk);
    CHECK(is_link_path(to / "vms/a/link"));   // renamed whole, its link included
    CHECK(!fs::exists(f.old_target / "vms") && fs::exists(f.sentinel / "keep.txt"));
    CHECK(!read_move_journal(f.root));   // nothing left to clean up
    return 0;
}

} // namespace

int main() {
    int rc = checks();
    if (!rc) rc = full_copy_and_cleanup();
    if (!rc) rc = resume_from_each_state();
    if (!rc) rc = rollback_and_cancel();
    if (!rc) rc = same_volume();
    if (!rc) rc = switch_crash_plain_folders();
    if (!rc) rc = real_paths();
    if (!rc) std::cout << "wsmac_storage_move_tests passed\n";
    return rc;
}
