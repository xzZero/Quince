// quince --integrate (P2 F2) on files under $TMPDIR only: the ssh config Include block, the
// Quince-owned ssh config, the .desktop launcher, with --remove giving back the original bytes;
// and the --ssh-proxy relay against local servers on ephemeral ports. The real ~/.ssh and
// ~/.local/share/applications are never touched.
#include "wsm/shell_integration.hpp"
#include "wsmac/cli.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
void spit(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
size_t count(const std::string& s, const std::string& part) {
    size_t n = 0;
    for (size_t at = s.find(part); at != std::string::npos; at = s.find(part, at + 1)) ++n;
    return n;
}
unsigned mode_of(const fs::path& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0xffff;
}

} // namespace

static int quote_tests() {
    CHECK(wsmac::ssh_config_quote("/a b/$x`y'z%") == std::optional<std::string>("'/a b/$x`y'\\''z%%'"));
    CHECK(!wsmac::ssh_config_quote("/a\nb"));
    CHECK(!wsmac::ssh_config_quote("/a\"b"));
    // final review M5: the string escape (\\ -> \) runs before the quoting rule (\" -> "), so each needs both.
    CHECK(wsm::runtime::desktop_exec_quote("/a b/$x\"%") == R"("/a b/\\$x\\"%%")");
    CHECK(wsm::runtime::desktop_exec_quote("/a`b") == R"("/a\\`b")");
    CHECK(wsm::runtime::desktop_exec_quote("/a\\b") == R"("/a\\\\b")");   // string-level escape, then the quoting rule
    return 0;
}

static int integrate_tests(const fs::path& base) {
    wsmac::IntegratePaths p;
    p.ssh_config = base / "home" / ".ssh" / "config";
    p.include_file = base / "config" / "quince" / "ssh_config";
    p.desktop_file = base / "data" / "applications" / "quince-shell.desktop";
    p.exe = base / "opt dir" / "bin" / "quince";
    p.key = base / "root" / "id_ed25519";
    p.known_hosts = base / "root" / "known_hosts";
    std::ostringstream err;
    const std::string inc_line = "Include \"" + p.include_file.string() + "\"";

    // No ~/.ssh: the dir is created 0700 and the file 0600; --remove deletes the file again.
    CHECK(wsmac::integrate(p, err));
    CHECK(mode_of(p.ssh_config.parent_path()) == 0700 && mode_of(p.ssh_config) == 0600);
    CHECK(slurp(p.ssh_config) == "# >>> quince >>>\n" + inc_line + "\n# <<< quince <<<\n");
    CHECK(mode_of(p.include_file) == 0600 && mode_of(p.include_file.parent_path()) == 0700);
    const std::string inc = slurp(p.include_file);
    CHECK(inc == "Host quince-guest\n"
                 "    HostName quince-guest\n"
                 "    User wsm\n"
                 "    ProxyCommand '" + p.exe.string() + "' --ssh-proxy\n"
                 "    IdentityFile \"" + p.key.string() + "\"\n"
                 "    IdentitiesOnly yes\n"
                 "    StrictHostKeyChecking yes\n"
                 "    UserKnownHostsFile \"" + p.known_hosts.string() + "\"\n"
                 "    HostKeyAlias quince-guest\n"
                 "    ForwardAgent no\n"
                 "    ForwardX11 no\n");
    const std::string desk = slurp(p.desktop_file);
    CHECK(desk == "[Desktop Entry]\nType=Application\nName=Quince (macOS shell)\nExec=\"" + p.exe.string() +
                  "\"\nTerminal=true\nIcon=utilities-terminal\nCategories=System;TerminalEmulator;\n");
    CHECK(wsmac::integrate_remove(p, err) && !fs::exists(p.ssh_config) && !fs::exists(p.include_file) && !fs::exists(p.desktop_file));
    for (const auto& e : fs::directory_iterator(p.ssh_config.parent_path())) {
        std::cerr << "left behind: " << e.path().string() << "\n";
        return 1;
    }

    // An existing CRLF config with another host: kept byte for byte, one block after two runs.
    const std::string original = "Host other\r\n    HostName example.org\r\n    User me\r\n";
    spit(p.ssh_config, original);
    ::chmod(p.ssh_config.c_str(), 0644);
    CHECK(wsmac::integrate(p, err));
    CHECK(wsmac::integrate(p, err));
    std::string cfg = slurp(p.ssh_config);
    CHECK(cfg == "# >>> quince >>>\r\n" + inc_line + "\r\n# <<< quince <<<\r\n" + original);
    CHECK(mode_of(p.ssh_config) == 0644);                                   // the user's mode is kept
    const fs::path backup = p.ssh_config.string() + ".quince-backup";
    CHECK(slurp(backup) == original && mode_of(backup) == 0600);
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == original && !fs::exists(backup));
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == original);   // twice: harmless

    // No final newline: --remove gives back the exact bytes.
    const std::string bare = "User me";
    spit(p.ssh_config, bare);
    CHECK(wsmac::integrate(p, err) && count(slurp(p.ssh_config), "# >>> quince >>>") == 1);
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == bare);
    // No final newline before a Host block: kept as is.
    const std::string bare_host = "Host a\n    User b";
    spit(p.ssh_config, bare_host);
    CHECK(wsmac::integrate(p, err) && slurp(p.ssh_config).ends_with(bare_host));
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == bare_host);
    // Edited by hand after integrate: --remove keeps the edits and drops only the block.
    CHECK(wsmac::integrate(p, err));
    { std::ofstream(p.ssh_config, std::ios::binary | std::ios::app) << "\nHost mine\n"; }
    CHECK(wsmac::integrate_remove(p, err));
    cfg = slurp(p.ssh_config);
    CHECK(cfg.find("Host mine\n") != std::string::npos && cfg.find("quince") == std::string::npos && cfg.rfind("Host a", 0) == 0);

    // Ruling: the block goes at the very top, before global options too, so a global
    // StrictHostKeyChecking no or User cannot weaken quince-guest (ssh takes the first value).
    const std::string star = "ServerAliveInterval 5\nInclude conf.d/*\nHost *\n    StrictHostKeyChecking no\n";
    spit(p.ssh_config, star);
    CHECK(wsmac::integrate(p, err));
    CHECK(slurp(p.ssh_config) == "# >>> quince >>>\n" + inc_line + "\n# <<< quince <<<\n" + star);
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == star);
    const std::string globals = "StrictHostKeyChecking no\nUser x\nHost other\n    HostName example.org\n";
    spit(p.ssh_config, globals);
    CHECK(wsmac::integrate(p, err) && wsmac::integrate(p, err));   // twice: still one block, still first
    cfg = slurp(p.ssh_config);
    CHECK(cfg.rfind("# >>> quince >>>\n" + inc_line + "\n# <<< quince <<<\nStrictHostKeyChecking no\n", 0) == 0);
    CHECK(count(cfg, "# >>> quince >>>") == 1 && cfg.ends_with(globals));
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == globals);

    // L10: a marker that is not at the start of a line is not Quince's block.
    const std::string quoted = "# see '# >>> quince >>>' in the docs\nHost a\n";
    spit(p.ssh_config, quoted);
    CHECK(wsmac::integrate(p, err) && count(slurp(p.ssh_config), "# >>> quince >>>\n") == 1 && slurp(p.ssh_config).rfind("# >>> quince >>>\n", 0) == 0);
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == quoted);

    // L5: % in a path is written as %% (ssh expands %-tokens there).
    auto pct = p;
    pct.key = base / "100%" / "id";
    CHECK(wsmac::integrate(pct, err) && slurp(p.include_file).find("IdentityFile \"" + (base / "100%%" / "id").string() + "\"") != std::string::npos);
    CHECK(wsmac::integrate_remove(pct, err) && slurp(p.ssh_config) == quoted);

    // F-20: other instances get "Host quince-guest-<name>" with their own key, pin and proxy name.
    auto multi = p;
    multi.hosts = {{"sonoma-t", base / "sonoma" / "id_ed25519", base / "sonoma" / "known_hosts"}};
    CHECK(wsmac::integrate(multi, err));
    const std::string minc = slurp(p.include_file);
    const std::string son = minc.substr(minc.find("Host quince-guest-sonoma-t\n"));
    CHECK(minc.rfind("Host quince-guest\n", 0) == 0);
    CHECK(son.find("ProxyCommand '" + p.exe.string() + "' --ssh-proxy sonoma-t\n") != std::string::npos);
    CHECK(son.find("IdentityFile \"" + (base / "sonoma" / "id_ed25519").string() + "\"") != std::string::npos);
    CHECK(son.find("StrictHostKeyChecking yes\n") != std::string::npos && son.find("HostKeyAlias quince-guest\n") != std::string::npos);
    CHECK(wsmac::integrate_remove(multi, err) && slurp(p.ssh_config) == quoted);

    // A path ssh cannot quote: refused with a message, nothing written.
    auto nl = p;
    nl.exe = base / "bad\ndir" / "quince";
    std::ostringstream nl_err;
    CHECK(!wsmac::integrate(nl, nl_err) && !nl_err.str().empty());
    CHECK(slurp(p.ssh_config) == quoted && !fs::exists(p.include_file) && !fs::exists(backup));
    auto dq = p;
    dq.known_hosts = base / "a\"b";
    CHECK(!wsmac::integrate(dq, nl_err) && slurp(p.ssh_config) == quoted);
    // S1 (F2 minor): ssh expands ${VAR} and reads a backslash in these values, and globs the
    // Include path: refused, nothing written.
    std::vector<wsmac::IntegratePaths> bads(6, p);
    bads[0].key = base / "${HOME}" / "id";
    bads[1].known_hosts = base / "a\\b";
    bads[2].include_file = base / "conf*" / "ssh_config";
    bads[3].include_file = base / "c?nf" / "ssh_config";
    bads[4].include_file = base / "[c]onf" / "ssh_config";
    bads[5].exe = base / "${x}" / "quince";
    for (const auto& bad : bads) {
        std::ostringstream bad_err;
        CHECK(!wsmac::integrate(bad, bad_err) && !bad_err.str().empty());
        CHECK(slurp(p.ssh_config) == quoted && !fs::exists(bad.include_file) && !fs::exists(p.include_file) && !fs::exists(backup));
    }
    CHECK(!wsmac::ssh_config_quote("/a\\b") && !wsmac::ssh_config_quote("/a${b}"));

    // L4: no key, nothing written.
    auto nokey = p;
    nokey.key.clear();
    CHECK(!wsmac::integrate(nokey, err) && slurp(p.ssh_config) == quoted && !fs::exists(p.include_file));

    // Review Focus 5: a symlinked config stays a link; its target gets the block, and --remove
    // gives the target back.
    const fs::path real = base / "dotfiles" / "config";
    spit(real, original);
    fs::remove(p.ssh_config);
    fs::create_symlink(real, p.ssh_config);
    CHECK(wsmac::integrate(p, err));
    CHECK(fs::is_symlink(p.ssh_config) && fs::read_symlink(p.ssh_config) == real);
    CHECK(slurp(real).rfind("# >>> quince >>>\r\n", 0) == 0 && slurp(real).ends_with(original));
    CHECK(wsmac::integrate_remove(p, err) && fs::is_symlink(p.ssh_config) && slurp(real) == original);
    // A dangling link or a link to something that is not a file: refused, nothing changed.
    fs::remove(p.ssh_config);
    fs::create_symlink(base / "nowhere", p.ssh_config);
    std::ostringstream link_err;
    CHECK(!wsmac::integrate(p, link_err) && !link_err.str().empty() && !fs::exists(base / "nowhere"));
    fs::remove(p.ssh_config);
    fs::create_symlink(base / "dotfiles", p.ssh_config);
    CHECK(!wsmac::integrate(p, link_err) && fs::is_symlink(p.ssh_config));
    fs::remove(p.ssh_config);

    // S1 (F2 minor): a start marker without an end marker: a warning, and one managed block on top.
    const std::string orphan = "# >>> quince >>>\nHost a\n";
    spit(p.ssh_config, orphan);
    std::ostringstream warn;
    CHECK(wsmac::integrate(p, warn) && warn.str().find("without") != std::string::npos);
    CHECK(slurp(p.ssh_config) == "# >>> quince >>>\n" + inc_line + "\n# <<< quince <<<\n" + orphan);
    CHECK(wsmac::integrate_remove(p, err) && slurp(p.ssh_config) == orphan);
    fs::remove(p.ssh_config);

    // S1 (F2 minor): no config at first (.quince-none), then ~/.ssh/config turned into a link:
    // --remove empties the link's target, it never deletes it.
    CHECK(wsmac::integrate(p, err) && fs::exists(p.ssh_config.string() + ".quince-none"));
    const fs::path linked = base / "dotfiles" / "linked";
    spit(linked, slurp(p.ssh_config));
    fs::remove(p.ssh_config);
    fs::create_symlink(linked, p.ssh_config);
    CHECK(wsmac::integrate_remove(p, err) && fs::is_symlink(p.ssh_config) && fs::exists(linked) && slurp(linked).empty());
    CHECK(!fs::exists(p.ssh_config.string() + ".quince-none"));
    fs::remove(p.ssh_config);

    // S1 (F2 minor): ~/.ssh cannot be made: nothing is written, Quince's own ssh config neither.
    if (::geteuid() != 0) {   // root writes anywhere
        auto ro = p;
        ro.ssh_config = base / "ro-home" / ".ssh" / "config";
        fs::create_directories(ro.ssh_config.parent_path().parent_path());
        ::chmod(ro.ssh_config.parent_path().parent_path().c_str(), 0555);
        std::ostringstream ro_err;
        const bool ro_ok = wsmac::integrate(ro, ro_err);
        ::chmod(ro.ssh_config.parent_path().parent_path().c_str(), 0755);
        CHECK(!ro_ok && !ro_err.str().empty() && !fs::exists(p.include_file) && !fs::exists(p.desktop_file));
    }
    return 0;
}

static int paths_tests(const fs::path& base) {
    std::ostringstream err;
    const std::string home = (base / "h").string();
    auto p = wsmac::integrate_paths(home, "", "", (base / "root").string(), base / "quince", err);
    CHECK(p && p->ssh_config == fs::path(home) / ".ssh" / "config");
    CHECK(p->include_file == fs::path(home) / ".config" / "quince" / "ssh_config");
    CHECK(p->desktop_file == fs::path(home) / ".local" / "share" / "applications" / "quince-shell.desktop");
    CHECK(p->exe == base / "quince" && p->key.empty() && p->hosts.empty());   // no setup: no key
    p = wsmac::integrate_paths(home, (base / "x").string(), (base / "y").string(), (base / "root").string(), base / "quince", err);
    CHECK(p && p->include_file == base / "x" / "quince" / "ssh_config" && p->desktop_file == base / "y" / "applications" / "quince-shell.desktop");
    p = wsmac::integrate_paths(home, "rel", "rel", (base / "root").string(), base / "quince", err);   // relative XDG: ignored
    CHECK(p && p->include_file == fs::path(home) / ".config" / "quince" / "ssh_config");
    std::ostringstream home_err;
    CHECK(!wsmac::integrate_paths("", "", "", (base / "root").string(), base / "quince", home_err) && !home_err.str().empty());

    // F-20: the default instance's key, plus every other set-up instance by name.
    const fs::path root = base / "root2";
    const fs::path def_guest = root / "runtime" / "config" / "guest";
    const fs::path son_guest = root / "runtime" / "config" / "instances" / "sonoma-t" / "guest";
    spit(def_guest / "id_ed25519", "k");
    spit(son_guest / "id_ed25519", "k");
    fs::create_directories(root / "runtime" / "config" / "instances" / "empty-1");   // not set up: no entry
    const auto q = wsmac::integrate_paths(home, "", "", root.string(), base / "quince", err);
    CHECK(q && q->key == def_guest / "id_ed25519" && q->known_hosts == def_guest / "known_hosts");
    CHECK(q->hosts.size() == 1 && q->hosts[0].instance == "sonoma-t" && q->hosts[0].key == son_guest / "id_ed25519" &&
          q->hosts[0].known_hosts == son_guest / "known_hosts");
    return 0;
}

namespace {
struct Listener {
    int fd = -1;
    uint16_t port = 0;
    Listener() {
        fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof a;
        if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 1) != 0 ||
            ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len) != 0) return;
        port = ntohs(a.sin_port);
    }
    ~Listener() { if (fd >= 0) ::close(fd); }
};
std::string read_all(int fd) {
    std::string got;
    char buf[65536];
    for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) > 0;) got.append(buf, static_cast<size_t>(n));
    return got;
}
void write_all(int fd, const std::string& s) {
    for (size_t done = 0; done < s.size();) {
        const ssize_t n = ::write(fd, s.data() + done, s.size() - done);
        if (n <= 0) return;
        done += static_cast<size_t>(n);
    }
}
} // namespace

static int relay_tests() {
    // 1 MiB through an echo server: the relay copies it in and the same 1 MiB back out.
    {
        Listener l;
        CHECK(l.port);
        std::thread echo([&l] {
            const int c = ::accept(l.fd, nullptr, nullptr);
            char buf[65536];
            for (ssize_t n; (n = ::recv(c, buf, sizeof buf, 0)) > 0;)
                for (ssize_t sent = 0; sent < n;) sent += ::send(c, buf + sent, static_cast<size_t>(n - sent), MSG_NOSIGNAL);
            ::close(c);
        });
        std::string payload(1u << 20, '\0');
        for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(i * 131 + 7);
        int in[2], out[2];
        CHECK(::pipe(in) == 0 && ::pipe(out) == 0);
        std::thread writer([&] { write_all(in[1], payload); ::close(in[1]); });
        std::string got;
        std::thread reader([&] { got = read_all(out[0]); });
        const int rc = wsmac::relay_ssh(in[0], out[1], l.port);
        ::close(out[1]);
        writer.join();
        reader.join();
        echo.join();
        ::close(in[0]);
        ::close(out[0]);
        CHECK(rc == 0 && got == payload);
    }
    // Half-close: the server answers only after it read EOF; the answer still arrives.
    {
        Listener l;
        CHECK(l.port);
        std::thread server([&l] {
            const int c = ::accept(l.fd, nullptr, nullptr);
            const std::string asked = read_all(c);
            const std::string reply = "got " + asked;
            ::send(c, reply.data(), reply.size(), MSG_NOSIGNAL);
            ::close(c);
        });
        int in[2], out[2];
        CHECK(::pipe(in) == 0 && ::pipe(out) == 0);
        write_all(in[1], "hello");
        ::close(in[1]);
        const int rc = wsmac::relay_ssh(in[0], out[1], l.port);
        ::close(out[1]);
        server.join();
        CHECK(rc == 0 && read_all(out[0]) == "got hello");
        ::close(in[0]);
        ::close(out[0]);
    }
    // L-231: the guest closes first while ssh keeps stdin open: the relay ends anyway.
    {
        Listener l;
        CHECK(l.port);
        std::thread server([&l] {
            const int c = ::accept(l.fd, nullptr, nullptr);
            ::send(c, "bye", 3, MSG_NOSIGNAL);
            ::close(c);
        });
        int in[2], out[2];
        CHECK(::pipe(in) == 0 && ::pipe(out) == 0);
        const int rc = wsmac::relay_ssh(in[0], out[1], l.port);   // in[1] stays open
        ::close(out[1]);
        server.join();
        CHECK(rc == 0 && read_all(out[0]) == "bye");
        for (int fd : {in[0], in[1], out[0]}) ::close(fd);
    }
    // Nothing listening: 255, as ssh would report, and nothing on out_fd.
    {
        uint16_t closed_port = 0;
        { Listener l; closed_port = l.port; }
        CHECK(closed_port);
        int in[2], out[2];
        CHECK(::pipe(in) == 0 && ::pipe(out) == 0);
        CHECK(wsmac::relay_ssh(in[0], out[1], closed_port) == 255);
        ::close(out[1]);
        CHECK(read_all(out[0]).empty());
        for (int fd : {in[0], in[1], out[0]}) ::close(fd);
    }
    return 0;
}

int main() {
    const char* tmp = std::getenv("TMPDIR");
    if (!tmp || !*tmp) { std::cerr << "TMPDIR must be set (CTest sandbox)\n"; return 1; }
    const fs::path base = fs::path(tmp) / ("quince-integrate-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    int rc = quote_tests();
    if (rc == 0) rc = integrate_tests(base);
    if (rc == 0) rc = paths_tests(base);
    fs::remove_all(base, ec);
    if (rc == 0) rc = relay_tests();
    if (rc == 0) std::cout << "wsmac_integrate_tests passed\n";
    return rc;
}
