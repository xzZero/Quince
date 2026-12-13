// quince-bench (P5 H1): drives a running Quince through its authenticated API and the `quince` CLI
// beside it, and prints one JSON object per run. The protocol for runs is
// docs/roadmap/reports/P5-bench/README.md. Linux port of WSMac's wsmac-bench: /proc and /sys
// replace the Win32 process, thread, memory and adapter calls.
//
//   quince-bench <scenario> [options] [--label <text>] [--settle <s>] [--out <file>]
//   --settle <s>: wait at least <s> seconds, then until the guest 1-min load < 1.5, at most 600 s
//   (or <s> if larger); env.settle_wait_s is the real wait.
//   idle --seconds 120 [--window <bundle id>]   frames --seconds 10   keys --count 50
//   launch --app <registry id> --bundle <bundle id> --proc <process> --runs 5 [--cold]
//   api --count 200   trace --seconds 900 --interval 10   setup-phases <provision.log>
//   boot --runs 3   disk
#include "wsmac_bench/procfs.hpp"
#include "wsmac_bench/stats.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_token.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/paths.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/product.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/stream_dirty.hpp"
#include "wsm/window_pixels.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <tuple>
#include <thread>
#include <vector>

#ifndef QUINCE_SOURCE_DIR
#define QUINCE_SOURCE_DIR ""
#endif

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;
using namespace wsmac::bench;
using Clock = std::chrono::steady_clock;

std::string g_token;
std::string g_root;

json api(const std::string& method, const std::string& path, const json& body = nullptr, uint32_t timeout_ms = 10000) {
    const auto r = wsm::api::request(method, path, g_token, body.is_null() ? std::string() : body.dump(), timeout_ms);
    json j = json::parse(r.body, nullptr, false);
    if (r.status != 200 && r.status != 202) return json{{"http_status", r.status}};
    return j.is_discarded() ? json::object() : j;   // never null: callers use .value()
}

// Runs argv (no shell), returns its stdout and stderr; the exit code in *rc (-1: no start or timeout).
std::string run_capture(const std::vector<std::string>& argv, int* rc = nullptr, std::chrono::milliseconds timeout = std::chrono::minutes(2)) {
    int out = -1;
    wsm::runtime::SpawnOptions o;
    o.stdout_read = &out;
    const pid_t pid = wsm::runtime::spawn_owned(argv, o);
    if (rc) *rc = -1;
    if (pid < 0) return {};
    const auto deadline = Clock::now() + timeout;
    std::string text;
    char buf[4096];
    bool timed_out = false;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) { timed_out = true; break; }
        pollfd p{out, POLLIN, 0};
        const int r = poll(&p, 1, static_cast<int>(std::min<long long>(left, 1000)));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) break;
        if (r == 0) continue;
        const ssize_t n = read(out, buf, sizeof(buf));
        if (n <= 0) break;
        text.append(buf, static_cast<size_t>(n));
    }
    close(out);
    if (timed_out) { wsm::runtime::kill_owned(pid, std::chrono::milliseconds(200)); return text; }
    const auto code = wsm::runtime::wait_owned(pid, std::chrono::seconds(5));
    if (!code) wsm::runtime::kill_owned(pid, std::chrono::milliseconds(200));
    if (rc && code) *rc = *code;
    return text;
}

