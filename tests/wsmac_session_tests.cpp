// Session runner over ssh.exe (P2 B2), run against tests/fake_ssh.cpp only: ssh argv and options,
// Windows command-line quoting, -o injection, binary stdin, exit codes, the 255 probe and Ctrl+C.
#include "wsmac/cli.hpp"

#include "wsm/guest_ssh.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "shell32.lib")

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

const fs::path kLog = fs::temp_directory_path() / ("wsmac-session-" + std::to_string(GetCurrentProcessId()) + ".log");

std::string read_log() {
    std::ifstream f(kLog, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::vector<std::wstring> split_like_windows(const std::wstring& line) {
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(line.c_str(), &n);
    std::vector<std::wstring> out(a, a + n);
    LocalFree(a);
    return out;
}

// A stdin pipe already holding bytes, write end closed: the child reads them, then EOF.
HANDLE stdin_with(const std::string& bytes) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE r = nullptr, w = nullptr;
    CreatePipe(&r, &w, &sa, 0);
    SetHandleInformation(w, HANDLE_FLAG_INHERIT, 0);
    DWORD done = 0;
    WriteFile(w, bytes.data(), static_cast<DWORD>(bytes.size()), &done, nullptr);
    CloseHandle(w);
    return r;
}

int session(const GuestSsh& g, const std::string& remote, const std::string& id, const std::string& in, const char* rc,
            std::string* err_text = nullptr, const std::function<bool()>& guest_running = {}) {
    _putenv_s("WSMAC_FAKE_SSH_RC", rc);
    HANDLE r = stdin_with(in);
    std::ostringstream captured;
    auto* old = std::cerr.rdbuf(captured.rdbuf());
    const int code = wsmac::run_session(g, Mode::Pipe, remote, id, {r, GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)},
                                        guest_running);
    std::cerr.rdbuf(old);
    CloseHandle(r);
    if (err_text) *err_text = captured.str();
    return code;
}

bool wait_for(const std::string& part, int ms) {
    for (int i = 0; i < ms / 20; ++i) {
        if (read_log().find(part) != std::string::npos) return true;
        Sleep(20);
    }
    return false;
}

} // namespace

