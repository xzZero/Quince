// wsmac-bench (P5 H1): drives a running WSMac through its authenticated API and wsmac.exe, and
// prints one JSON object per run. The protocol for runs is docs/roadmap/reports/P5-bench/README.md.
//
//   wsmac-bench <scenario> [options] [--label <text>] [--out <file>]
//   idle --seconds 120 [--window <bundle id>]   frames --seconds 10   keys --count 50
//   launch --app <registry id> --bundle <bundle id> --proc <process> --runs 5
//   api --count 200   trace --seconds 900 --interval 10   setup-phases <provision.log>
#include "wsmac_bench/stats.hpp"

#include "wsm/api_client.hpp"
#include "wsm/api_token.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"

#include <windows.h>
#include <dxgi.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;
using namespace wsmac::bench;
using Clock = std::chrono::steady_clock;

std::string g_token;

std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

fs::path exe_dir() {
    std::wstring buf(32768, L'\0');
    buf.resize(GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size())));
    return fs::path(buf).parent_path();
}

json api(const std::string& method, const std::string& path, const json& body = nullptr, DWORD timeout_ms = 10000) {
    const auto r = wsm::api::request(method, path, g_token, body.is_null() ? std::string() : body.dump(), timeout_ms);
    json j = json::parse(r.body, nullptr, false);
    if (r.status != 200 && r.status != 202) return json{{"http_status", r.status}};
    return j.is_discarded() ? json(nullptr) : j;
}

// Runs a program, returns its stdout (and the exit code in *rc). Hidden, no console.
std::string run_capture(std::wstring command_line, int* rc = nullptr, DWORD timeout_ms = 120000) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return {};
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        if (rc) *rc = -1;
        return {};
    }
    CloseHandle(wr);
    std::string out;
    std::thread reader([&] {
        char b[4096]; DWORD n = 0;
        while (ReadFile(rd, b, sizeof(b), &n, nullptr) && n) out.append(b, n);
    });
    if (WaitForSingleObject(pi.hProcess, timeout_ms) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    reader.join();
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    if (rc) *rc = static_cast<int>(code);
    return out;
}

// A guest command through this install's wsmac.exe: "wsmac -e <words>" (no guest shell; a script
// goes as "sh", "-c", <script>). Words never hold a double quote or end in a backslash.
std::string guest(const std::vector<std::string>& words) {
    std::wstring line = L"\"" + (exe_dir() / wsm::product::kUserCliExe).wstring() + L"\" -e";
    for (const auto& w : words) line += L" \"" + wide(w) + L"\"";
    return run_capture(line);
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

// The guest's 1-minute load average ("{ 1.23 1.10 0.98 }"), -1 when unknown.
double guest_load() {
    const std::string s = guest({"sysctl", "-n", "vm.loadavg"});
    double a = -1;
    if (std::sscanf(s.c_str(), " { %lf", &a) != 1) return -1;
    return a;
}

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

// Processes of this install, by full image path.
std::vector<DWORD> pids_of(const fs::path& image) {
    std::vector<DWORD> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, image.filename().c_str()) != 0) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!p) continue;
        wchar_t buf[MAX_PATH * 4];
        DWORD n = MAX_PATH * 4;
        if (QueryFullProcessImageNameW(p, 0, buf, &n) && _wcsicmp(buf, image.c_str()) == 0) out.push_back(pe.th32ProcessID);
        CloseHandle(p);
    }
    CloseHandle(snap);
    return out;
}

uint64_t ft(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

struct ProcSample { bool ok = false; uint64_t cpu_100ns = 0, working_set = 0, private_bytes = 0, write_bytes = 0; };
ProcSample sample_process(DWORD pid) {
    ProcSample s;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return s;
    FILETIME c, e, k, u;
    if (GetProcessTimes(p, &c, &e, &k, &u)) { s.cpu_100ns = ft(k) + ft(u); s.ok = true; }
    PROCESS_MEMORY_COUNTERS_EX m{};
    if (GetProcessMemoryInfo(p, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof(m))) {
        s.working_set = m.WorkingSetSize;
        s.private_bytes = m.PrivateUsage;
    }
    IO_COUNTERS io{};
    if (GetProcessIoCounters(p, &io)) s.write_bytes = io.WriteTransferCount;
    CloseHandle(p);
    return s;
}

// CPU time per thread name (SetThreadDescription; "" = unnamed) in 100 ns.
std::map<std::string, uint64_t> thread_times(DWORD pid) {
    std::map<std::string, uint64_t> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    THREADENTRY32 te{sizeof(te)};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
        if (!t) continue;
        std::string name;
        PWSTR desc = nullptr;
        if (SUCCEEDED(GetThreadDescription(t, &desc)) && desc) { name = utf8(desc); LocalFree(desc); }
        FILETIME c, e, k, u;
        if (GetThreadTimes(t, &c, &e, &k, &u)) out[name.empty() ? "unnamed" : name] += ft(k) + ft(u);
        CloseHandle(t);
    }
    CloseHandle(snap);
    return out;
}

