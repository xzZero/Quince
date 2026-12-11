// reims-ctl runner (TD-04): timeout, kill and cancel, against tests/fake_reims_ctl.cpp.
#include "wsm/cancel_token.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/reims_runner.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using std::chrono::steady_clock;
using namespace std::chrono_literals;
using wsm::runtime::CancelToken;
using wsm::runtime::reims_timeout;
using wsm::runtime::run_reims;

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_reims_runner_tests <fake_reims_ctl.exe>\n"; return 2; }
    const std::string fake = argv[1];
    const std::string root = std::filesystem::temp_directory_path().string();

    auto r = run_reims(fake, root, "echo hi", 5s);
    CHECK(r.started && r.exit_code == 0 && r.output.find("hi") != std::string::npos);
    CHECK(run_reims(fake, root, "exit 7", 5s).exit_code == 7);
    auto t0 = steady_clock::now();
    auto to = run_reims(fake, root, "sleep 60000", 300ms);
    CHECK(to.timed_out && to.exit_code == -1 && steady_clock::now() - t0 < 6s);
    CHECK(to.output.find("started") != std::string::npos);
    CancelToken c;
    std::thread([&] { Sleep(200); c.cancel(); }).detach();
    t0 = steady_clock::now();
    auto cc = run_reims(fake, root, "sleep 60000", 60s, &c);
    CHECK(cc.cancelled && !cc.timed_out && cc.exit_code == -1 && steady_clock::now() - t0 < 6s);
    int calls = 0;
    run_reims(fake, root, "progress", 5s, nullptr, [&](const std::string&) { ++calls; });
    CHECK(calls >= 1);
    CHECK(!run_reims(root + "\\missing.exe", root, "start x", 1s).started);

    // Review item 6: a timed-out or cancelled call kills reims-ctl's whole tree...
    const auto alive = [](const std::string& out) {
        const auto at = out.find("pid ");
        if (at == std::string::npos) return true;   // unknown: count as alive, so the CHECK fails
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, std::stoul(out.substr(at + 4)));
        if (!h) return false;
        const bool running = WaitForSingleObject(h, 3000) == WAIT_TIMEOUT;
        CloseHandle(h);
        return running;
    };
    auto tree = run_reims(fake, root, "spawn 60000", 500ms);
    CHECK(tree.timed_out && !alive(tree.output));
    {   // L-120: after a cancel, no process of reims-ctl's tree is left, also not a reims-util
        // whose terminate waits for NTFS to zero-fill its .part (in wsmacd's own job, like wsmacd).
        CHECK(wsm::runtime::initialize_child_processes());
        CancelToken k;
        const auto kc = run_reims(fake, root, "download 512", 60s, &k, [&](const std::string& out) {
            if (out.find("downloading") != std::string::npos) k.cancel(); });
        const auto at = kc.output.find("pid ");
        CHECK(kc.cancelled && at != std::string::npos);
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, std::stoul(kc.output.substr(at + 4)));
        const bool gone = !h || WaitForSingleObject(h, 2000) == WAIT_OBJECT_0;
        if (h) CloseHandle(h);
        CHECK(gone);
    }
    // ...but never the QEMU that `start` leaves running.
    auto qemu = run_reims(fake, root, "start 60000", 5s);
    CHECK(qemu.exit_code == 0 && alive(qemu.output));
    {
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, std::stoul(qemu.output.substr(qemu.output.find("pid ") + 4)));
        if (h) { TerminateProcess(h, 0); CloseHandle(h); }
    }
    // Review item 10: reims-ctl inherits only its pipe and NUL, not other inheritable handles.
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    HANDLE other = CreateEventW(&inheritable, TRUE, TRUE, nullptr);   // signalled; the child resets it if it has it
    auto probe = run_reims(fake, root, "handle " + std::to_string(reinterpret_cast<uintptr_t>(other)), 5s);
    const bool still_set = WaitForSingleObject(other, 0) == WAIT_OBJECT_0;
    CloseHandle(other);
    CHECK(probe.exit_code == 0 && still_set);
    CHECK(reims_timeout("create wsmac-default --macos tahoe") == 6h && reims_timeout("start x") == 10min &&
          reims_timeout("stop x --force") == 3min && reims_timeout("set x --cpus 4") == 2min);
    CancelToken w;
    CHECK(!w.wait_for(10ms));
    w.cancel();
    CHECK(w.wait_for(10s) && w.cancelled());
    w.reset();
    CHECK(!w.cancelled());
    std::cout << "wsmac_reims_runner_tests passed\n";
    return 0;
}
