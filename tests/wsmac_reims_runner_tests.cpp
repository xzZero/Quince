// reims-ctl runner (TD-04): timeout, kill and cancel, against tests/fake_reims_ctl.cpp.
#include "wsm/cancel_token.hpp"
#include "wsm/product.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/wsmac_config.hpp"

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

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
using wsm::runtime::split_reims_args;
constexpr auto npos = std::string::npos;

namespace {
// True while pid runs (not a zombie) after up to 3 s of waiting for it to end.
bool alive(const std::string& out) {
    const auto at = out.find("pid ");
    if (at == npos) return true;   // unknown: count as alive, so the CHECK fails
    const std::string stat = "/proc/" + std::to_string(std::stol(out.substr(at + 4))) + "/stat";
    for (int i = 0; i < 60; ++i) {
        std::string line;
        if (!std::getline(std::ifstream(stat), line)) return false;
        const auto close = line.rfind(')');
        if (close == npos || close + 2 >= line.size() || line[close + 2] == 'Z') return false;
        std::this_thread::sleep_for(50ms);
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_reims_runner_tests <fake_reims_ctl>\n"; return 2; }
    const std::string fake = argv[1];
    const std::string root = (std::filesystem::temp_directory_path() / "reims-runner-root").string();
    std::filesystem::create_directories(root);

    auto r = run_reims(fake, root, "echo hi", 5s);
    CHECK(r.started && r.exit_code == 0 && r.output.find("hi") != npos);
    CHECK(run_reims(fake, root, "exit 7", 5s).exit_code == 7);
    auto t0 = steady_clock::now();
    auto to = run_reims(fake, root, "sleep 60000", 300ms);
    CHECK(to.timed_out && to.exit_code == -1 && steady_clock::now() - t0 < 6s);
    CHECK(to.output.find("started") != npos);
    CancelToken c;
    std::thread([&] { std::this_thread::sleep_for(200ms); c.cancel(); }).detach();
    t0 = steady_clock::now();
    auto cc = run_reims(fake, root, "sleep 60000", 60s, &c);
    CHECK(cc.cancelled && !cc.timed_out && cc.exit_code == -1 && steady_clock::now() - t0 < 6s);
    int calls = 0;
    run_reims(fake, root, "progress", 5s, nullptr, [&](const std::string&) { ++calls; });
    CHECK(calls >= 1);
    CHECK(!run_reims(root + "/missing", root, "start x", 1s).started);

    // Review item 6: a timed-out or cancelled call kills reims-ctl's whole tree...
    auto tree = run_reims(fake, root, "spawn 60000", 500ms);
    CHECK(tree.timed_out && !alive(tree.output));
    // ...but never the QEMU that `start` leaves running, even while it holds the output pipe
    // (the read stops 5 s after reims-ctl exits).
    t0 = steady_clock::now();
    auto qemu = run_reims(fake, root, "start 60000", 5s);
    CHECK(qemu.exit_code == 0 && steady_clock::now() - t0 < 9s && alive(qemu.output));
    kill(static_cast<pid_t>(std::stol(qemu.output.substr(qemu.output.find("pid ") + 4))), SIGKILL);
    // Review item 10: reims-ctl inherits only its pipe and /dev/null, not other open fds.
    int other[2];
    CHECK(pipe(other) == 0);   // no O_CLOEXEC: exec would keep it, so only the spawn's fd closing stops it
    auto probe = run_reims(fake, root, "fd " + std::to_string(other[1]), 5s);
    close(other[0]);
    close(other[1]);
    CHECK(probe.exit_code == 0);
    CHECK(reims_timeout("create wsmac-default --macos tahoe") == 6h && reims_timeout("start x") == 10min &&
          reims_timeout("stop x --force") == 3min && reims_timeout("set x --cpus 4") == 2min);
    CancelToken w;
    CHECK(!w.wait_for(10ms));
    w.cancel();
    CHECK(w.wait_for(10s) && w.cancelled());
    w.reset();
    CHECK(!w.cancelled() && !w.wait_for(10ms));

    // Linux: reims-ctl's command line is split here (no shell), its env set for the child only.
    CHECK((split_reims_args(R"(create "a b" --extra-args "-qmp 'unix:/x y/in.sock,server=on'")")
          == std::vector<std::string>{"create", "a b", "--extra-args", "-qmp 'unix:/x y/in.sock,server=on'"}));
    CHECK((split_reims_args(R"(set x --extra-args "")") == std::vector<std::string>{"set", "x", "--extra-args", ""}));
    setenv("QUINCE_REIMS_KERNEL_70", "1", 1);
    auto e = run_reims(fake, root, "env", 5s);
    CHECK(e.output.find(root + "/runtime") != npos && e.output.find("KERNEL_70=1") != npos);
    CHECK(e.output.find("XDG_CACHE_HOME=" + root + "/cache") != npos);
    CHECK(std::string(getenv("XDG_DATA_HOME")) != root + "/runtime");           // child env only
    unsetenv("QUINCE_REIMS_KERNEL_70");
    const wsm::runtime::VmPaths vm{root, wsm::product::kVmName};
    CHECK(wsm::runtime::set_graphics_args(vm, "vmware-svga") == "set quince-default --graphics vmware-svga");   // cli_only_graphics_args
    CHECK(wsm::runtime::set_graphics_args(vm, "reims-vgpu") == "set quince-default --graphics reims-vgpu");   // passed straight through
    CHECK(wsm::runtime::set_graphics_args(vm, "metal").empty());                                              // not a reims-ctl value
    setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    setenv("DISPLAY", ":0", 1);
    const auto headless = run_reims(fake, root, "env", 5s).output;
    CHECK(headless.find("WAYLAND_DISPLAY") == npos && headless.find("DISPLAY=") == npos);   // unset_env (round 6 I4)
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("DISPLAY");
    const std::string d = root + "/sock";
    CHECK(wsm::runtime::extra_args_value({.socket_dir = d, .no_display = true}).find("-display none") != npos);
    CHECK(wsm::runtime::extra_args_value({.socket_dir = d}).find("-display") == npos);
    CHECK((wsm::runtime::extra_args_list({.no_display = true}) == std::vector<std::string>{"-display", "none"}));
    // CLI-only mode (ruling 11): [runtime] graphics takes reims-ctl's two values; anything else warns once.
    const auto cli_only = wsm::runtime::parse_wsmac_config("[runtime]\ngraphics = vmware-svga\n");
    CHECK(cli_only.runtime_graphics == "vmware-svga" && cli_only.warnings.empty());
    CHECK(wsm::runtime::parse_wsmac_config("").runtime_graphics == "reims-vgpu");
    const auto bad = wsm::runtime::parse_wsmac_config("[runtime]\ngraphics = metal\n");
    CHECK(bad.runtime_graphics == "reims-vgpu" && bad.warnings.size() == 1 && bad.warnings[0].find("runtime.graphics") == 0);
    std::cout << "wsmac_reims_runner_tests passed\n";
    return 0;
}