// Visible top-level windows of a process: not tool windows, not parked left of -30000.
int visible_windows(DWORD pid) {
    struct Ctx { DWORD pid; int n; } ctx{pid, 0};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD owner = 0;
        GetWindowThreadProcessId(h, &owner);
        if (owner != c->pid || !IsWindowVisible(h)) return TRUE;
        if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        RECT r{};
        GetWindowRect(h, &r);
        if (r.left > -30000) ++c->n;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.n;
}

struct Install {
    fs::path wsmacd, manager, qemu;
};
Install install_paths(const std::string& root) {
    return {exe_dir() / wsm::product::kDaemonExe, exe_dir() / wsm::product::kManagerExe,
            fs::path(root) / "runtime" / "reims-ctl" / "qemu" / "current" / "bin" / "qemu-system-x86_64.exe"};
}

std::string cpu_name() {
    wchar_t buf[256]{};
    DWORD n = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, buf, &n) != ERROR_SUCCESS) return {};
    return trim(utf8(buf));
}

json adapters() {
    json out = json::array();
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f)))) return out;
    IDXGIAdapter1* a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) out.push_back(utf8(d.Description));
        a->Release();
    }
    f->Release();
    return out;
}

// The "env" block every result carries (P5 Global Constraints).
json environment(const std::string& label, double settle_s) {
    MEMORYSTATUSEX ms{sizeof(ms)};
    GlobalMemoryStatusEx(&ms);
    char date[32];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tm);
    wchar_t sys[MAX_PATH]{};
    GetSystemDirectoryW(sys, MAX_PATH);
    return {{"label", label}, {"date", date}, {"cpu", cpu_name()}, {"ram_mib", ms.ullTotalPhys >> 20},
            {"free_ram_mib", ms.ullAvailPhys >> 20}, {"adapters", adapters()}, {"vm_gpu", api("GET", "/api/settings/gpu")},
            {"vm_resources", api("GET", "/api/settings/resources")},
            {"power_plan", trim(run_capture(L"\"" + std::wstring(sys) + L"\\powercfg.exe\" /getactivescheme"))},
            {"stream", api("GET", "/api/stream/status")}, {"settle_wait_s", settle_s}, {"guest_load_1min_start", guest_load()}};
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

uint64_t presented(const json& windows, const std::string& bundle) {
    uint64_t n = 0;
    if (windows.is_array())
        for (const auto& w : windows)
            if (w.is_object() && w.value("bundle", std::string()) == bundle) n += w.value("presented", 0ull);
    return n;
}

// CPU of each process of this install over a timed window, plus wsmacd's threads.
json process_window(const Install& in, double seconds, const std::function<void()>& during = {}) {
    const auto first = [](const std::vector<DWORD>& v) { return v.empty() ? DWORD(0) : v.front(); };
    const DWORD d = first(pids_of(in.wsmacd)), m = first(pids_of(in.manager)), q = first(pids_of(in.qemu));
    const auto t0 = Clock::now();
    const auto d0 = sample_process(d), m0 = sample_process(m), q0 = sample_process(q);
    const auto th0 = thread_times(d);
    if (during) during();
    else std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    const double wall_100ns = ms_since(t0) * 1e4;
    const auto d1 = sample_process(d), m1 = sample_process(m), q1 = sample_process(q);
    const auto th1 = thread_times(d);
    const auto pct = [&](const ProcSample& a, const ProcSample& b) { return a.ok && b.ok ? 100.0 * (b.cpu_100ns - a.cpu_100ns) / wall_100ns : -1.0; };
    json threads = json::object();
    for (const auto& [name, t] : th1) threads[name] = 100.0 * (t - (th0.count(name) ? th0.at(name) : 0)) / wall_100ns;
    return {{"seconds", wall_100ns / 1e7},
            {"wsmacd", {{"cpu_pct", pct(d0, d1)}, {"cpu_ms", (d1.cpu_100ns - d0.cpu_100ns) / 1e4}, {"working_set", d1.working_set},
                        {"private_bytes", d1.private_bytes}, {"write_bytes", d1.write_bytes - d0.write_bytes}, {"threads_cpu_pct", threads}}},
            {"manager", m ? json{{"cpu_pct", pct(m0, m1)}, {"working_set", m1.working_set}} : json(nullptr)},
            {"qemu", {{"cpu_pct", pct(q0, q1)}, {"working_set", q1.working_set}, {"private_bytes", q1.private_bytes}}},
            {"qemu_visible_windows", q ? visible_windows(q) : -1}};
}