static int run() {
    CHECK(wsmac::choose_mode(true, true) == Mode::Pty);
    CHECK(wsmac::choose_mode(true, false) == Mode::Pipe);
    CHECK(wsmac::choose_mode(false, true) == Mode::Pipe);
    CHECK(wsmac::choose_mode(false, false) == Mode::Pipe);

    // Windows command-line quoting round-trips through CommandLineToArgvW.
    const std::vector<std::wstring> tricky = {L"C:\\Program Files\\x\\ssh.exe", L"plain", L"", L"sp ace", L"a\"b",
                                              L"c:\\x\\", L"two\\\\", L"\\\"", L"tab\there", L"\u00fc \u00e4"};
    CHECK(split_like_windows(wsm::runtime::windows_command_line(tricky)) == tricky);

    // Options: key, port, batch mode, and the pinned host key under the P1 alias.
    GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id_ed25519", L"C:\\Some Dir\\known_hosts", 2322};
    const auto opts = wsm::runtime::guest_ssh_options(g);
    const auto has = [&](const std::wstring& o) { return std::find(opts.begin(), opts.end(), o) != opts.end(); };
    CHECK(has(L"BatchMode=yes") && has(L"IdentitiesOnly=yes") && has(L"StrictHostKeyChecking=accept-new"));
    CHECK(has(L"HostKeyAlias=wsmac-guest") && has(L"UserKnownHostsFile=\"C:\\Some Dir\\known_hosts\""));
    CHECK(has(L"C:\\keys\\id_ed25519") && has(L"2322") && has(L"ConnectTimeout=10"));
    for (const auto& o : opts) CHECK(o.find(L"=no") == std::wstring::npos && o.find(L"NUL") == std::wstring::npos);
    {   // L5: ssh expands %-tokens in these paths; a literal % goes as %%.
        const GuestSsh pct{WSMAC_FAKE_SSH, L"C:\\100%\\id", L"C:\\a%d\\known_hosts", 2322};
        const auto po = wsm::runtime::guest_ssh_options(pct);
        CHECK(std::find(po.begin(), po.end(), L"C:\\100%%\\id") != po.end());
        CHECK(std::find(po.begin(), po.end(), L"UserKnownHostsFile=\"C:\\a%%d\\known_hosts\"") != po.end());
    }

    const auto troot = fs::temp_directory_path() / ("wsmac-session-root-" + std::to_string(GetCurrentProcessId()));
    const auto from_root = wsm::runtime::guest_ssh_for_root(troot.string());
    CHECK(from_root.known_hosts == troot / "runtime" / "config" / "guest" / "known_hosts");
    CHECK(from_root.port == 2322 && from_root.key.empty());
    std::error_code ec;
    fs::remove_all(troot, ec);

    // argv shape: -T or -tt, options, "--", the destination, then the remote command last and whole.
    const std::string kId = "0123456789abcdef";
    const std::string inject = wsmac::build_remote_command({kId, "~", {}, {}, false, {"-oProxyCommand=calc", "x"}});
    const auto pipe_argv = wsmac::session_argv(g, Mode::Pipe, inject);
    CHECK(pipe_argv.front() == g.ssh_exe.wstring() && pipe_argv.back() == widen(inject));
    CHECK(std::find(pipe_argv.begin(), pipe_argv.end(), L"-T") != pipe_argv.end());
    CHECK(std::find(pipe_argv.begin(), pipe_argv.end(), L"-tt") == pipe_argv.end());
    CHECK(pipe_argv[pipe_argv.size() - 3] == L"--" && pipe_argv[pipe_argv.size() - 2] == L"wsm@127.0.0.1");
    for (size_t i = 0; i + 1 < pipe_argv.size(); ++i) CHECK(pipe_argv[i].find(L"ProxyCommand") == std::wstring::npos);
    const auto pty_argv = wsmac::session_argv(g, Mode::Pty, inject);
    CHECK(std::find(pty_argv.begin(), pty_argv.end(), L"-tt") != pty_argv.end());

    // Against the fake: the remote command arrives byte for byte, stdin is binary-clean.
    _putenv_s("WSMAC_FAKE_SSH_LOG", kLog.string().c_str());
    _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "0");
    fs::remove(kLog, ec);
    const std::string remote = "echo \"q\" a\\b \\\"x\\\" \xc3\xbc end\\";
    CHECK(session(g, remote, kId, std::string("\x00\xff\r\n", 4), "0") == 0);
    const std::string log = read_log();
    CHECK(log.find("arg:" + remote + "\n") != std::string::npos);
    CHECK(log.find(std::string("--stdin--\n\x00\xff\r\n--end--\n", 22)) != std::string::npos);
    _putenv_s("WSMAC_FAKE_SSH_PROBE_RC", "0");   // a reachable guest: its exit codes come back as they are
    for (const char* rc : {"1", "127", "130"}) CHECK(session(g, "x", kId, "", rc) == std::atoi(rc));
    _putenv_s("WSMAC_FAKE_SSH_PROBE_RC", "");

    // L3: ssh.exe inherits its three std handles only, not other inheritable handles of wsmac.
    {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        const std::string name = "Local\\wsmac-session-probe-" + std::to_string(GetCurrentProcessId());
        HANDLE stray = CreateEventA(&sa, TRUE, FALSE, name.c_str());
        CHECK(stray != nullptr);
        _putenv_s("WSMAC_FAKE_SSH_PROBE_NAME", name.c_str());
        _putenv_s("WSMAC_FAKE_SSH_PROBE_HANDLE", std::to_string(reinterpret_cast<uintptr_t>(stray)).c_str());
        fs::remove(kLog, ec);
        CHECK(session(g, "x", kId, "", "0") == 0);
        _putenv_s("WSMAC_FAKE_SSH_PROBE_HANDLE", "");
        _putenv_s("WSMAC_FAKE_SSH_PROBE_NAME", "");
        CloseHandle(stray);
        CHECK(read_log().find("probe:closed\n") != std::string::npos);
    }
    {   // The probe itself: a child that does inherit the event says "probe:open".
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        const std::string name = "Local\\wsmac-session-probe2-" + std::to_string(GetCurrentProcessId());
        HANDLE ev = CreateEventA(&sa, TRUE, FALSE, name.c_str());
        CHECK(ev != nullptr);
        _putenv_s("WSMAC_FAKE_SSH_PROBE_NAME", name.c_str());
        _putenv_s("WSMAC_FAKE_SSH_PROBE_HANDLE", std::to_string(reinterpret_cast<uintptr_t>(ev)).c_str());
        fs::remove(kLog, ec);
        std::string cmd = std::string("\"") + WSMAC_FAKE_SSH + "\" -n probe";
        STARTUPINFOA si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        const bool started = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
        if (started) {
            WaitForSingleObject(pi.hProcess, 30000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        _putenv_s("WSMAC_FAKE_SSH_PROBE_HANDLE", "");
        _putenv_s("WSMAC_FAKE_SSH_PROBE_NAME", "");
        CloseHandle(ev);
        CHECK(started && read_log().find("probe:open\n") != std::string::npos);
    }

    // 255 with an unreachable guest: the probe (ssh -n ... true) also fails, and the CLI says why.
    fs::remove(kLog, ec);
    std::string err;
    CHECK(session(g, "x", kId, "", "255", &err) == 255);
    CHECK(err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    CHECK(read_log().find("arg:-n\n") != std::string::npos && read_log().find("arg:true\n") != std::string::npos);

    // L-230: Windows OpenSSH exits 127 when the guest side dies by a signal (a guest shutdown kills
    // the wrapper). Unreachable afterwards: the message and 255. Reachable: 127 stays (command not found).
    _putenv_s("WSMAC_FAKE_SSH_PROBE_RC", "255");
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err) == 255);
    CHECK(err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    _putenv_s("WSMAC_FAKE_SSH_PROBE_RC", "0");
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err) == 127);
    CHECK(err.find("cannot reach") == std::string::npos);
    // L-230 rest: during a macOS shutdown sshd still answers the probe; wsmacd's view decides. Asked
    // only for 255 and 127, and only after the probe passed.
    int asked = 0;
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err, [&] { ++asked; return false; }) == 255);
    CHECK(asked == 1 && err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    err.clear();
    CHECK(session(g, "x", kId, "", "127", &err, [&] { ++asked; return true; }) == 127);
    CHECK(asked == 2 && err.find("cannot reach") == std::string::npos);
    CHECK(session(g, "x", kId, "", "1", nullptr, [&] { ++asked; return false; }) == 1 && asked == 2);
    // B-2 T2: a session cut by a real guest shutdown ends with ssh's exit code -1 (0xFFFFFFFF),
    // which Git Bash shows as 127; no remote command can exit with it, so it is checked like 255.
    err.clear();
    CHECK(session(g, "x", kId, "", "-1", &err, [&] { ++asked; return false; }) == 255);
    CHECK(asked == 3 && err.find("cannot reach the macOS guest on 127.0.0.1:2322") != std::string::npos);
    _putenv_s("WSMAC_FAKE_SSH_PROBE_RC", "");

    // Ctrl+C in pipe mode: SIGINT to the run's process group, then SIGTERM, then ssh is killed.
    fs::remove(kLog, ec);
    _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "20000");
    _putenv_s("WSMAC_FAKE_SSH_RC", "0");
    std::atomic<int> code{-1};
    HANDLE in = stdin_with("");
    std::thread t([&] { code = wsmac::run_session(g, Mode::Pipe, "sleep 100", kId, {in, GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)}); });
    CHECK(wait_for("arg:sleep 100\n", 5000));
    wsmac::interrupt_session();
    CHECK(wait_for("arg:" + wsmac::stop_command(kId, 2) + "\n", 5000));
    wsmac::interrupt_session();
    CHECK(wait_for("arg:" + wsmac::stop_command(kId, 15) + "\n", 5000));
    const auto t0 = std::chrono::steady_clock::now();
    wsmac::interrupt_session();
    t.join();
    CloseHandle(in);
    CHECK(code == 130 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
    wsmac::interrupt_session();   // no session: must be harmless
    fs::remove(kLog, ec);
    return 0;
}

