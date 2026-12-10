// PortForwarder (P2 E2) with an injected Spawn: the "ssh" children are wsmac_fake_ssh processes
// that only sleep, and the watcher's output is a pipe this test writes to. No port is bound and
// no guest is contacted.
#include "wsm/port_forward.hpp"
#include "wsm/port_forwarder.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::GuestSsh;
using wsm::runtime::PortForwarder;
using Argv = std::vector<std::wstring>;

namespace {

struct Spawned { Argv argv; HANDLE process; };

std::mutex mu;
std::vector<Spawned> spawned;
HANDLE watcher_write = nullptr;   // the test's end of the current watcher's stdout

HANDLE spawn_fake(const Argv& argv, HANDLE* stdout_read) {
    std::wstring line = wsm::runtime::windows_command_line(argv);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = si.hStdOutput = si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(argv[0].c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(nul);
    if (!ok) return nullptr;
    CloseHandle(pi.hThread);
    if (stdout_read) {
        HANDLE r = nullptr, w = nullptr;
        CreatePipe(&r, &w, nullptr, 0);
        *stdout_read = r;
        std::lock_guard<std::mutex> l(mu);
        if (watcher_write) CloseHandle(watcher_write);
        watcher_write = w;
    }
    HANDLE copy = nullptr;
    DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS);
    std::lock_guard<std::mutex> l(mu);
    spawned.push_back({argv, copy});
    return pi.hProcess;
}

void feed(const std::string& text) {
    std::lock_guard<std::mutex> l(mu);
    DWORD n = 0;
    WriteFile(watcher_write, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
}

bool has(const Argv& a, const std::wstring& s) { return std::find(a.begin(), a.end(), s) != a.end(); }

std::vector<Spawned> forwards() {
    std::lock_guard<std::mutex> l(mu);
    std::vector<Spawned> out;
    for (const auto& s : spawned) if (has(s.argv, L"-N")) out.push_back(s);
    return out;
}

bool eventually(const std::function<bool()>& f, int ms = 5000) {
    for (int i = 0; i < ms / 20; ++i) { if (f()) return true; Sleep(20); }
    return f();
}

bool exited(HANDLE h) { return WaitForSingleObject(h, 3000) == WAIT_OBJECT_0; }

} // namespace

static int run() {
    _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "60000");
    _putenv_s("WSMAC_FAKE_SSH_LOG", "");
    const GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id", L"C:\\kh", 2322};
    std::atomic<bool> connected{true};
    std::atomic<bool> port_free{true};
    wsm::runtime::WsmacConfig cfg;
    cfg.network_exclude_ports = {5173};
    // B-5: a manual TCP rule owns host port 3001, so localhost forwarding leaves it alone.
    cfg.port_rules = {{false, 3001, 80, false}};
    std::vector<std::string> log;
    std::mutex log_mu;

    PortForwarder f([&] { return std::optional<GuestSsh>(g); }, spawn_fake, [&] { return connected.load(); },
                    [&] { return cfg; },
                    [&](const std::string& s) { std::lock_guard<std::mutex> l(log_mu); log.push_back(s); },
                    [&](uint16_t) { return port_free.load(); });
    f.start();

    // The watcher: ssh -T ... -- wsm@127.0.0.1 <port_watch_command()>.
    CHECK(eventually([] { std::lock_guard<std::mutex> l(mu); return !spawned.empty(); }));
    Argv watcher;
    { std::lock_guard<std::mutex> l(mu); watcher = spawned[0].argv; }
    CHECK(has(watcher, L"-T") && !has(watcher, L"-N") && has(watcher, L"BatchMode=yes"));
    const std::string cmd = wsm::runtime::port_watch_command();
    CHECK(watcher.back() == std::wstring(cmd.begin(), cmd.end()));

