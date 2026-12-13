// SSH to the guest: hardened system OpenSSH, pinned host key (TD-12), fixed tool paths (TD-33),
// the 0600 guest key, guest_exec and its first-connection squat check, and the port probe.
#include "wsm/guest_ssh.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

static std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& a : v) s += (s.empty() ? "" : " ") + a;
    return s;
}
static std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}
// "arg:" lines of the fake's log after argv[0].
static std::vector<std::string> logged_args(const std::string& log) {
    std::vector<std::string> args;
    std::istringstream in(log);
    for (std::string line; std::getline(in, line);)
        if (line.rfind("arg:", 0) == 0) args.push_back(line.substr(4));
    if (!args.empty()) args.erase(args.begin());
    return args;
}
// A listener on 127.0.0.1:<ephemeral>; returns the fd and sets port. reuse: SO_REUSEADDR, as
// libslirp's hostfwd listener sets it (Linux reuses a TIME_WAIT port only when both sides set it).
static int listen_loopback(int& port, bool reuse = false) {
    const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    if (reuse) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    if (s < 0 || bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 4) != 0 ||
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) != 0) return -1;
    port = ntohs(a.sin_port);
    return s;
}

static int run(const fs::path& base) {
    const std::string root = base.string();
    constexpr auto npos = std::string::npos;

    // Trust options: pinned under the alias, never "accept anything".
    const fs::path kh = base / "with space" / "known_hosts";
    const std::string t = join(ssh_trust_args(kh, false));
    CHECK(t.find("-o StrictHostKeyChecking=accept-new") != npos && t.find("-o HostKeyAlias=quince-guest") != npos);
    CHECK(t.find("-o UserKnownHostsFile=\"" + kh.string() + "\"") != npos);
    CHECK(t.find("HashKnownHosts=no") != npos && t.find("GlobalKnownHostsFile=/dev/null") != npos);
    CHECK(t.find("StrictHostKeyChecking=no") == npos && t.find("UserKnownHostsFile=/dev/null") == npos);
    CHECK(join(ssh_trust_args(kh, true)).find("StrictHostKeyChecking=yes") != npos);

    CHECK(guest_known_hosts(root) == base / "runtime" / "config" / "guest" / "known_hosts");
    fs::create_directories(guest_known_hosts(root).parent_path());
    { std::ofstream(guest_known_hosts(root)) << "quince-guest ssh-ed25519 AAAA\n"; }
    forget_guest_host_key(root);
    CHECK(!fs::exists(guest_known_hosts(root)));
    forget_guest_host_key(root);   // nothing to forget: no error

    // TD-33: tools come from /usr/bin, never from PATH.
    const fs::path evil = base / "evil";
    fs::create_directories(evil);
    { std::ofstream(evil / "ssh") << "#!/bin/sh\n"; }
    fs::permissions(evil / "ssh", fs::perms::owner_all);
    const std::string saved_path = std::getenv("PATH") ? std::getenv("PATH") : "";
    setenv("PATH", evil.c_str(), 1);
    CHECK(ssh_tool_directories() == std::vector<fs::path>{"/usr/bin"});
    CHECK(find_ssh_tool("ssh", ssh_tool_directories()).parent_path() != evil);
    setenv("PATH", saved_path.c_str(), 1);
    CHECK(system_tool("tar") == "/usr/bin/tar");
    const auto seven = seven_zip_exe();
    CHECK(seven.empty() || seven == "/usr/bin/7z" || seven == "/usr/bin/7zz");
    CHECK(std::string(ssh_tools_missing_message()).find("sudo apt install openssh-client") != npos);

    // Options: -F /dev/null first, every hardening option after -o, no tty flag.
    GuestSsh g{WSMAC_FAKE_SSH, base / "key" / "id_ed25519", guest_known_hosts(root), 2422, base / "no-qemu"};
    const auto opts = guest_ssh_options(g);
    CHECK(opts.size() > 2 && opts[0] == "-F" && opts[1] == "/dev/null");
    for (const char* o : {"ForwardAgent=no", "ForwardX11=no", "IdentityAgent=none", "ControlPath=none",
                          "PermitLocalCommand=no", "ServerAliveInterval=10", "ServerAliveCountMax=3",
                          "BatchMode=yes", "IdentitiesOnly=yes", "HostKeyAlias=quince-guest"}) {
        const auto it = std::find(opts.begin(), opts.end(), o);
        CHECK(it != opts.end() && it != opts.begin() && *(it - 1) == "-o");
    }
    CHECK(std::find(opts.begin(), opts.end(), "-T") == opts.end() && std::find(opts.begin(), opts.end(), "-t") == opts.end());
    CHECK(join(opts).find("-i " + g.key.string() + " -p 2422") != npos);

    // guest_exec through the fake, with a poisoned ~/.ssh/config that -F /dev/null keeps out.
    fs::create_directories(base / "home" / ".ssh");
    { std::ofstream(base / "home" / ".ssh" / "config") << "Host *\n ProxyCommand /bin/false\n"; }
    setenv("HOME", (base / "home").c_str(), 1);
    const fs::path log = base / "fake-ssh.log";
    setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
    setenv("WSMAC_FAKE_SSH_RC", "7", 1);
    setenv("WSMAC_FAKE_SSH_STDOUT", "hello", 1);
    { std::ofstream(guest_known_hosts(root)) << "quince-guest ssh-ed25519 AAAA\n"; }   // pinned: no squat check
    std::string out;
    CHECK(guest_exec(g, "uname -a", 10000, &out) == 7);
    CHECK(out == "hello");
    auto args = logged_args(slurp(log));
    CHECK(args.size() > 4 && args[0] == "-T" && args[1] == "-n" && args[2] == "-F" && args[3] == "/dev/null");
    CHECK(args.size() >= 3 && args[args.size() - 3] == "--" && args[args.size() - 2] == "wsm@127.0.0.1" && args.back() == "uname -a");

    // guest_exec_n_flag: stdin text drops -n and reaches the remote command's stdin.
    fs::remove(log);
    const std::string x = "x";
    CHECK(guest_exec(g, "/bin/sh -s", 10000, nullptr, &x) == 7);
    const std::string with_stdin = slurp(log);
    args = logged_args(with_stdin);
    CHECK(std::find(args.begin(), args.end(), "-n") == args.end() && args[0] == "-T");
    CHECK(with_stdin.find("--stdin--\nx--end--") != npos);

    // Passwordless sudo off: the stored password goes first on stdin, never in argv, and the remote
    // command reads it before anything else; a command that had no stdin gets the line alone (no -n).
    g.sudo_password = "pw secret";
    fs::remove(log);
    CHECK(guest_exec(g, "/bin/sh -s", 10000, nullptr, &x) == 7);
    const std::string wrapped = slurp(log);
    args = logged_args(wrapped);
    CHECK(wrapped.find("--stdin--\n#pw secret\nx--end--") != npos);
    CHECK(args.back().rfind("IFS= read -r QUINCE_SUDO_PW; ", 0) == 0 && args.back().size() > 10 &&
          args.back().compare(args.back().size() - 10, 10, "/bin/sh -s") == 0);
    CHECK(args.back().find("PATH=/usr/local/wsmac/sudo:$PATH") != npos);
    for (const auto& a : args) CHECK(a.find("secret") == npos);
    fs::remove(log);
    CHECK(guest_exec(g, "true", 10000) == 7);
    const std::string no_stdin = slurp(log);
    args = logged_args(no_stdin);
    CHECK(std::find(args.begin(), args.end(), "-n") == args.end() && no_stdin.find("--stdin--\n#pw secret\n--end--") != npos);
    CHECK(guest_sudo_wrap(g, "true") == args.back());
    g.sudo_password.clear();
    CHECK(guest_sudo_wrap(g, "true") == "true");
    // guest_ssh_for_root loads the password only with the switch off or the marker: on (the default) sends nothing.
    setenv("XDG_CONFIG_HOME", (base / "xdg").c_str(), 1);
    const fs::path pw_file = sudo_password_marker(root).parent_path() / "password";
    fs::create_directories(pw_file.parent_path());
    { std::ofstream(pw_file) << "pw secret"; }
    fs::permissions(pw_file, fs::perms::owner_read | fs::perms::owner_write);
    CHECK(guest_ssh_for_root(root).sudo_password.empty());
    fs::create_directories(wsmac_config_path().parent_path());
    { std::ofstream(wsmac_config_path()) << "[user]\npasswordlessSudo = false\n"; }
    CHECK(guest_ssh_for_root(root).sudo_password == "pw secret");
    fs::remove(wsmac_config_path());
    { std::ofstream(sudo_password_marker(root)).flush(); }
    CHECK(guest_ssh_for_root(root).sudo_password == "pw secret");
    fs::remove(sudo_password_marker(root));
    CHECK(guest_ssh_for_root(root).sudo_password.empty());
    unsetenv("XDG_CONFIG_HOME");

    // A guest that exits 0 without reading all its stdin gives -1: a truncated script failed.
    setenv("WSMAC_FAKE_SSH_SKIP_STDIN", "1", 1);
    setenv("WSMAC_FAKE_SSH_RC", "0", 1);
    const std::string big(4 << 20, 'y');   // far past the pipe buffer
    CHECK(guest_exec(g, "/bin/sh -s", 10000, nullptr, &big) == -1);
    unsetenv("WSMAC_FAKE_SSH_SKIP_STDIN");
    setenv("WSMAC_FAKE_SSH_RC", "7", 1);

    // A timeout kills the ssh and gives -1 (the fake sleeps only without -n).
    setenv("WSMAC_FAKE_SSH_SLEEP_MS", "5000", 1);
    CHECK(guest_exec(g, "sleep", 300, nullptr, &x) == -1);
    unsetenv("WSMAC_FAKE_SSH_SLEEP_MS");

    // Squat check: no pinned key yet, so the port's listener must be Quince's QEMU.
    forget_guest_host_key(root);
    int port = 0;
    const int lfd = listen_loopback(port);
    CHECK(lfd >= 0);
    g.port = port;
    fs::remove(log);
    g.qemu_exe = WSMAC_FAKE_SSH;   // a listener that is not this "QEMU"
    CHECK(guest_exec(g, "true", 10000) == -1);
    CHECK(!fs::exists(log));
    g.qemu_exe = fs::read_symlink("/proc/self/exe");   // this process listens: it plays QEMU
    CHECK(guest_exec(g, "true", 10000) == 7);
    CHECK(fs::exists(log));
    close(lfd);
    fs::remove(log);
    CHECK(guest_exec(g, "true", 10000) == -1);   // nothing listens
    CHECK(!fs::exists(log));

    // The guest key is used in place, tightened to 0600.
    const fs::path key = base / "runtime" / "config" / "guest" / "id_ed25519";
    { std::ofstream(key) << "not a real key\n"; }
    fs::permissions(key, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read);
    CHECK(ssh_private_key_path(root) == key.string());
    struct stat st{};
    CHECK(stat(key.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(guest_ssh_for_root(root).qemu_exe == runtime_qemu_executable(root));

    // tcp_port_free: busy while listened on, free again once a served connection closed (TIME_WAIT).
    int p = 0;
    const int srv = listen_loopback(p, true);
    CHECK(srv >= 0 && !tcp_port_free(p));
    const int cli = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(p));
    CHECK(connect(cli, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    const int conn = accept(srv, nullptr, nullptr);
    CHECK(conn >= 0);
    close(conn);   // the server side closes first, so its port sits in TIME_WAIT
    close(cli);
    close(srv);
    CHECK(tcp_port_free(p));
    return 0;
}

int main() {
    const auto base = fs::temp_directory_path() / ("wsmac-ssh-tests-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const int rc = run(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_ssh_tests passed\n";
    return rc;
}