std::string arg(const std::vector<std::string>& a, const std::string& name, const std::string& fallback = {}) {
    for (size_t i = 0; i + 1 < a.size(); ++i)
        if (a[i] == name) return a[i + 1];
    return fallback;
}
double num(const std::vector<std::string>& a, const std::string& name, double fallback) {
    const std::string v = arg(a, name);
    return v.empty() ? fallback : std::atof(v.c_str());
}

json summary_json(const Summary& s) {
    return {{"n", s.n}, {"min", s.min}, {"p50", s.p50}, {"p95", s.p95}, {"p99", s.p99}, {"max", s.max}, {"mean", s.mean}};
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
        json w0, w1, s0, s1;
        json r = process_window(in, seconds, [&] {
            w0 = api("GET", "/api/stream/windows"); s0 = api("GET", "/api/stream/status");
            std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
            w1 = api("GET", "/api/stream/windows"); s1 = api("GET", "/api/stream/status");
        });
        guest({"pkill", "-f", "/tmp/wsmac-bench.command"});
        const double frames = s1.value("frames", 0.0) - s0.value("frames", 0.0);
        r["terminal_fps"] = (presented(w1, "com.apple.Terminal") - presented(w0, "com.apple.Terminal")) / r["seconds"].get<double>();
        r["frames_presented"] = frames;
        r["wsmacd_cpu_ms_per_frame"] = frames > 0 ? r["wsmacd"]["cpu_ms"].get<double>() / frames : -1.0;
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
        const std::string app = arg(a, "--app"), bundle = arg(a, "--bundle"), proc = arg(a, "--proc");
        if (app.empty() || bundle.empty() || proc.empty()) return {{"error", "launch needs --app, --bundle and --proc"}};
        std::vector<double> times;
        int timeouts = 0;
        for (int run = 0, runs = static_cast<int>(num(a, "--runs", 5)); run < runs; ++run) {
            guest({"pkill", "-x", proc});
            for (int i = 0; i < 300 && presented(api("GET", "/api/stream/windows"), bundle) + 0 > 0; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::this_thread::sleep_for(std::chrono::seconds(5));
            const auto t = Clock::now();
            api("POST", "/api/apps/launch", json{{"id", app}});
            std::optional<double> got;
            while (!got && ms_since(t) < 120000) {
                got = launch_ms(api("GET", "/api/stream/windows"), bundle, ms_since(t));
                if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (got) times.push_back(*got); else ++timeouts;
        }
        return {{"launch_to_first_frame_ms", summary_json(summarize(times))}, {"samples_ms", times}, {"timeouts", timeouts}};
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
    return {{"error", "unknown scenario " + name}};
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> a;
    for (int i = 1; i < argc; ++i) a.push_back(utf8(argv[i]));
    if (a.empty() || a[0] == "--help") {
        std::cout << "usage: wsmac-bench <idle|frames|keys|launch|api|trace|setup-phases> [options] [--label <text>] [--out <file>]\n"
                     "See docs/roadmap/reports/P5-bench/README.md.\n";
        return a.empty() ? 2 : 0;
    }
    const std::string scenario = a[0], out_file = arg(a, "--out"), label = arg(a, "--label");
    json result{{"scenario", scenario}, {"args", a}};
    if (scenario == "setup-phases") {
        // Offline: no API, no env.
        std::ifstream log(fs::path(wide(a.size() > 1 ? a[1] : std::string())));
        if (!log) { std::cerr << "wsmac-bench: can't read the setup log\n"; return 2; }
        const auto phases = setup_phase_seconds(log);
        double total = 0;
        for (const auto& [k, v] : phases) total += v;
        result["metrics"] = {{"seconds", phases}, {"total_s", total}};
    } else {
        const std::string root = wsm::core::resolve_wsm_root();
        const auto token = wsm::core::read_api_token(root);
        if (!token) { std::cerr << "wsmac-bench: can't read WSMac's API token (is wsmacd running?)\n"; return 1; }
        g_token = *token;
        if (api("GET", "/api/health").contains("http_status")) {
            std::cerr << "wsmac-bench: wsmacd beside this exe does not answer\n";
            return 1;
        }
        const Install in = install_paths(root);
        const KeepAlive keep;
        result["env"] = environment(label, num(a, "--settle", 0));
        result["metrics"] = run_scenario(scenario, a, in);
    }
    const std::string text = result.dump(2);
    std::cout << text << "\n";
    if (!out_file.empty()) std::ofstream(fs::path(wide(out_file)), std::ios::binary) << text << "\n";
    return result["metrics"].contains("error") ? 2 : 0;
}