// Child mode: a stand-in wsmac.exe that runs one pipe session and is then killed by the parent.
static int child_session() {
    GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id_ed25519", L"C:\\kh", 2322};
    HANDLE in = stdin_with("");
    return wsmac::run_session(g, Mode::Pipe, "sleep 100", "00000000000000aa", {in, GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)});
}

// A hard-killed wsmac.exe must not leave ssh.exe running (job object, kill on close).
static int run_kill_parent() {
    std::error_code ec;
    fs::remove(kLog, ec);
    _putenv_s("WSMAC_FAKE_SSH_LOG", kLog.string().c_str());
    _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "20000");
    _putenv_s("WSMAC_FAKE_SSH_RC", "0");
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(self) + L"\" --child";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
    CloseHandle(pi.hThread);
    CHECK(wait_for("arg:sleep 100\n", 10000));
    const std::string log = read_log();
    const auto at = log.find("pid:");
    CHECK(at != std::string::npos);
    const DWORD ssh_pid = static_cast<DWORD>(std::stoul(log.substr(at + 4)));
    HANDLE ssh = OpenProcess(SYNCHRONIZE, FALSE, ssh_pid);
    CHECK(ssh != nullptr);
    TerminateProcess(pi.hProcess, 9);
    CloseHandle(pi.hProcess);
    const DWORD gone = WaitForSingleObject(ssh, 5000);
    if (gone != WAIT_OBJECT_0) TerminateProcess(ssh, 1);   // do not leak the fake
    CloseHandle(ssh);
    fs::remove(kLog, ec);
    CHECK(gone == WAIT_OBJECT_0);
    return 0;
}

