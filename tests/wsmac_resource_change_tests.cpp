// Disk grow, memory and CPU changes (dynamic resources D1, D2, R1): the checks, the restart
// order and its rollback, the guest grow step, and RuntimeHost::grow_disk against a fake qemu-img.
#include "wsm/process_identity.hpp"
#include "wsm/product.hpp"
#include "wsm/resource_change.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/vm_toml.hpp"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

namespace {

constexpr uint64_t GiB = 1ull << 30;

int checks() {
    // refuses_shrink_and_equal, refuses_non_gib_and_over_max
    CHECK(disk_grow_error(128 * GiB, 160 * GiB, 2048 * GiB).empty());
    CHECK(disk_grow_error(128 * GiB, 128 * GiB, 2048 * GiB).find("smaller") != std::string::npos);
    CHECK(disk_grow_error(128 * GiB, 64 * GiB, 2048 * GiB).find("smaller") != std::string::npos);
    CHECK(disk_grow_error(128 * GiB, 160 * GiB + 1, 2048 * GiB).find("whole GB") != std::string::npos);
    CHECK(disk_grow_error(128 * GiB, 4096 * GiB, 2048 * GiB).find("2048 GB") != std::string::npos);
    // nearly_full_at_80_percent
    // want + 1 GiB of MemAvailable is the line (the brief's 9000 is below 8192 + 1024, so 9216 is used)
    CHECK(memory_start_error(8192, 9216).empty() && !memory_start_error(8192, 9216 - 2048).empty());
    CHECK(disk_nearly_full(80 * GiB, 100 * GiB) && !disk_nearly_full(79 * GiB, 100 * GiB) && !disk_nearly_full(1, 0));
    const std::string df = "Filesystem     1024-blocks     Used Available Capacity iused ifree %iused  Mounted on\n"
                           "/dev/disk3s5    131070000 40000000  90000000    31%  1 2 0%   /System/Volumes/Data\n";
    CHECK(parse_df_used(df) == (131070000ull - 90000000ull) * 1024);
    CHECK(!parse_df_used("") && !parse_df_used("df: /x: No such file or directory\n"));
    // commit_check_refuses
    CHECK(memory_start_error(6144, 8192).empty());
    CHECK(memory_start_error(6144, 7000).find("This computer has 6 GB") == 0);
    return 0;
}

int restart_order() {
    std::vector<std::string> log;
    bool running = true, stop_ok = true, apply_ok = true, start_new_ok = true;
    bool applied = false;
    RestartSteps s;
    s.running = [&] { return running; };
    s.stop = [&](std::string& e) { log.push_back("stop"); if (!stop_ok) e = "timeout"; else running = false; return stop_ok; };
    s.apply = [&](std::string& e) { log.push_back("apply"); applied = apply_ok; if (!apply_ok) e = "save failed"; return apply_ok; };
    s.undo = [&](std::string&) { log.push_back("undo"); applied = false; return true; };
    s.start = [&](std::string& e) {
        log.push_back("start");
        if (applied && !start_new_ok) { e = "Windows has 3 GB of memory free"; return false; }
        running = true;
        return true;
    };
    // restart_true_stops_sets_starts
    auto r = apply_change(s, true);
    CHECK(r.at("ok") == true && r.at("applies") == "now" && r.at("restart_needed") == false);
    CHECK((log == std::vector<std::string>{"stop", "apply", "start"}));
    // restart_false_keeps_today
    log.clear(); running = true;
    r = apply_change(s, false);
    CHECK(r.at("ok") == true && r.at("applies") == "next-start" && r.at("restart_needed") == true);
    CHECK((log == std::vector<std::string>{"apply"}));
    // a stopped VM: saved for its next start
    log.clear(); running = false;
    r = apply_change(s, true);
    CHECK(r.at("applies") == "next-start" && r.at("restart_needed") == false && (log == std::vector<std::string>{"apply"}));
    // restart_rolls_back_on_start_failure
    log.clear(); running = true; start_new_ok = false;
    r = apply_change(s, true);
    CHECK(r.at("ok") == false && r.at("restored") == true);
    CHECK(r.at("error").get<std::string>().find("previous settings") != std::string::npos);
    CHECK((log == std::vector<std::string>{"stop", "apply", "start", "undo", "start"}));
    // shutdown_failure_does_not_force: nothing else runs
    log.clear(); running = true; stop_ok = false;
    r = apply_change(s, true);
    CHECK(r.at("ok") == false && r.at("error").get<std::string>().find("didn't shut down") != std::string::npos);
    CHECK((log == std::vector<std::string>{"stop"}));
    return 0;
}

int guest_grow(const fs::path& base) {
    const auto vm = base / "guest-grow";
    fs::create_directories(vm);
    CHECK(run_pending_guest_grow(vm, [](std::string*) { return 0; }) == GuestGrow::None);
    std::ofstream(vm / "disk-grow-pending") << "0\n";
    int calls = 0;
    const auto failing = [&](std::string* out) { ++calls; *out = "resize failed"; return 1; };
    CHECK(run_pending_guest_grow(vm, failing) == GuestGrow::Failed && fs::exists(vm / "disk-grow-pending"));
    CHECK(run_pending_guest_grow(vm, failing) == GuestGrow::Failed);
    CHECK(run_pending_guest_grow(vm, failing) == GuestGrow::GaveUp);
    CHECK(!fs::exists(vm / "disk-grow-pending") && fs::exists(vm / "disk-grow-failed") && calls == 3);
    std::ofstream(vm / "disk-grow-pending") << "0\n";
    CHECK(run_pending_guest_grow(vm, [](std::string*) { return 0; }) == GuestGrow::Done && !fs::exists(vm / "disk-grow-pending"));
    // log_output_capped: a chatty guest adds at most 64 KiB per run to disk-grow.log
    fs::remove(vm / "disk-grow.log");
    std::ofstream(vm / "disk-grow-pending") << "0\n";
    CHECK(run_pending_guest_grow(vm, [](std::string* out) { *out = std::string(1 << 20, 'x'); return 1; }) == GuestGrow::Failed);
    CHECK(fs::file_size(vm / "disk-grow.log") <= (64u << 10) + 128);
    return 0;
}

std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

void write_qcow2(const fs::path& p, uint64_t size) {
    std::string h(32, '\0');
    h[0] = 'Q'; h[1] = 'F'; h[2] = 'I'; h[3] = '\xfb';
    h[7] = 3;
    for (int i = 0; i < 8; ++i) h[24 + i] = static_cast<char>((size >> (8 * (7 - i))) & 0xff);
    std::ofstream(p, std::ios::binary) << h;
}

int host_grow(const fs::path& base, const fs::path& fake_qemu_img) {
    const auto root = base / "root";
    const auto bin = root / "runtime/reims-ctl/qemu/current/bin";
    fs::create_directories(bin);
    fs::copy_file(fake_qemu_img, bin / "qemu-img");
    RuntimeHost runtime(root.string());
    const auto vm = runtime.current().vm_dir();
    fs::create_directories(vm);
    const auto disk = vm / "disk.qcow2";
    write_qcow2(disk, 128 * GiB);
    std::string err;
    // grow_refused_while_running: a live qemu.pid (this process) stands in for QEMU
    std::ofstream(vm / "qemu.pid") << getpid();
    CHECK(!runtime.grow_disk(160 * GiB, err) && err.find("Stop macOS first") == 0);
    fs::remove(vm / "qemu.pid");
    CHECK(!fs::exists(bin / "qemu-img.log"));
    // refuses_during_setup
    fs::create_directories(runtime.current().setup_running().parent_path());
    std::ofstream(runtime.current().setup_running()) << "1";
    CHECK(!runtime.grow_disk(160 * GiB, err) && err == "macOS is still being set up.");
    fs::remove(runtime.current().setup_running());
    // Security review L3: no start while a snapshot, restore or clone job works on the instance.
    std::ofstream(vm / "vm.toml") << "name = \"" << wsm::product::kVmName << "\"\ncpus = 2\nmemory_mib = 4096\n";
    std::ofstream(runtime.current().maintenance_running()) << "1";
    CHECK(!runtime.ensure_running(err) && err == "WSMac is changing this instance. Try again when it is done.");
    fs::remove(runtime.current().maintenance_running());
    fs::remove(vm / "vm.toml");
    // failed_check_stops_before_resize
    std::ofstream(bin / "fail-check") << "1";
    CHECK(!runtime.grow_disk(160 * GiB, err) && err.find("has errors") != std::string::npos);
    CHECK(read_all(bin / "qemu-img.log").find("resize") == std::string::npos);
    fs::remove(bin / "fail-check");
    fs::remove(bin / "qemu-img.log");
    // a shrink never reaches qemu-img
    CHECK(!runtime.grow_disk(64 * GiB, err) && !fs::exists(bin / "qemu-img.log"));
    // runs_check_resize_check, writes_grow_pending
    CHECK(runtime.grow_disk(160 * GiB, err));
    const std::string want = "check -q " + disk.string() + "\nresize -q " + disk.string() + " " + std::to_string(160 * GiB) +
                             "\ncheck -q " + disk.string() + "\n";
    std::string log = read_all(bin / "qemu-img.log");
    log.erase(std::remove(log.begin(), log.end(), '\r'), log.end());   // the fake writes text mode
    if (log != want) std::cerr << log << "--\n" << want;
    CHECK(log == want);
    CHECK(qcow2_virtual_size(disk) == 160 * GiB && fs::exists(vm / "disk-grow-pending"));
    // pending_journal_blocks_start: an unfinished storage move stops any start
    fs::create_directories(move_journal_path(root).parent_path());
    std::ofstream(move_journal_path(root)) << R"({"state":"copying","to":"X:\\n","src":[]})";
    std::ofstream(vm / "vm.toml") << "name = \"" << wsm::product::kVmName << "\"\ncpus = 2\nmemory_mib = 4096\n";
    CHECK(!runtime.ensure_running(err) && err == kMoveUnfinished);
    // M1: no grow and no resource change during an unfinished move
    fs::remove(bin / "qemu-img.log");
    CHECK(!runtime.grow_disk(200 * GiB, err) && err == kMoveUnfinished && !fs::exists(bin / "qemu-img.log"));
    CHECK(!runtime.set_resources(4, 8192, err) && err == kMoveUnfinished);
    return 0;
}

// Security review DL2: a start in progress holds RuntimeHost's lock, and marking an instance for
// a job waits for it; the job's own "not running" check then sees the started QEMU.
int mark_waits_for_start(const fs::path& base, const fs::path& fake_reims) {
    const auto root = base / "dl2";
    const auto bin = root / "cache" / "cargo" / "bin";
    fs::create_directories(bin);
    fs::copy_file(fake_reims, bin / "reims-ctl");
    RuntimeHost runtime(root.string());
    const VmPaths vm = runtime.current();
    fs::create_directories(vm.vm_dir());
    std::ofstream(vm.vm_toml()) << "name = \"" << wsm::product::kVmName << "\"\ncpus = 2\nmemory_mib = 4096\n";
    std::ofstream(bin / "start-gate") << "1";   // the fake's "start" waits while this file exists
    bool start_ok = false;
    std::thread start([&] { std::string e; start_ok = runtime.ensure_running(e); });
    for (int i = 0; i < 400 && !fs::exists(bin / "start-entered"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
    const bool entered = fs::exists(bin / "start-entered");
    std::thread mark([&] { runtime.set_maintenance(vm, true); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));   // the start still waits at the gate: the mark must not be written yet
    const bool marked_during_start = fs::exists(vm.maintenance_running());
    fs::remove(bin / "start-gate");
    start.join();
    mark.join();
    if (!entered || marked_during_start) std::cerr << "entered " << entered << ", marked during start " << marked_during_start << "\n";
    CHECK(entered && start_ok && !marked_during_start && fs::exists(vm.maintenance_running()));
    // ...and a start after the mark refuses (the check runs under the same lock).
    std::string err;
    CHECK(!runtime.ensure_running(err) && err == "WSMac is changing this instance. Try again when it is done.");
    runtime.set_maintenance(vm, false);
    CHECK(!fs::exists(vm.maintenance_running()));
    return 0;
}

// qemu_wrapper_identity (P8 A1 round 2): the AppImage starts QEMU through a sh wrapper that execs the real
// binary, so /proc/<pid>/exe names the real file; pid() and running_instance must still see that QEMU, and
// pid() must not take another program's live process for it.
int qemu_identity(const fs::path& base) {
    const auto root = base / "ident";
    const fs::path real = wsm::runtime::runtime_qemu_executable(root);
    fs::create_directories(real.parent_path());
    fs::copy_file("/usr/bin/sleep", real);   // a real binary standing in for QEMU
    const fs::path wrapper = base / "ident-wrap" / "qemu-system-x86_64";
    fs::create_directories(wrapper.parent_path());
    std::ofstream(wrapper) << "#!/bin/sh\nexec '" << real.string() << "' \"$@\"\n";
    fs::permissions(wrapper, fs::perms::owner_all);
    const auto spawn = [](const fs::path& exe) {
        const pid_t p = fork();
        if (p == 0) { execl(exe.c_str(), exe.c_str(), "30", static_cast<char*>(nullptr)); _exit(127); }
        return p;
    };
    RuntimeHost runtime(root.string());
    const auto vm = runtime.current().vm_dir();
    fs::create_directories(vm);
    const pid_t q = spawn(wrapper), other = spawn("/usr/bin/sleep");
    for (int i = 0; i < 300 && !wsm::runtime::process_runs_executable(q, real); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::ofstream(vm / "qemu.pid") << q;
    const bool ours = runtime.pid() == static_cast<uint32_t>(q);
    const bool listed = wsm::runtime::running_instance(root) == runtime.current().name;
    std::ofstream(vm / "qemu.pid", std::ios::trunc) << other;
    const bool not_other = runtime.pid() == 0;
    for (const pid_t p : {q, other}) { kill(p, SIGKILL); waitpid(p, nullptr, 0); }
    CHECK(ours);
    CHECK(listed);
    CHECK(not_other);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: wsmac_resource_change_tests <fake_qemu_img> <fake_reims_ctl>\n"; return 2; }
    const auto base = fs::temp_directory_path() / ("wsmac-resource-tests-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    int rc = checks();
    if (!rc) rc = restart_order();
    if (!rc) rc = guest_grow(base);
    if (!rc) rc = host_grow(base, argv[1]);
    if (!rc) rc = mark_waits_for_start(base, argv[2]);
    if (!rc) rc = qemu_identity(base);
    fs::remove_all(base, ec);
    if (!rc) std::cout << "wsmac_resource_change_tests passed\n";
    return rc;
}
