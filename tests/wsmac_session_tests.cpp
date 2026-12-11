// Session runner over the system ssh (P2 B2), run against tests/fake_ssh.cpp only: ssh argv and
// options, -o injection, binary stdin, exit codes, the 255/127 probe, signals and a hard kill.
#include "wsmac/cli.hpp"

#include "wsm/guest_ssh.hpp"

#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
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
using wsm::runtime::GuestSsh;
using wsmac::Mode;

namespace {

fs::path g_dir;   // $TMPDIR/quince-session-<pid>
fs::path log_path() { return g_dir / "fake-ssh.log"; }

std::string read_log() {
    std::ifstream f(log_path(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

void clear_log() {
    std::error_code ec;
    fs::remove(log_path(), ec);
}

bool wait_for(const std::string& part, int ms) {
    for (int i = 0; i < ms / 20; ++i) {
        if (read_log().find(part) != std::string::npos) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

// One block per fake ssh call; each starts with "pid:".
std::vector<std::string> calls(const std::string& log) {
    std::vector<std::string> out;
    for (size_t at = log.find("pid:"); at != std::string::npos;) {
        const size_t next = log.find("pid:", at + 4);
        out.push_back(log.substr(at, next == std::string::npos ? std::string::npos : next - at));
        at = next;
    }
    return out;
}

// guest_exec helper calls (-T, -n, -F /dev/null) whose argv holds part.
int helpers_with(const std::string& part) {
    int n = 0;
    for (const auto& c : calls(read_log()))
        if (c.find("arg:-T\n") != std::string::npos && c.find("arg:-n\n") != std::string::npos &&
            c.find("arg:-F\narg:/dev/null\n") != std::string::npos && c.find(part) != std::string::npos)
            ++n;
    return n;
}

pid_t first_pid(const std::string& log) {
    const auto at = log.find("pid:");
    return at == std::string::npos ? -1 : static_cast<pid_t>(std::stol(log.substr(at + 4)));
}

// Gone: no such pid, or a zombie no one has reaped yet.
bool gone(pid_t pid) {
    if (kill(pid, 0) != 0) return true;
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string stat((std::istreambuf_iterator<char>(f)), {});
    const auto paren = stat.rfind(')');
    return paren == std::string::npos || stat.substr(paren + 2, 1) == "Z";
}

bool gone_within(pid_t pid, int ms) {
    for (int i = 0; i < ms / 20; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(20)))
        if (gone(pid)) return true;
    return gone(pid);
}

GuestSsh test_guest() {
    GuestSsh g;
    g.ssh_exe = WSMAC_FAKE_SSH;
    g.key = g_dir / "id_ed25519";
    g.known_hosts = g_dir / "known_hosts";
    g.port = 2322;
    return g;
}

// A stdin pipe already holding bytes, write end closed: the child reads them, then EOF.
int stdin_with(const std::string& bytes) {
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) return -1;
    if (write(p[1], bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size())) {}
    close(p[1]);
    return p[0];
}

int session(const GuestSsh& g, const std::string& remote, const std::string& id, const std::string& in, const char* rc,
            std::string* err_text = nullptr, const std::function<bool()>& guest_running = {}) {
    setenv("WSMAC_FAKE_SSH_RC", rc, 1);
    const int r = stdin_with(in);
    std::ostringstream captured;
    auto* old = std::cerr.rdbuf(captured.rdbuf());
    const int code = wsmac::run_session(g, Mode::Pipe, remote, id, {r, 1, 2}, guest_running);
    std::cerr.rdbuf(old);
    close(r);
    if (err_text) *err_text = captured.str();
    return code;
}

// A stand-in quince: its own process group, as a shell gives a job, and SIGINT ignored, as `&`
// leaves it (L-227). Runs one pipe session and exits with run_session's code.
pid_t fork_session(const GuestSsh& g, const std::string& remote, const std::string& id) {
    const pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        signal(SIGINT, SIG_IGN);
        const int in = open("/dev/null", O_RDONLY | O_CLOEXEC);
        _exit(wsmac::run_session(g, Mode::Pipe, remote, id, {in, 1, 2}));
    }
    if (pid > 0) setpgid(pid, pid);
    return pid;
}

// The child's exit code, or -1 if it did not exit within ms (it is then killed).
int wait_child(pid_t pid, int ms) {
    int status = 0;
    for (int i = 0; i < ms / 20; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(20)))
        if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}

} // namespace

static int run() {
    CHECK(wsmac::choose_mode(true, true) == Mode::Pty);
    CHECK(wsmac::choose_mode(true, false) == Mode::Pipe);
    CHECK(wsmac::choose_mode(false, true) == Mode::Pipe);
    CHECK(wsmac::choose_mode(false, false) == Mode::Pipe);

    const GuestSsh g = test_guest();
    // guest_exec's first-connection check does not apply once the host key is pinned.
    std::ofstream(g.known_hosts) << wsm::product::kGuestHostKeyAlias << " ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAITestOnly\n";

    // argv shape: -T or -tt, P1's options (-F /dev/null first, strict host key), "--", the
    // destination, then the remote command last and whole.
    const std::string kId = "0123456789abcdef";
    const std::string inject = wsmac::build_remote_command({kId, "~", {}, {}, false, {"-oProxyCommand=calc", "x"}});
    const auto pipe_argv = wsmac::session_argv(g, Mode::Pipe, inject);
    CHECK(pipe_argv.size() > 6);
    CHECK(pipe_argv[0] == g.ssh_exe.string() && pipe_argv[1] == "-T" && pipe_argv[2] == "-F" && pipe_argv[3] == "/dev/null");
    const auto has = [&](const std::string& o) { return std::find(pipe_argv.begin(), pipe_argv.end(), o) != pipe_argv.end(); };
    CHECK(has("StrictHostKeyChecking=yes") && has("ForwardAgent=no") && !has("-tt"));
    CHECK(pipe_argv[pipe_argv.size() - 3] == "--" && pipe_argv[pipe_argv.size() - 2] == "wsm@127.0.0.1");
    CHECK(pipe_argv.back() == inject);
    for (size_t i = 0; i + 1 < pipe_argv.size(); ++i) CHECK(pipe_argv[i].find("ProxyCommand") == std::string::npos);
    const auto pty_argv = wsmac::session_argv(g, Mode::Pty, inject);
    CHECK(pty_argv[0] == g.ssh_exe.string() && pty_argv[1] == "-tt" && pty_argv[2] == "-F" && pty_argv[3] == "/dev/null");
    const std::string tricky = "echo \"q\" a\\b 'x' \xc3\xbc\nend\\";
    CHECK(wsmac::session_argv(g, Mode::Pipe, tricky).back() == tricky);

    // Against the fake: the remote command arrives byte for byte, stdin is binary-clean.
    setenv("WSMAC_FAKE_SSH_LOG", log_path().c_str(), 1);
    setenv("WSMAC_FAKE_SSH_SLEEP_MS", "0", 1);
    clear_log();
    CHECK(session(g, tricky, kId, std::string("\x00\xff\r\n", 4), "0") == 0);
    std::string log = read_log();
    CHECK(log.find("arg:" + tricky + "\n") != std::string::npos);
    CHECK(log.find(std::string("--stdin--\n\x00\xff\r\n--end--\n", 22)) != std::string::npos);
    setenv("WSMAC_FAKE_SSH_PROBE_RC", "0", 1);   // a reachable guest: its exit codes come back as they are
    for (const char* rc : {"0", "1", "127", "130"}) CHECK(session(g, "x", kId, "", rc) == std::atoi(rc));
    unsetenv("WSMAC_FAKE_SSH_PROBE_RC");

    {   // A fake killed by SIGTERM gives 128 + 15.
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "5000", 1);
        clear_log();
        std::thread t([] { if (wait_for("arg:term-me\n", 5000)) kill(first_pid(read_log()), SIGTERM); });
        const int code = session(g, "term-me", kId, "", "0");
        t.join();
        CHECK(code == 143);
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "0", 1);
    }

    {   // ssh gets its three std fds only, not other open fds of quince.
        const int stray = open("/dev/null", O_RDONLY);   // no O_CLOEXEC on purpose
        CHECK(stray >= 0);
        setenv("WSMAC_FAKE_SSH_PROBE_FD", std::to_string(stray).c_str(), 1);
        clear_log();
        CHECK(session(g, "x", kId, "", "0") == 0);
        unsetenv("WSMAC_FAKE_SSH_PROBE_FD");
        close(stray);
        CHECK(read_log().find("probe:closed\n") != std::string::npos && read_log().find("probe:open") == std::string::npos);
    }

    // 255 with an unreachable guest: the probe (guest_exec "true": -T -n -F /dev/null) also fails.
    clear_log();
    std::string err;
    CHECK(session(g, "x", kId, "", "255", &err) == 255);
    CHECK(err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    CHECK(helpers_with("arg:true\n") == 1);

    // L-230: ssh exits 127 when the guest side dies by a signal (a guest shutdown kills the
    // wrapper). Unreachable afterwards: the message and 255. Reachable: 127 stays (command not found).
    setenv("WSMAC_FAKE_SSH_PROBE_RC", "255", 1);
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err) == 255);
    CHECK(err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    setenv("WSMAC_FAKE_SSH_PROBE_RC", "0", 1);
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err) == 127);
    CHECK(err.find("cannot reach") == std::string::npos);
    // L-230 rest: during a macOS shutdown sshd still answers the probe; quinced's view decides. Asked
    // only for 255 and 127, and only after the probe passed.
    int asked = 0;
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err, [&] { ++asked; return false; }) == 255);
    CHECK(asked == 1 && err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err, [&] { ++asked; return true; }) == 127);
    CHECK(asked == 2 && err.find("cannot reach") == std::string::npos);
    CHECK(session(g, "x", kId, "", "1", nullptr, [&] { ++asked; return false; }) == 1 && asked == 2);
    unsetenv("WSMAC_FAKE_SSH_PROBE_RC");

    // Review Focus 3, pipe mode. The terminal's SIGINT goes to the whole foreground group: quince
    // and its session ssh (same group), not the helpers (own group). The ssh ignores it (it
    // inherited SIG_IGN); quince, which took SIGINT back over its own SIG_IGN, stops the guest
    // command: kill -2, then kill -15, then SIGKILL to ssh.
    setenv("WSMAC_FAKE_SSH_SLEEP_MS", "5000", 1);
    setenv("WSMAC_FAKE_SSH_RC", "0", 1);
    {
        const std::string id = "00000000000000bb";
        clear_log();
        const pid_t q = fork_session(g, "sleep 100", id);
        CHECK(q > 0);
        CHECK(wait_for("arg:sleep 100\n", 5000));
        const pid_t fake = first_pid(read_log());
        kill(-q, SIGINT);
        CHECK(wait_for("arg:" + wsmac::stop_command(id, 2) + "\n", 5000));
        CHECK(helpers_with("kill -2 ") == 1 && helpers_with("kill -15 ") == 0);
        CHECK(!gone(fake));   // the group's SIGINT reached it and was ignored
        kill(-q, SIGINT);
        CHECK(wait_for("arg:" + wsmac::stop_command(id, 15) + "\n", 5000));
        CHECK(helpers_with("kill -15 ") == 1 && !gone(fake));
        kill(-q, SIGINT);
        CHECK(wait_child(q, 5000) == 137);   // the fake would have exited 0 or 130, not 137, without the SIGKILL
        CHECK(gone(fake));
    }
    {   // SIGTERM (as `timeout` sends it): one kill -15 helper, then 143 within 7.5 s. The stop call
        // takes 4 s and ssh would run 20 s: the 5 s grace counts from the signal, not from after the call (9 s).
        const std::string id = "00000000000000cc";
        clear_log();
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "20000", 1);
        setenv("WSMAC_FAKE_SSH_PROBE_SLEEP_MS", "4000", 1);
        const pid_t q = fork_session(g, "sleep 100", id);
        CHECK(q > 0);
        CHECK(wait_for("arg:sleep 100\n", 5000));
        const auto t0 = std::chrono::steady_clock::now();
        kill(q, SIGTERM);
        CHECK(wait_child(q, 7500) == 143);
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(7500));
        unsetenv("WSMAC_FAKE_SSH_PROBE_SLEEP_MS");
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "5000", 1);
        CHECK(helpers_with("kill -15 ") == 1 && helpers_with("kill -2 ") == 0);
    }
    {   // A hard-killed quince takes its session ssh with it (PR_SET_PDEATHSIG).
        clear_log();
        const pid_t q = fork_session(g, "sleep 100", "00000000000000aa");
        CHECK(q > 0);
        CHECK(wait_for("arg:sleep 100\n", 5000));
        const pid_t fake = first_pid(read_log());
        CHECK(fake > 0 && !gone(fake));
        kill(q, SIGKILL);
        CHECK(wait_child(q, 2000) == 128 + SIGKILL);
        CHECK(gone_within(fake, 2000));
    }
    {   // Pty mode: quince puts back the tty mode it saw before ssh, as a SIGKILLed ssh -tt leaves
        // the terminal raw. The test plays ssh's raw mode by clearing ECHO while the fake runs.
        int m = -1, s = -1;
        CHECK(openpty(&m, &s, nullptr, nullptr, nullptr) == 0);
        termios t{};
        CHECK(tcgetattr(s, &t) == 0 && (t.c_lflag & ECHO));
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "1000", 1);
        setenv("WSMAC_FAKE_SSH_SKIP_STDIN", "1", 1);
        clear_log();
        std::atomic<bool> made_raw{false};   // the session really ran with the tty raw
        std::thread raw([s, &made_raw] {
            if (!wait_for("arg:pty-me\n", 5000)) return;
            termios r{};
            tcgetattr(s, &r);
            r.c_lflag &= ~(ECHO | ICANON);
            made_raw = tcsetattr(s, TCSANOW, &r) == 0 && tcgetattr(s, &r) == 0 && !(r.c_lflag & ECHO);
        });
        const int code = wsmac::run_session(g, Mode::Pty, "pty-me", kId, {s, 1, 2});
        raw.join();
        unsetenv("WSMAC_FAKE_SSH_SKIP_STDIN");
        unsetenv("WSMAC_FAKE_SSH_SLEEP_MS");
        CHECK(code == 0 && made_raw);
        CHECK(tcgetattr(s, &t) == 0 && (t.c_lflag & ECHO) && (t.c_lflag & ICANON));
        close(s);
        close(m);
    }
    return 0;
}

int main() {
    g_dir = fs::temp_directory_path() / ("quince-session-" + std::to_string(getpid()));
    fs::create_directories(g_dir);
    const int rc = run();
    std::error_code ec;
    fs::remove_all(g_dir, ec);
    if (rc == 0) std::cout << "wsmac_session_tests passed\n";
    return rc;
}