// Child mode on its own hidden console: a real Ctrl+C reaches every process on that console. In
// pipe mode ssh.exe must not get it (M2): wsmac's handler signals the guest instead, so the
// fake ssh sleeps on and exits 0. Returns ssh's exit code.
static int child_ctrl_c() {
    GuestSsh g{WSMAC_FAKE_SSH, L"C:\\keys\\id_ed25519", L"C:\\kh", 2322};
    HANDLE in = stdin_with("");
    // L-227: start as a Git Bash child does, with "ignore Ctrl+C" inherited; run_session clears it.
    SetConsoleCtrlHandler(nullptr, TRUE);
    std::thread t([] {
        const fs::path log = std::getenv("WSMAC_FAKE_SSH_LOG");   // the parent's log, not this pid's
        for (int i = 0; i < 500; ++i, Sleep(20)) {
            std::ifstream f(log, std::ios::binary);
            if (std::string(std::istreambuf_iterator<char>(f), {}).find("arg:sleep 3\n") == std::string::npos) continue;
            GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
            return;
        }
    });
    const int code = wsmac::run_session(g, Mode::Pipe, "sleep 3", "00000000000000bb", {in, GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)});
    t.join();
    return code;
}

static int run_ctrl_c() {
    std::error_code ec;
    fs::remove(kLog, ec);
    _putenv_s("WSMAC_FAKE_SSH_LOG", kLog.string().c_str());
    _putenv_s("WSMAC_FAKE_SSH_SLEEP_MS", "3000");
    _putenv_s("WSMAC_FAKE_SSH_RC", "0");
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(self) + L"\" --child-ctrl-c";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi));
    CloseHandle(pi.hThread);
    const DWORD waited = WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (waited != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    const std::string log = read_log();
    const bool interrupted = log.find("arg:" + wsmac::stop_command("00000000000000bb", 2) + "\n") != std::string::npos;
    fs::remove(kLog, ec);
    if (code != 0 || !interrupted) std::cerr << "ssh exit code after Ctrl+C: " << code << "; fake ssh log:\n" << log;
    CHECK(waited == WAIT_OBJECT_0 && code == 0 && interrupted);
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--child") return child_session();
    if (argc > 1 && std::string(argv[1]) == "--child-ctrl-c") return child_ctrl_c();
    int rc = run();
    if (rc == 0) rc = run_kill_parent();
    if (rc == 0) rc = run_ctrl_c();
    if (rc == 0) std::cout << "wsmac_session_tests passed\n";
    return rc;
}
