// reims-ctl runner (TD-04): timeout, kill and cancel, against tests/fake_reims_ctl.cpp.
#include "wsm/cancel_token.hpp"
#include "wsm/product.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/wsmac_config.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iterator>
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
    {   // WSMac L-120: a cancel returns only once every process of reims-ctl's group has ended, also one
        // that ends slowly after the SIGKILL. As this test's subreaper (for this block only), the
        // killed grandchild stays in the group as our zombie until we reap it: the runner must wait.
        const std::string file = root + "/tree.out";
        std::filesystem::remove(file);
        CHECK(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
        std::atomic<bool> returned{false}, waited{false}, gave_up{false};
        std::atomic<pid_t> grandchild{-1};
        pid_t reaped = -1;
        std::thread reaper([&] {
            for (int i = 0; i < 500 && grandchild <= 0; ++i, std::this_thread::sleep_for(10ms)) {
                std::ifstream in(file);
                const std::string w((std::istreambuf_iterator<char>(in)), {});
                if (w.rfind("pid ", 0) == 0 && w.find('\n') != npos) grandchild = static_cast<pid_t>(std::stol(w.substr(4)));
            }
            const pid_t gc = grandchild;
            if (gc > 0) {
                const std::string stat = "/proc/" + std::to_string(gc) + "/stat";
                for (int i = 0; i < 500; ++i, std::this_thread::sleep_for(10ms)) {   // dead, a zombie
                    std::string line;
                    if (std::getline(std::ifstream(stat), line) && line[line.rfind(')') + 2] == 'Z') break;
                }
                std::this_thread::sleep_for(300ms);
                waited = !returned;   // the runner still waits on the zombie
                // ECHILD (or 0) until fake_reims_ctl has exited and the zombie is reparented to us.
                for (int i = 0; i < 500 && reaped != gc; ++i, std::this_thread::sleep_for(10ms)) reaped = waitpid(gc, nullptr, WNOHANG);
            }
            if (reaped > 0 && reaped == gc) return;
            // Never leave the runner polling for 10 min: reap what we adopted; the test then fails.
            gave_up = true;
            if (gc > 0) kill(gc, SIGKILL);
            while (!returned) {
                gc > 0 ? waitpid(gc, nullptr, WNOHANG) : waitpid(-1, nullptr, WNOHANG);
                std::this_thread::sleep_for(10ms);
            }
        });
        CancelToken k;
        const auto kc = run_reims(fake, root, "tree \"" + file + "\"", 60s, &k, [&](const std::string& out) {
            if (out.find("tree") != npos) k.cancel(); });
        returned = true;
        reaper.join();
        prctl(PR_SET_CHILD_SUBREAPER, 0);
        const auto size_now = [&] { std::error_code ec; const auto s = std::filesystem::file_size(file, ec); return ec ? 0 : s; };
        const auto at_return = size_now();
        CHECK(kc.cancelled && !kc.group_left && grandchild > 0);
        CHECK(!gave_up && waited && reaped == grandchild);
        CHECK(kill(grandchild, 0) != 0 && errno == ESRCH);   // gone at return, not merely a zombie
        std::this_thread::sleep_for(100ms);
        CHECK(size_now() == at_return);   // nothing writes after the runner returned
    }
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

    // RuntimeHost before each start (fix round 1): the CLI-only graphics and -display none, through
    // the fake reims-ctl at the root's dev path (tool_path's fallback); its calls land in runtime.log.
    {
        namespace fs = std::filesystem;
        const fs::path h = fs::temp_directory_path() / "reims-runner-host";
        fs::remove_all(h);
        fs::create_directories(h / "cache/cargo/bin");
        fs::copy_file(fake, h / "cache/cargo/bin/reims-ctl");
        const fs::path vm_dir = h / "runtime/reims-ctl/vms/quince-default";
        fs::create_directories(vm_dir);
        fs::create_directories(h / "config/quince");
        setenv("XDG_CONFIG_HOME", (h / "config").c_str(), 1);
        // These checks cover the no-socket-dir path (E4: extra args then hold only -display); the
        // socket args are runtime_sockets_tests' business.
        const std::string saved_rt = getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "";
        unsetenv("XDG_RUNTIME_DIR");
        const auto conf = [&](const char* g) { std::ofstream(h / "config/quince/quince.conf") << "[runtime]\ngraphics = " << g << "\n"; };
        const auto toml = [&](const char* extra) { std::ofstream(vm_dir / "vm.toml") << "name = \"quince-default\"\ncpus = 4\nmemory_mib = 5120\n" << extra; };
        const auto start_log = [&](wsm::runtime::RuntimeHost& host) {
            fs::remove(h / "logs/runtime.log");
            std::string err;
            if (!host.ensure_running(err)) return "ensure_running failed: " + err;
            std::ifstream in(h / "logs/runtime.log");
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        wsm::runtime::RuntimeHost host(h.string());
        toml("");
        conf("vmware-svga");
        auto l = start_log(host);
        CHECK(l.find("set quince-default --graphics vmware-svga") != npos);
        CHECK(l.find("--extra-args \"-display none\"") != npos);
        CHECK(l.find("start quince-default") != npos);
        toml("graphics = \"vmware-svga\"\nextra_args = [\"-display\", \"none\"]\n");
        conf("reims-vgpu");
        l = start_log(host);
        CHECK(l.find("set quince-default --graphics reims-vgpu") != npos && l.find("--extra-args \"\"") != npos);
        toml("graphics = \"reims-vgpu\"\n");   // already as configured: no graphics or extra-args set
        l = start_log(host);
        CHECK(l.find("--graphics") == npos && l.find("--extra-args") == npos && l.find("start quince-default") != npos);
        conf("metal");   // a bad value: reims-vgpu, and one warning per process
        l = start_log(host) + start_log(host);
        CHECK(l.find("runtime.graphics") != npos && l.find("runtime.graphics") == l.rfind("runtime.graphics"));
        CHECK(l.find("--graphics") == npos && l.find("--extra-args") == npos);
        // K5: a Sequoia instance gets the fallback display whatever is configured (graphics_for).
        conf("reims-vgpu");
        const auto cfg_dir = wsm::runtime::active_vm(h.string()).config_dir();
        fs::create_directories(cfg_dir);
        std::ofstream(cfg_dir / "macos") << "sequoia\n";
        l = start_log(host);
        CHECK(l.find("set quince-default --graphics vmware-svga") != npos && l.find("--extra-args \"-display none\"") != npos);
        fs::remove(cfg_dir / "macos");
        // C1: a refused set is logged, naming the saved graphics or saying there is none.
        toml("graphics = \"\"\n");
        conf("vmware-svga");
        std::ofstream(h / "cache/cargo/bin/set-fails");
        l = start_log(host);
        fs::remove(h / "cache/cargo/bin/set-fails");
        CHECK(l.find("graphics vmware-svga couldn't be set; the VM starts with its saved graphics") != npos);
        // P4 V2 (non_tahoe_starts_fallback): an imported Sequoia instance and a cloned Tahoe one
        // take P1's start path unchanged; the Sequoia start says once why it has no reims Metal.
        conf("reims-vgpu");
        const auto start_instance = [&](const char* name, const char* macos) {
            const auto vm = *wsm::runtime::vm_paths(h.string(), name);
            fs::create_directories(vm.vm_dir());
            std::ofstream(vm.vm_toml()) << "name = \"" << name << "\"\ncpus = 4\nmemory_mib = 5120\n";
            fs::create_directories(vm.config_dir());
            std::ofstream(vm.config_dir() / "macos") << macos << "\n";
            std::string err;
            return host.select(vm, err) ? start_log(host) : "select failed: " + err;
        };
        l = start_instance("seq-1", "sequoia");
        const auto set_at = l.find("set seq-1 --graphics vmware-svga");
        CHECK(set_at != npos && l.find("start seq-1") != npos && set_at < l.find("start seq-1"));
        const std::string why = "macOS Sequoia has no reims GPU driver; using the fallback display.";
        CHECK(l.find(why) != npos && l.find(why) == l.rfind(why));
        conf("vmware-svga");   // final review I5: the log fires for Sequoia even when the config already says vmware-svga
        l = start_instance("seq-2", "sequoia");
        CHECK(l.find(why) != npos && l.find(why) == l.rfind(why));
        conf("reims-vgpu");
        l = start_instance("tahoe-c", "tahoe");
        CHECK(l.find("--graphics vmware-svga") == npos && l.find("start tahoe-c") != npos && l.find("no reims GPU driver") == npos);
        unsetenv("XDG_CONFIG_HOME");
        if (!saved_rt.empty()) setenv("XDG_RUNTIME_DIR", saved_rt.c_str(), 1);
        fs::remove_all(h);
    }

    // ssh_port's probe (fix round 1): a held UDP port reads busy even when its holder allows
    // address reuse, and a TCP listener's port reads busy.
    {
        const int u = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        const int one = 1;
        setsockopt(u, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof a;
        CHECK(bind(u, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && getsockname(u, reinterpret_cast<sockaddr*>(&a), &len) == 0);
        CHECK(!wsm::runtime::port_free(ntohs(a.sin_port), true));
        close(u);
        const int t = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        a.sin_port = 0;
        len = sizeof a;
        CHECK(bind(t, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && listen(t, 1) == 0 &&
              getsockname(t, reinterpret_cast<sockaddr*>(&a), &len) == 0);
        CHECK(!wsm::runtime::tcp_port_free(ntohs(a.sin_port)));
        close(t);
    }
    std::cout << "wsmac_reims_runner_tests passed\n";
    return 0;
}