// A guest command through the `quince` beside this tool: "quince --cd ~ -e <words>" (no guest
// shell; a script goes as "sh", "-c", <script>). --cd ~: started outside a shared folder, quince
// would print its "not in a shared folder" notice into the captured output.
std::string guest(const std::vector<std::string>& words, int* rc = nullptr) {
    std::vector<std::string> argv = {(wsm::core::exe_dir() / wsm::product::kUserCliExe).string(), "--cd", "~", "-e"};
    argv.insert(argv.end(), words.begin(), words.end());
    return run_capture(argv, rc, std::chrono::minutes(10));
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

// NUL-separated /proc/<pid>/cmdline or environ.
std::vector<std::string> nul_list(const fs::path& p) {
    std::vector<std::string> out;
    std::istringstream in(read_file(p));
    for (std::string s; std::getline(in, s, '\0');) out.push_back(s);
    return out;
}

// The guest's 1-minute load average, -1 when unknown.
double guest_load() { return parse_guest_load(guest({"sysctl", "-n", "vm.loadavg"})); }

// Top 5 by CPU: the second sample of top -l 2 (the first has no CPU deltas).
json guest_top5() {
    const std::string s = guest({"top", "-l", "2", "-s", "5", "-n", "5", "-o", "cpu", "-stats", "pid,command,cpu"});
    const auto at = s.rfind("PID");
    json rows = json::array();
    if (at == std::string::npos) return rows;
    std::istringstream in(s.substr(at));
    std::string line;
    std::getline(in, line);   // header
    while (std::getline(in, line) && rows.size() < 5) {
        line = trim(line);
        if (line.empty()) continue;
        const auto first = line.find(' '), last = line.rfind(' ');
        if (first == std::string::npos || last == first) continue;
        rows.push_back({{"pid", line.substr(0, first)}, {"command", trim(line.substr(first + 1, last - first - 1))},
                        {"cpu", std::atof(line.substr(last + 1).c_str())}});
    }
    return rows;
}

json guest_vm_stat() {
    const std::string s = guest({"vm_stat"});
    json out = json::object();
    for (const char* key : {"Pages free", "Pages occupied by compressor"}) {
        const auto at = s.find(key);
        if (at == std::string::npos) continue;
        out[key] = std::atoll(s.c_str() + s.find(':', at) + 1);
    }
    return out;
}

// The processes this root runs, by file identity (never by name).
struct Install {
    pid_t quinced = 0, manager = 0, qemu = 0;
    fs::path disk;   // the VM's disk.qcow2
};
pid_t first_running(const fs::path& exe) {
    const auto pids = wsm::runtime::processes_running_executable(exe);
    return pids.empty() ? 0 : pids.front();
}
Install find_install() {
    Install in;
    in.quinced = first_running(wsm::core::exe_dir() / wsm::product::kDaemonExe);
    in.manager = first_running(wsm::core::exe_dir() / wsm::product::kManagerExe);
    const json st = api("GET", "/api/vm/status");
    const std::string name = st.is_object() && st.value("instance", std::string()).size() ? st.value("instance", std::string())
                                                                                           : wsm::runtime::default_instance(g_root);
    const auto vm = wsm::runtime::vm_paths(g_root, name);
    if (!vm) return in;
    in.disk = vm->vm_dir() / "disk.qcow2";
    pid_t pid = 0;
    std::ifstream(vm->vm_dir() / "qemu.pid") >> pid;
    // Review Focus 1: the pid in this root's qemu.pid counts only when it runs this root's QEMU.
    std::error_code ec;
    const auto link = fs::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
    const auto want = fs::weakly_canonical(wsm::runtime::runtime_qemu_executable(g_root), ec);
    if (pid > 0 && qemu_pid_matches(link.string(), want.string())) in.qemu = pid;
    return in;
}

fs::path proc(pid_t pid) { return "/proc/" + std::to_string(pid); }

struct ProcSample { bool ok = false; uint64_t ticks = 0, rss_kb = 0, rss_anon_kb = 0, write_bytes = 0; };
ProcSample sample_process(pid_t pid) {
    ProcSample s;
    if (pid <= 0) return s;
    if (const auto st = parse_proc_stat(read_file(proc(pid) / "stat"))) { s.ok = true; s.ticks = st->utime + st->stime; }
    std::istringstream status(read_file(proc(pid) / "status"));
    s.rss_kb = parse_kb_field(status, "VmRSS").value_or(0);
    status.clear(); status.seekg(0);
    s.rss_anon_kb = parse_kb_field(status, "RssAnon").value_or(0);
    std::istringstream io(read_file(proc(pid) / "io"));
    s.write_bytes = parse_proc_io_write_bytes(io);
    return s;
}

struct ThreadTicks { std::string comm; uint64_t ticks = 0; };
std::map<pid_t, ThreadTicks> thread_ticks(pid_t pid) {
    std::map<pid_t, ThreadTicks> out;
    if (pid <= 0) return out;
    std::error_code ec;
    for (fs::directory_iterator it(proc(pid) / "task", ec), end; !ec && it != end; it.increment(ec))
        if (const auto st = parse_proc_stat(read_file(it->path() / "stat")))
            out[static_cast<pid_t>(std::atol(it->path().filename().c_str()))] = {st->comm, st->utime + st->stime};
    return out;
}

// Percent of one core per thread over the window. Threads of the process's own comm are unnamed:
// for QEMU (no debug-threads=on) they are summed as "qemu-other" and the 4 busiest listed by tid.
// For quinced the main thread (tid == pid) is "main": it keeps the process name, never renamed.
json thread_cpu(pid_t pid, const std::map<pid_t, ThreadTicks>& a, const std::map<pid_t, ThreadTicks>& b, double seconds,
                bool qemu) {
    const long hz = sysconf(_SC_CLK_TCK);
    const std::string own = qemu && b.count(pid) ? b.at(pid).comm : std::string();
    std::map<std::string, uint64_t> by_name;
    std::vector<std::pair<uint64_t, pid_t>> unnamed;
    for (const auto& [tid, t] : b) {
        const uint64_t d = t.ticks - (a.count(tid) ? std::min(a.at(tid).ticks, t.ticks) : 0);
        if (qemu && t.comm == own) { by_name["qemu-other"] += d; unnamed.push_back({d, tid}); }
        else by_name[!qemu && tid == pid ? std::string("main") : t.comm] += d;
    }
    json out = {{"by_name", json::object()}};
    for (const auto& [n, d] : by_name) out["by_name"][n] = cpu_percent(d, seconds, hz);
    if (qemu) {
        std::sort(unnamed.rbegin(), unnamed.rend());
        json top = json::array();
        for (size_t i = 0; i < unnamed.size() && i < 4; ++i)
            top.push_back({{"tid", unnamed[i].second}, {"cpu_pct", cpu_percent(unnamed[i].first, seconds, hz)}});
        out["qemu_other_top4"] = top;
    }
    return out;
}

// The block device (whole disk, not the partition) holding file p, e.g. "sda".
std::string block_device_of(const fs::path& p) {
    struct stat st{};
    if (p.empty() || ::stat(p.c_str(), &st) != 0) return {};
    std::error_code ec;
    const fs::path sys = fs::canonical("/sys/dev/block/" + std::to_string(major(st.st_dev)) + ":" + std::to_string(minor(st.st_dev)), ec);
    if (ec) return {};
    return fs::exists(sys / "partition") ? sys.parent_path().filename().string() : sys.filename().string();
}
std::optional<DiskStat> disk_stat(const std::string& dev) {
    std::ifstream f("/proc/diskstats");
    return dev.empty() ? std::nullopt : parse_diskstats(f, dev);
}
json disk_delta(const std::optional<DiskStat>& a, const std::optional<DiskStat>& b) {
    if (!a || !b) return nullptr;
    return {{"sectors_read", b->sectors_read - a->sectors_read}, {"sectors_written", b->sectors_written - a->sectors_written},
            {"io_ms", b->io_ms - a->io_ms}};
}

// QEMU runs headless (L-501): "-display none" in its argv and no display variable in its environ.
bool qemu_headless(pid_t qemu) {
    if (qemu <= 0) return false;
    const auto argv = nul_list(proc(qemu) / "cmdline");
    bool none = false;
    for (size_t i = 0; i + 1 < argv.size(); ++i) none = none || (argv[i] == "-display" && argv[i + 1] == "none");
    for (const auto& e : nul_list(proc(qemu) / "environ"))
        if (e.rfind("WAYLAND_DISPLAY=", 0) == 0 || e.rfind("DISPLAY=", 0) == 0) return false;
    return none;
}

// qemu-img info -U --backing-chain of the VM disk: one entry per image, top first.
json image_chain(const fs::path& disk) {
    const auto tool = wsm::core::tool_path("qemu-img", g_root);
    int rc = -1;
    const std::string out = run_capture({tool.string(), "info", "-U", "--backing-chain", "--output=json", disk.string()}, &rc);
    const json j = json::parse(out, nullptr, false);
    return rc == 0 && j.is_array() ? j : json::array();
}

// Cold runs: drop this chain's pages from the host page cache (clean pages only; no root needed).
void drop_image_cache(const fs::path& disk) {
    for (const auto& img : image_chain(disk)) {
        const int fd = ::open(img.value("filename", std::string()).c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        close(fd);
    }
}

std::string first_line(const fs::path& p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    return trim(s);
}

uint64_t throttle_count() {
    uint64_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it("/sys/devices/system/cpu", ec), end; !ec && it != end; it.increment(ec))
        n += std::strtoull(first_line(it->path() / "thermal_throttle" / "core_throttle_count").c_str(), nullptr, 10);
    return n;
}

json disk_env(const Install& in) {
    const std::string dev = block_device_of(in.disk);
    const fs::path q = "/sys/block/" + dev;
    const json chain = image_chain(in.disk);
    const json top = chain.empty() ? json::object() : chain[0];
    const json data = top.contains("format-specific") ? top["format-specific"].value("data", json::object()) : json::object();
    // The drive and device options QEMU runs with (reims-ctl builds the line; drive id "disk").
    json args = json::array();
    std::string controller, joined;
    if (in.qemu > 0) {
        const auto argv = nul_list(proc(in.qemu) / "cmdline");
        for (size_t i = 0; i + 1 < argv.size(); ++i) {
            const std::string& o = argv[i];
            const std::string& v = argv[i + 1];
            const bool disk = v.find("disk") != std::string::npos || v.find("MacHDD") != std::string::npos;
            if ((o == "-drive" || o == "-blockdev" || o == "-device" || o == "-set") && disk) { args.push_back(o + " " + v); joined += "," + v; }
            if (o == "-device" && (v.find("drive=disk") != std::string::npos || v.find("drive=MacHDD") != std::string::npos))
                controller = v.substr(0, v.find(','));
        }
    }
    const auto opt = [&](const std::string& key) -> json {
        const auto at = joined.rfind(key + "=");
        if (at == std::string::npos) return nullptr;
        const auto from = at + key.size() + 1;
        return joined.substr(from, joined.find_first_of(", ", from) - from);
    };
    return {{"file", in.disk.string()}, {"device", dev}, {"model", first_line(q / "device" / "model")},
            {"rotational", first_line(q / "queue" / "rotational")}, {"scheduler", first_line(q / "queue" / "scheduler")},
            {"layout", chain.size() > 1 ? "overlay" : chain.size() == 1 ? "full" : "unknown"},
            {"cluster_size", top.value("cluster-size", 0)}, {"extended_l2", data.value("extended-l2", false)},
            {"controller", controller}, {"cache.direct", opt("cache.direct")}, {"aio", opt("aio")}, {"discard", opt("discard")},
            {"qemu_args", args}};
}

json vcpu_affinity(pid_t qemu) {
    json out = json::object();
    std::error_code ec;
    for (fs::directory_iterator it(proc(qemu) / "task", ec), end; qemu > 0 && !ec && it != end; it.increment(ec)) {
        std::istringstream st(read_file(it->path() / "status"));
        for (std::string l; std::getline(st, l);)
            if (l.rfind("Cpus_allowed_list:", 0) == 0) out[it->path().filename().string()] = trim(l.substr(l.find_first_not_of(" \t", 18)));
    }
    return out;
}

// The "env" block every result carries (P5 Global Constraints). Paths and versions only: no token.
json environment(const Install& in, const std::string& label, double settle_s) {
    char date[32];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tm);
    utsname u{};
    uname(&u);
    std::string cpu;
    {
        std::istringstream ci(read_file("/proc/cpuinfo"));
        for (std::string l; cpu.empty() && std::getline(ci, l);)
            if (l.rfind("model name", 0) == 0) cpu = trim(l.substr(l.find(':') + 2));
    }
    std::istringstream mi(read_file("/proc/meminfo"));
    json gpus = json::array();
    std::error_code ec;
    for (fs::directory_iterator it("/sys/class/drm", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        if (n.rfind("card", 0) != 0 || n.find('-') != std::string::npos) continue;   // card1, not card1-HDMI-A-1
        gpus.push_back({{"card", n}, {"vendor", first_line(it->path() / "device" / "vendor")}, {"device", first_line(it->path() / "device" / "device")}});
    }
    std::string ac;
    for (fs::directory_iterator it("/sys/class/power_supply", ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().string().rfind("AC", 0) == 0) ac = first_line(it->path() / "online");
    std::string kernel70;
    for (const auto& e : nul_list(proc(in.quinced) / "environ"))
        if (e.rfind("QUINCE_REIMS_KERNEL_70=", 0) == 0) kernel70 = e.substr(23);
    std::istringstream smaps(read_file(proc(in.qemu) / "smaps_rollup"));
    const auto anon_huge = in.qemu > 0 ? parse_kb_field(smaps, "AnonHugePages") : std::nullopt;
    const json stream = api("GET", "/api/stream/status");
    std::string git = trim(run_capture({"/usr/bin/git", "-C", QUINCE_SOURCE_DIR, "describe", "--always", "--dirty"}));
    const char* session = std::getenv("XDG_SESSION_TYPE");
    return {{"label", label.empty() ? git : label}, {"git_describe", git}, {"date", date}, {"kernel", u.release}, {"cpu", cpu},
            {"mem_total_kb", parse_kb_field(mi, "MemTotal").value_or(0)}, {"gpus", gpus},
            {"vm_gpu", api("GET", "/api/settings/gpu")}, {"vm_resources", api("GET", "/api/settings/resources")},
            {"power_profile", trim(run_capture({"/usr/bin/powerprofilesctl", "get"}))}, {"ac_online", ac},
            {"governor", first_line("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor")}, {"throttle_count", throttle_count()},
            {"session", session ? session : ""}, {"stream", stream},
            {"transport", stream.is_object() ? stream.value("transport", std::string()) : std::string()},
            {"latency_end", stream.is_object() ? stream.value("latency_end", std::string()) : std::string()},
            {"quince_reims_kernel_70", kernel70}, {"anon_huge_kb", anon_huge ? json(*anon_huge) : json(nullptr)},
            {"pids", {{"quinced", in.quinced}, {"manager", in.manager}, {"qemu", in.qemu}}},
            {"disk", disk_env(in)}, {"vcpu_affinity", vcpu_affinity(in.qemu)},
            {"settle_wait_s", settle_s}, {"guest_load_1min_start", guest_load()}};
}

// Posts /api/vm/keepalive every 30 s while alive, so the idle pause never starts mid-scenario.
class KeepAlive {
public:
    KeepAlive() : t_([this] {
        std::unique_lock<std::mutex> l(mu_);
        do { l.unlock(); api("POST", "/api/vm/keepalive"); l.lock(); } while (!cv_.wait_for(l, std::chrono::seconds(30), [this] { return stop_; }));
    }) {}
    ~KeepAlive() { { std::lock_guard<std::mutex> l(mu_); stop_ = true; } cv_.notify_all(); t_.join(); }
private:
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::thread t_;
};

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// Sum of a counter ("presented", "skipped") over the windows of bundle, or of every window when bundle is empty.
uint64_t window_count(const json& windows, const std::string& bundle, const char* field = "presented") {
    const json& list = windows.is_object() && windows.contains("windows") ? windows["windows"] : windows;
    uint64_t n = 0;
    if (list.is_array())
        for (const auto& w : list)
            if (w.is_object() && (bundle.empty() || w.value("bundle", std::string()) == bundle)) n += w.value(field, 0ull);
    return n;
}

// CPU of each process of this root over a timed window, threads of quinced and QEMU, memory,
// quinced's disk writes and the host disk's activity.
json process_window(const Install& in, double seconds, const std::function<void()>& during = {}) {
    const long hz = sysconf(_SC_CLK_TCK);
    const std::string dev = block_device_of(in.disk);
    const auto t0 = Clock::now();
    const auto d0 = sample_process(in.quinced), m0 = sample_process(in.manager), q0 = sample_process(in.qemu);
    const auto dt0 = thread_ticks(in.quinced), qt0 = thread_ticks(in.qemu);
    const auto disk0 = disk_stat(dev);
    if (during) during();
    else std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const double wall = ms_since(t0) / 1000;
    const auto d1 = sample_process(in.quinced), m1 = sample_process(in.manager), q1 = sample_process(in.qemu);
    const auto dt1 = thread_ticks(in.quinced), qt1 = thread_ticks(in.qemu);
    const auto disk1 = disk_stat(dev);
    const auto pct = [&](const ProcSample& a, const ProcSample& b) { return a.ok && b.ok ? cpu_percent(b.ticks - a.ticks, wall, hz) : -1.0; };
    return {{"seconds", wall},
            {"quinced", {{"cpu_pct", pct(d0, d1)}, {"cpu_ms", d0.ok && d1.ok ? 1000.0 * (d1.ticks - d0.ticks) / hz : -1.0},
                         {"vm_rss_kb", d1.rss_kb}, {"rss_anon_kb", d1.rss_anon_kb}, {"write_bytes", d1.write_bytes - d0.write_bytes},
                         {"threads_cpu_pct", thread_cpu(in.quinced, dt0, dt1, wall, false)["by_name"]}}},
            {"manager", in.manager ? json{{"cpu_pct", pct(m0, m1)}, {"vm_rss_kb", m1.rss_kb}, {"rss_anon_kb", m1.rss_anon_kb}} : json(nullptr)},
            {"qemu", {{"cpu_pct", pct(q0, q1)}, {"vm_rss_kb", q1.rss_kb}, {"rss_anon_kb", q1.rss_anon_kb},
                      {"threads_cpu_pct", thread_cpu(in.qemu, qt0, qt1, wall, true)}}},
            {"host_disk", disk_delta(disk0, disk1)},
            {"qemu_headless", qemu_headless(in.qemu)}};
}

std::string arg(const std::vector<std::string>& a, const std::string& name, const std::string& fallback = {}) {
    for (size_t i = 0; i + 1 < a.size(); ++i)
        if (a[i] == name) return a[i + 1];
    return fallback;
}
bool flag(const std::vector<std::string>& a, const std::string& name) { return std::find(a.begin(), a.end(), name) != a.end(); }
double num(const std::vector<std::string>& a, const std::string& name, double fallback) {
    const std::string v = arg(a, name);
    return v.empty() ? fallback : std::atof(v.c_str());
}

json summary_json(const Summary& s) {
    return {{"n", s.n}, {"min", s.min}, {"p50", s.p50}, {"p95", s.p95}, {"p99", s.p99}, {"max", s.max}, {"mean", s.mean}};
}

// The top image's allocated size (qemu-img "actual-size"), 0 when unknown.
uint64_t image_bytes(const fs::path& disk) {
    const json chain = image_chain(disk);
    return chain.empty() ? 0 : chain[0].value("actual-size", 0ull);
}

// P5 F3: the capture loop's per-window crop on this host, offline (no VM, no API), ms per crop.
// "two_pass" is the VNC crop before F3 (row memcpy, then a second pass over the window setting
// alpha); "fused" is crop_opaque_bgra (one pass); "rgb" is the screendump (R,G,B) crop; "memcpy"
// is the floor (rows copied, alpha left as is). Source: a 2880x1800 guest framebuffer. F1 and F2:
// below.
json pixel_bench(int reps) {
    const int fw = 2880, fh = 1800;
    std::vector<uint8_t> fb(static_cast<size_t>(fw) * fh * 4), rgb(static_cast<size_t>(fw) * fh * 3);
    for (size_t i = 0; i < fb.size(); ++i) fb[i] = static_cast<uint8_t>(i * 31);
    for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<uint8_t>(i * 17);
    volatile uint8_t sink = 0;   // keeps the compiler from dropping a crop
    json out;
    for (const auto& [label, w, h] : {std::tuple{"full_2880x1800", 2880, 1800}, {"window_1600x1000", 1600, 1000}, {"window_641x479", 641, 479}}) {
        const int x = fw - w, y = fh - h;
        const size_t stride = static_cast<size_t>(w) * 4;
        std::vector<uint8_t> px(stride * h);
        auto time = [&](auto&& crop) {
            std::vector<double> ms;
            for (int r = 0; r < reps; ++r) {
                const auto t = Clock::now();
                crop();
                ms.push_back(ms_since(t));
                sink = sink + px[px.size() - 1];
            }
            return summary_json(summarize(ms));
        };
        const auto memcpy_rows = [&] {
            for (int row = 0; row < h; ++row) std::memcpy(&px[row * stride], &fb[((static_cast<size_t>(y) + row) * fw + x) * 4], stride);
        };
        out[label] = {{"memcpy", time(memcpy_rows)},
                      {"two_pass", time([&] { memcpy_rows(); for (size_t i = 3; i < px.size(); i += 4) px[i] = 255; })},
                      {"fused", time([&] { wsm::runtime::crop_opaque_bgra(px.data(), fb.data(), fw, 4, x, y, w, h); })},
                      {"rgb", time([&] { wsm::runtime::crop_opaque_bgra(px.data(), rgb.data(), fw, 3, x, y, w, h); })}};
    }
    // P5 F1: one presented frame's buffers. "before": a new zero-filled buffer per crop, copied
    // again for the last-frame store (frames_by_win_), the older one freed. "after": the crop goes
    // into the frame before's buffer and swaps places with the stored one (no allocation, no copy).
    // Rounding, row diff, the clean copy and the wl_shm copy are the same in both, so left out.
    for (const auto& [label, w, h] : {std::tuple{"window_1600x1000", 1600, 1000}, {"window_641x479", 641, 479}}) {
        const size_t n = static_cast<size_t>(w) * h * 4;
        std::vector<uint8_t> last(n), stored(n), spare(n);
        auto time = [&](auto&& frame) {
            std::vector<double> ms;
            for (int r = 0; r < reps; ++r) {
                const auto t = Clock::now();
                frame();
                ms.push_back(ms_since(t));
                sink = sink + last[n - 1];
            }
            return summary_json(summarize(ms));
        };
        out["f1_" + std::string(label)] = {
            {"before", time([&] {
                 std::vector<uint8_t> px(n);
                 wsm::runtime::crop_opaque_bgra(px.data(), fb.data(), fw, 4, 0, 0, w, h);
                 stored = px;
                 last = std::move(px);
             })},
            {"after", time([&] {
                 std::vector<uint8_t> px;
                 px.swap(spare);
                 px.resize(n);
                 wsm::runtime::crop_opaque_bgra(px.data(), fb.data(), fw, 4, 0, 0, w, h);
                 last.swap(px);
                 spare = std::move(px);
             })}};
    }
    // P5 F2: one capture round with Terminal printing (a text line changes) beside a static
    // Calculator and Finder, and the menu bar clock ticking. "before": damage is one bounding box,
    // so every window is cropped and diffed; "after": the damage rects, so only Terminal is.
    {
        using wsm::runtime::PixelRect;
        const std::vector<PixelRect> wins{{200, 600, 1800, 1600}, {2000, 1200, 2641, 1679}, {1900, 150, 2860, 850}};
        const std::vector<PixelRect> damage{{260, 1500, 1700, 1540}, {2700, 0, 2860, 40}};
        PixelRect box{INT_MAX, INT_MAX, 0, 0};
        for (const PixelRect& d : damage) box = {std::min(box.x0, d.x0), std::min(box.y0, d.y0), std::max(box.x1, d.x1), std::max(box.y1, d.y1)};
        std::vector<std::vector<uint8_t>> px(wins.size()), last(wins.size());
        for (size_t i = 0; i < wins.size(); ++i) {
            const PixelRect& r = wins[i];
            px[i].resize(static_cast<size_t>(r.x1 - r.x0) * (r.y1 - r.y0) * 4);
            wsm::runtime::crop_opaque_bgra(px[i].data(), fb.data(), fw, 4, r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
            last[i] = px[i];
        }
        auto round = [&](const std::vector<PixelRect>& dmg, int& cropped) {
            cropped = 0;
            for (size_t i = 0; i < wins.size(); ++i) {
                const PixelRect& r = wins[i];
                if (!wsm::runtime::window_needs_crop(r, dmg, false, false, false)) continue;
                ++cropped;
                const int w = r.x1 - r.x0, h = r.y1 - r.y0;
                const size_t stride = static_cast<size_t>(w) * 4;
                wsm::runtime::crop_opaque_bgra(px[i].data(), fb.data(), fw, 4, r.x0, r.y0, w, h);
                int y0 = 0;
                while (y0 < h && std::memcmp(&last[i][y0 * stride], &px[i][y0 * stride], stride) == 0) ++y0;
                sink = sink + static_cast<uint8_t>(y0);
            }
        };
        int before_n = 0, after_n = 0;
        auto time = [&](const std::vector<PixelRect>& dmg, int& cropped) {
            std::vector<double> ms;
            for (int r = 0; r < reps; ++r) {
                const auto t = Clock::now();
                round(dmg, cropped);
                ms.push_back(ms_since(t));
            }
            return summary_json(summarize(ms));
        };
        out["f2_round_3_windows"] = {{"before", time({box}, before_n)}, {"after", time(damage, after_n)}};
        out["f2_round_3_windows"]["windows_cropped"] = {{"before", before_n}, {"after", after_n}};
    }
    return out;
}

json run_scenario(const std::string& name, const std::vector<std::string>& a, const Install& in) {
    if (name == "api") {
        std::vector<double> health, status;
        const int count = static_cast<int>(num(a, "--count", 200));
        for (int i = 0; i < count; ++i) {
            const auto t = Clock::now();
            api("GET", i % 2 ? "/api/vm/status" : "/api/health");
            (i % 2 ? status : health).push_back(ms_since(t));
        }
        return {{"health_ms", summary_json(summarize(health))}, {"vm_status_ms", summary_json(summarize(status))}};
    }
    if (name == "idle") {
        const std::string window = arg(a, "--window");
        if (!window.empty()) { guest({"open", "-b", window}); std::this_thread::sleep_for(std::chrono::seconds(10)); }
        json r = process_window(in, num(a, "--seconds", 120));
        r["guest_load_1min"] = guest_load();
        r["guest_top5"] = guest_top5();
        r["guest_vm_stat"] = guest_vm_stat();
        r["window"] = window;
        return r;
    }
    if (name == "frames") {
        guest({"open", "-b", "com.apple.calculator"});
        guest({"sh", "-c", "printf '#!/bin/sh\\nwhile :; do echo $RANDOM; done\\n' > /tmp/wsmac-bench.command && "
                           "chmod +x /tmp/wsmac-bench.command && open -a Terminal /tmp/wsmac-bench.command"});
        std::this_thread::sleep_for(std::chrono::seconds(5));
        const double seconds = num(a, "--seconds", 10);
        json w0, w1;
        json r = process_window(in, seconds, [&] {
            w0 = api("GET", "/api/stream/windows");
            std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
            w1 = api("GET", "/api/stream/windows");
        });
        guest({"pkill", "-f", "/tmp/wsmac-bench.command"});
        const double frames = static_cast<double>(window_count(w1, "") - std::min(window_count(w0, ""), window_count(w1, "")));
        const double secs = r["seconds"].get<double>();
        r["terminal_fps"] = (static_cast<double>(window_count(w1, "com.apple.Terminal")) - static_cast<double>(window_count(w0, "com.apple.Terminal"))) / secs;
        r["skipped"] = static_cast<double>(window_count(w1, "", "skipped")) - static_cast<double>(window_count(w0, "", "skipped"));
        r["frames_presented"] = frames;
        r["quinced_cpu_ms_per_frame"] = frames > 0 ? r["quinced"]["cpu_ms"].get<double>() / frames : -1.0;
        return r;
    }
    if (name == "keys") {
        guest({"sh", "-c", ": > /tmp/wsmac-bench.txt && open -a TextEdit /tmp/wsmac-bench.txt"});
        std::this_thread::sleep_for(std::chrono::seconds(5));
        std::vector<double> fresh;
        int stale = 0;
        const int count = static_cast<int>(num(a, "--count", 50));
        for (int i = 0; i < count; ++i) {
            const json before = api("GET", "/api/stream/latency");
            api("POST", "/api/stream/key", json{{"qcode", "a"}});
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            if (const auto v = fresh_latency(before, api("GET", "/api/stream/latency"))) fresh.push_back(*v);
            else ++stale;
        }
        return {{"input_to_frame_ms", summary_json(summarize(fresh))}, {"stale_samples", stale}};
    }
    if (name == "launch") {
        const std::string app = arg(a, "--app"), bundle = arg(a, "--bundle"), proc_name = arg(a, "--proc");
        if (app.empty() || bundle.empty() || proc_name.empty()) return {{"error", "launch needs --app, --bundle and --proc"}};
        const bool cold = flag(a, "--cold");
        std::vector<double> times;
        int timeouts = 0;
        for (int run = 0, runs = static_cast<int>(num(a, "--runs", 5)); run < runs; ++run) {
            guest({"pkill", "-x", proc_name});
            for (int i = 0; i < 300 && window_count(api("GET", "/api/stream/windows"), bundle) > 0; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::this_thread::sleep_for(std::chrono::seconds(5));
            if (cold) drop_image_cache(in.disk);
            const auto t = Clock::now();
            api("POST", "/api/apps/launch", json{{"id", app}});
            std::optional<double> got;
            while (!got && ms_since(t) < 120000) {
                got = launch_ms(api("GET", "/api/stream/windows"), bundle, ms_since(t));
                if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (got) times.push_back(*got); else ++timeouts;
        }
        return {{"launch_to_first_frame_ms", summary_json(summarize(times))}, {"samples_ms", times}, {"timeouts", timeouts}, {"cold", cold}};
    }
    if (name == "trace") {
        json rows = json::array();
        const auto t = Clock::now();
        const double seconds = num(a, "--seconds", 900), interval = num(a, "--interval", 10);
        while (ms_since(t) < seconds * 1000) {
            const auto tick = Clock::now();
            rows.push_back({{"t_s", ms_since(t) / 1000}, {"load_1min", guest_load()}, {"top5", guest_top5()}});
            const double left = interval * 1000 - ms_since(tick);
            if (left > 0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(left));
        }
        return {{"samples", rows}};
    }
    if (name == "boot") {
        const bool cold = flag(a, "--cold");
        std::vector<double> times;
        json runs_out = json::array();
        for (int run = 0, runs = static_cast<int>(num(a, "--runs", 3)); run < runs; ++run) {
            wsm::api::run_job("/api/vm/stop", json::object(), g_token, 240000);
            for (int i = 0; i < 2400 && api("GET", "/api/vm/status").value("state", std::string()) != "stopped"; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (cold) drop_image_cache(in.disk);
            const auto t = Clock::now();
            wsm::api::request("POST", "/api/vm/start", g_token, "{}", 10000);
            bool ok = false;
            while (!ok && ms_since(t) < 900000) {
                ok = api("GET", "/api/vm/status").value("guest_connected", false);
                if (!ok) std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            runs_out.push_back({{"ms", ok ? ms_since(t) : -1.0}});
            if (ok) times.push_back(ms_since(t));
        }
        return {{"start_to_guest_connected_ms", summary_json(summarize(times))}, {"runs", runs_out}, {"cold", cold}};
    }
    if (name == "disk") {
        // urandom, not zeros: detect-zeroes=on stores zeros as nothing.
        const std::string dev = block_device_of(in.disk);
        const uint64_t size0 = image_bytes(in.disk);
        const auto s0 = disk_stat(dev);
        int rc_dd = -1, rc_cp = -1;
        auto t = Clock::now();
        const std::string dd = guest({"sh", "-c", "dd if=/dev/urandom of=$HOME/qb.bin bs=1m count=1024 2>&1 && sync"}, &rc_dd);
        const double dd_s = ms_since(t) / 1000;
        t = Clock::now();
        guest({"sh", "-c", "cp -R /Applications/Safari.app $HOME/qb.app && sync"}, &rc_cp);
        const double cp_s = ms_since(t) / 1000;
        const auto s1 = disk_stat(dev);
        const uint64_t size1 = image_bytes(in.disk);
        guest({"sh", "-c", "rm -rf $HOME/qb.bin $HOME/qb.app"});
        return {{"dd_rc", rc_dd}, {"dd_mb_per_s", rc_dd == 0 && dd_s > 0 ? 1024.0 / dd_s : -1.0}, {"dd_s", dd_s}, {"dd_output", trim(dd)},
                {"cp_rc", rc_cp}, {"cp_safari_s", rc_cp == 0 ? cp_s : -1.0}, {"host_disk", disk_delta(s0, s1)},
                {"image_growth_bytes", static_cast<double>(size1) - static_cast<double>(size0)}};
    }
    return {{"error", "unknown scenario " + name}};
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> a(argv + 1, argv + argc);
    if (a.empty() || a[0] == "--help") {
        std::cout << "usage: quince-bench <idle|frames|keys|launch|api|trace|setup-phases|pixels|boot|disk> [options] [--label <text>] [--settle <s>] [--out <file>]\n"
                     "  --settle <s>: wait at least <s> s, then until the guest 1-min load < 1.5, at most 600 s\n"
                     "See docs/roadmap/reports/P5-bench/README.md.\n";
        return a.empty() ? 2 : 0;
    }
    const std::string scenario = a[0], out_file = arg(a, "--out"), label = arg(a, "--label");
    json result{{"scenario", scenario}, {"args", a}};
    if (scenario == "setup-phases") {
        // Offline: no API, no env.
        std::ifstream log(fs::path(a.size() > 1 ? a[1] : std::string()));
        if (!log) { std::cerr << "quince-bench: can't read the setup log\n"; return 2; }
        const auto phases = setup_phase_seconds(log);
        double total = 0;
        for (const auto& [k, v] : phases) total += v;
        result["metrics"] = {{"seconds", phases}, {"total_s", total}};
    } else if (scenario == "pixels") {
        result["metrics"] = pixel_bench(static_cast<int>(num(a, "--reps", 50)));   // offline: no API, no env
    } else {
        g_root = wsm::core::resolve_wsm_root();
        const auto token = g_root.empty() ? std::nullopt : wsm::core::read_api_token(g_root);
        if (!token) { std::cerr << "quince-bench: can't read Quince's API token (is quinced running?)\n"; return 1; }
        g_token = *token;
        // The token goes only to the quinced beside this tool (api::request checks the listener).
        if (api("GET", "/api/health").contains("http_status")) {
            std::cerr << "quince-bench: the quinced beside this tool does not answer\n";
            return 1;
        }
        const Install in = find_install();
        const KeepAlive keep;
        // Settle before env: env.guest_load_1min_start is the load the scenario starts from.
        const double settled = settle_wait(
            num(a, "--settle", 0), 600, 1.5, 10, [] { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); },
            [](double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }, guest_load);
        result["env"] = environment(in, label, settled);
        result["metrics"] = run_scenario(scenario, a, in);
    }
    const std::string text = result.dump(2);
    std::cout << text << "\n";
    if (!out_file.empty()) std::ofstream(fs::path(out_file), std::ios::binary) << text << "\n";
    return result["metrics"].contains("error") ? 2 : 0;
}