    // P 3000: exactly one forward, bound to 127.0.0.1 only. 5173 is excluded, 22 never forwarded,
    // 3001 belongs to a manual rule.
    feed("noise\nP 22 3000 3001 5173\n");
    CHECK(eventually([] { return forwards().size() == 1; }));
    Sleep(300);
    CHECK(forwards().size() == 1);
    const auto fw = forwards()[0];
    CHECK(has(fw.argv, L"127.0.0.1:3000:localhost:3000") && has(fw.argv, L"ExitOnForwardFailure=yes"));
    CHECK(fw.argv[fw.argv.size() - 1] == L"wsm@127.0.0.1" && fw.argv[fw.argv.size() - 2] == L"--");
    CHECK(f.forwarded() == std::vector<uint16_t>{3000} && f.active());
    feed("P 3000 3001 5173\n");                     // same report: nothing new
    Sleep(300);
    CHECK(forwards().size() == 1);

    // P: the forward stops.
    feed("P\n");
    CHECK(exited(fw.process));
    CHECK(eventually([&] { return f.forwarded().empty() && !f.active(); }));

    // A host port in use is skipped and logged.
    port_free = false;
    feed("P 4000\n");
    CHECK(eventually([&] { std::lock_guard<std::mutex> l(log_mu);
        return std::find(log.begin(), log.end(), "skip 4000: host port in use") != log.end(); }));
    CHECK(forwards().size() == 1 && f.forwarded().empty());
    port_free = true;

    // Disconnect kills the forwards and the watcher; reconnect starts a new watcher.
    feed("P 4000 8080\n");
    CHECK(eventually([] { return forwards().size() == 3; }));
    connected = false;
    for (const auto& s : forwards()) CHECK(exited(s.process));
    { std::lock_guard<std::mutex> l(mu); CHECK(exited(spawned[0].process)); }
    CHECK(eventually([&] { return f.forwarded().empty(); }));
    connected = true;
    CHECK(eventually([] { std::lock_guard<std::mutex> l(mu); return spawned.size() == 5; }));
    feed("P 3000\n");
    CHECK(eventually([] { return forwards().size() == 4; }));

    // M1: at most 64 forwards; each port over the cap is logged once and not started.
    std::string many = "P 3000";
    for (int p = 10000; p < 10070; ++p) many += " " + std::to_string(p);
    feed(many + "\n");
    CHECK(eventually([&] { return f.forwarded().size() == PortForwarder::kMaxForwards; }));
    const auto limit_lines = [&] {
        std::lock_guard<std::mutex> l(log_mu);
        return std::count_if(log.begin(), log.end(), [](const std::string& s) { return s.find("forward limit") != std::string::npos; });
    };
    CHECK(eventually([&] { return limit_lines() == 71 - PortForwarder::kMaxForwards; }));
    feed(many + "\n");                               // the same report again: no new lines, no new children
    Sleep(300);
    CHECK(limit_lines() == 71 - PortForwarder::kMaxForwards && f.forwarded().size() == PortForwarder::kMaxForwards);

    // stop() kills everything and returns in under 2 s.
    const auto t0 = std::chrono::steady_clock::now();
    f.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    std::lock_guard<std::mutex> l(mu);
    for (const auto& s : spawned) { CHECK(exited(s.process)); CloseHandle(s.process); }
    return 0;
}

int main() {
    int rc = run();
    if (rc == 0) {
        wsm::runtime::WsmacConfig off;
        off.network_localhost_forwarding = false;
        size_t before;
        { std::lock_guard<std::mutex> l(mu); before = spawned.size(); }
        const GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id", L"C:\\kh", 2322};
        {
            PortForwarder f([&] { return std::optional<GuestSsh>(g); }, spawn_fake, [] { return true; },
                            [&] { return off; }, [](const std::string&) {}, [](uint16_t) { return true; });
            f.start();
            Sleep(800);
        }
        std::lock_guard<std::mutex> l(mu);
        if (spawned.size() != before) { std::cerr << "CHECK FAILED: watcher started with forwarding off\n"; rc = 1; }
    }
    if (rc == 0) std::cout << "wsmac_port_forwarder_tests passed\n";
    return rc;
}
