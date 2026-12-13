// quince argument parsing (P2 A2): verbs, options before the command, "--", and usage errors.
#include "wsmac/cli.hpp"

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <pty.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsmac::Verb;
using Args = std::vector<std::string>;

static wsmac::ParseResult P(const Args& a) { return wsmac::parse_args(a); }
static bool is_error(const Args& a) { return !P(a).error.empty(); }

int main() {
    {   // F1: effective_user: -u wins, else user.default unless it is wsm.
        wsm::runtime::WsmacConfig c;
        wsmac::Options o;
        CHECK(!wsmac::effective_user(o, c));
        c.user_default = "admin";
        CHECK(wsmac::effective_user(o, c) == "admin");
        o.user = "root";
        CHECK(wsmac::effective_user(o, c) == "root");
    }
    CHECK(P({}).error.empty() && P({}).opt.verb == Verb::Shell);

    {   // P3 H2 version_verb_vs_install_option: --version alone is WSMac's version; after --install
        // it names macOS.
        CHECK(P({"--version"}).error.empty() && P({"--version"}).opt.verb == Verb::Version);
        const auto in = P({"--install", "--version", "sonoma", "--accept-license"});
        CHECK(in.error.empty() && in.opt.verb == Verb::Install && in.opt.macos == "sonoma" && in.opt.accept_license);
        CHECK(!in.opt.instance);
        CHECK(is_error({"--install", "--version"}));
        const auto bare = P({"--install"});
        CHECK(bare.error.empty() && bare.opt.verb == Verb::Install && !bare.opt.accept_license && bare.opt.macos == "tahoe");
        const auto named = P({"--install", "--name", "tahoe-2", "--accept-license"});
        CHECK(named.error.empty() && named.opt.instance == std::optional<std::string>("tahoe-2"));
        CHECK(is_error({"--install", "--name", "Bad"}));
        CHECK(is_error({"--install", "--name"}));
        CHECK(is_error({"--install", "--cd", "x"}));
        CHECK(is_error({"--install", "uname"}));
        CHECK(is_error({"--status", "--install"}));
        CHECK(is_error({"--accept-license"}));   // only with --install
        // P3 V2: --allow-unsupported lets a T2 run install a known version not yet supported.
        const auto t2 = P({"--install", "--version", "sequoia", "--allow-unsupported", "--accept-license"});
        CHECK(t2.error.empty() && t2.opt.verb == Verb::Install && t2.opt.macos == "sequoia" && t2.opt.allow_unsupported);
        CHECK(!in.opt.allow_unsupported);
        CHECK(is_error({"--allow-unsupported"}));   // only with --install
        // ruling-macos-versions: tahoe by default; ventura with --allow-unsupported; no licence = exit 3.
        CHECK(P({"--install", "--accept-license"}).opt.macos == "tahoe");
        const auto vt = P({"--install", "--allow-unsupported", "--version", "ventura", "--accept-license"});
        CHECK(vt.error.empty() && vt.opt.macos == "ventura" && vt.opt.allow_unsupported);
        const auto nolic = P({"--install", "--version", "sequoia"});
        CHECK(nolic.error.empty() && nolic.opt.verb == Verb::Install && !nolic.opt.accept_license);
        std::ostringstream nout, nerr;   // exits before any request: no service needed
        CHECK(wsmac::run_install(nolic.opt, {}, 1, nout, nerr) == 3 && nerr.str().find("--accept-license") != std::string::npos);
    }

    {   // P3 L1: instance list, versions and the default instance.
        const auto lv = P({"-l", "-v"});
        CHECK(lv.error.empty() && lv.opt.verb == Verb::List && lv.opt.verbose && !lv.opt.online);
        const auto lo = P({"--list", "--online"});
        CHECK(lo.error.empty() && lo.opt.verb == Verb::List && lo.opt.online);
        CHECK(P({"-l", "-o"}).opt.online);
        // H11-2: the USB devices WSMac can give to macOS.
        const auto lu = P({"--list", "--usb"});
        CHECK(lu.error.empty() && lu.opt.verb == Verb::List && lu.opt.usb && !lu.opt.online);
        CHECK(is_error({"--usb"}));                    // only with --list
        CHECK(is_error({"-l", "--usb", "-o"}));      // one listing at a time
        CHECK(P({"-l", "--usb"}).opt.usb && P({"-l", "--usb"}).opt.verb == Verb::List);
        CHECK(P({"-o"}).error == "--verbose, --online and --usb need --list");
        CHECK(P({"--usb"}).error == "--verbose, --online and --usb need --list");
        const auto sd = P({"--set-default", "sonoma"});
        CHECK(sd.error.empty() && sd.opt.verb == Verb::SetDefault && sd.opt.instance && *sd.opt.instance == "sonoma");
        CHECK(is_error({"--set-default"}));
        CHECK(is_error({"--set-default", "Bad"}));
        CHECK(is_error({"-v"}));   // only with --list
        CHECK(is_error({"-l", "ls"}));
    }
    {   // P3 L2
        const auto ex = P({"--export", "copy-1", "/home/u/x.tar"});
        CHECK(ex.error.empty() && ex.opt.verb == Verb::Export && *ex.opt.instance == "copy-1" && ex.opt.args == Args{"/home/u/x.tar"});
        const auto im = P({"--import", "copy-1", "x.tar", "/home/u/vms/copy-1"});
        CHECK(im.error.empty() && im.opt.verb == Verb::Import && im.opt.args.size() == 2);
        CHECK(P({"--import", "copy-1", "x.tar"}).error.empty());
        CHECK(P({"--import-in-place", "copy-1", "/home/u/d"}).opt.verb == Verb::ImportInPlace);
        CHECK(P({"--unregister", "copy-1"}).opt.verb == Verb::Unregister);
        CHECK(P({"--repair", "copy-1"}).opt.verb == Verb::Repair);
        CHECK(is_error({"--unregister"}) && is_error({"--unregister", "Bad"}) && is_error({"--unregister", "a", "b"}));
        CHECK(is_error({"--export", "copy-1"}) && is_error({"--import-in-place", "copy-1"}));
        CHECK(is_error({"-l", "--unregister", "copy-1"}));
    }

    auto run = P({"uname", "-a"});
    CHECK(run.error.empty() && run.opt.verb == Verb::Run && run.opt.args == (Args{"uname", "-a"}));
    auto ex = P({"-e", "ls"});
    CHECK(ex.opt.verb == Verb::Run && ex.opt.exec && ex.opt.args == Args{"ls"});
    auto cd = P({"--cd", "/home/u/x", "pwd"});
    CHECK(cd.opt.cd && *cd.opt.cd == "/home/u/x" && cd.opt.args == Args{"pwd"});
    auto user = P({"-u", "root", "id"});
    CHECK(user.opt.user && *user.opt.user == "root" && user.opt.args == Args{"id"});
    CHECK(P({"--user", "wsm"}).opt.verb == Verb::Shell);
    auto dashdash = P({"--", "--status"});
    CHECK(dashdash.error.empty() && dashdash.opt.verb == Verb::Run && dashdash.opt.args == Args{"--status"});
    auto later = P({"ls", "-u"});                                    // options after the command word are the command's
    CHECK(later.error.empty() && later.opt.verb == Verb::Run && later.opt.args == (Args{"ls", "-u"}) && !later.opt.user);

    CHECK(P({"--status"}).opt.verb == Verb::Status);
    CHECK(P({"--shutdown"}).opt.verb == Verb::Shutdown);
    CHECK(P({"--terminate"}).opt.verb == Verb::Terminate);
    CHECK(P({"--version"}).opt.verb == Verb::Version);
    CHECK(P({"--help"}).opt.verb == Verb::Help);
    CHECK(P({"--integrate"}).opt.verb == Verb::Integrate);
    CHECK(P({"--enable-file-access"}).opt.verb == Verb::FileAccess && P({"--enable-file-access"}).opt.file_access_on);
    CHECK(P({"--disable-file-access"}).opt.verb == Verb::FileAccess && !P({"--disable-file-access"}).opt.file_access_on);
    CHECK(P({"--ssh-proxy"}).opt.verb == Verb::SshProxy && !P({"--ssh-proxy"}).opt.instance);
    // L-317: the per-instance ssh entries name their instance.
    auto proxy = P({"--ssh-proxy", "sonoma-t"});
    CHECK(proxy.error.empty() && proxy.opt.verb == Verb::SshProxy && proxy.opt.instance == std::string("sonoma-t") && proxy.opt.args.empty());
    CHECK(!P({"--ssh-proxy", "Bad"}).error.empty());
    CHECK(!P({"--ssh-proxy", "a", "b"}).error.empty());
    auto integ = P({"--integrate", "--remove"});
    CHECK(integ.error.empty() && integ.opt.verb == Verb::Integrate && integ.opt.remove);

    // C1: --path [-g|-l] <path>, -g (host to guest) by default.
    auto path = P({"--path", "/home/u/Quince-share/a"});
    CHECK(path.error.empty() && path.opt.verb == Verb::PathTool && path.opt.args == (Args{"-g", "/home/u/Quince-share/a"}));
    auto pathl = P({"--path", "-l", "/Volumes/Quince-share/a"});
    CHECK(pathl.error.empty() && pathl.opt.verb == Verb::PathTool && pathl.opt.args == (Args{"-l", "/Volumes/Quince-share/a"}));

    CHECK(is_error({"--cd"}));
    CHECK(is_error({"--bogus"}));
    CHECK(is_error({"-u"}));
    // ^[a-z_][a-z0-9_-]{0,31}$: shell syntax, spaces, a leading dash, capitals and 33 characters fail.
    for (const char* bad : {"a;b", "$(id)", "`id`", "a b", "-root", "Root"}) CHECK(is_error({"-u", bad}));
    CHECK(is_error({"-u", std::string(33, 'a')}) && !is_error({"-u", std::string(32, 'a')}));
    CHECK(is_error({"--status", "ls"}));                             // control verbs take no command
    CHECK(is_error({"--status", "--shutdown"}));
    CHECK(is_error({"--remove"}));
    CHECK(is_error({"--path"}));
    CHECK(is_error({"--path", "-l"}));
    CHECK(is_error({"--path", "-u", "/home/u/a"}));                  // WSMac's Windows modes are gone
    CHECK(is_error({"--path", "-w", "/Volumes/Quince-share/a"}));
    CHECK(is_error({"--path", "/home/u/a", "/home/u/b"}));

    // Dynamic resources C1: storage, disk and resources flags.
    {
        auto m = P({"--move-storage", "/mnt/vms"});
        CHECK(m.error.empty() && m.opt.verb == Verb::MoveStorage && m.opt.storage_action == "move" && m.opt.args.at(0) == "/mnt/vms");
        CHECK(P({"--move-storage", "--resume"}).opt.storage_action == "resume");
        CHECK(P({"--move-storage", "--rollback"}).opt.storage_action == "rollback");
        CHECK(P({"--move-storage", "--delete-old"}).opt.storage_action == "delete-old");
        CHECK(is_error({"--move-storage"}) && is_error({"--move-storage", "--bogus"}) &&
              is_error({"--move-storage", "/mnt/a", "/mnt/b"}) && is_error({"--status", "--move-storage", "/mnt/a"}));
        auto d = P({"--resize-disk", "160G", "--restart"});
        CHECK(d.error.empty() && d.opt.verb == Verb::ResizeDisk && d.opt.disk_bytes == 160ull << 30 && d.opt.restart);
        CHECK(P({"--resize-disk", "2T"}).opt.disk_bytes == 2ull << 40 && !P({"--resize-disk", "2T"}).opt.restart);
        CHECK(is_error({"--resize-disk"}) && is_error({"--resize-disk", "160"}) && is_error({"--resize-disk", "1.5T"}) &&
              is_error({"--resize-disk", "160G", "--cpus", "2"}));
        auto r = P({"--set-resources", "--memory", "6G", "--cpus", "4", "--restart"});
        CHECK(r.error.empty() && r.opt.verb == Verb::SetResources && r.opt.memory_mib == 6144u && r.opt.cpus == 4 && r.opt.restart);
        CHECK(P({"--set-resources", "--memory", "5120M"}).opt.memory_mib == 5120u && !P({"--set-resources", "--memory", "5120M"}).opt.cpus);
        CHECK(is_error({"--set-resources"}) && is_error({"--set-resources", "--memory", "6"}) &&
              is_error({"--set-resources", "--cpus", "x"}) && is_error({"--set-resources", "--cpus", "0"}) &&
              is_error({"--set-resources", "--cpus", "4", "pwd"}));
    }

    {   // P4 D2: --devtools needs --accept-license; with --install it is an option of the install.
        const auto dt = P({"--devtools", "--accept-license"});
        CHECK(dt.error.empty() && dt.opt.verb == Verb::Devtools && dt.opt.accept_license);
        CHECK(P({"--accept-license", "--devtools"}).error == "unknown option: --accept-license");
        CHECK(P({"--devtools"}).error == wsmac::kDevtoolsLicenseText);
        CHECK(is_error({"--devtools", "--accept-license", "brew"}) && is_error({"--devtools", "--cd", "x"}) &&
              is_error({"--status", "--devtools"}));
        const auto in = P({"--install", "--name", "p4-fresh", "--accept-license", "--devtools"});
        CHECK(in.error.empty() && in.opt.verb == Verb::Install && in.opt.devtools && in.opt.accept_license);
        CHECK(!P({"--install", "--accept-license"}).opt.devtools);
    }
    {   // P4 X1: --xcode-install <Xcode.xip> --accept-license; the licence text without consent.
        const auto x = P({"--xcode-install", "/home/u/Quince-share/Xcode_26.6_Universal.xip", "--accept-license"});
        CHECK(x.error.empty() && x.opt.verb == Verb::XcodeInstall && x.opt.args.size() == 1 && x.opt.accept_license);
        CHECK(P({"--xcode-install", "--accept-license", "X.XIP"}).opt.verb == Verb::XcodeInstall);
        CHECK(P({"--xcode-install", "x.xip"}).error == wsmac::kXcodeLicenseText);
        CHECK(is_error({"--xcode-install", "x.zip", "--accept-license"}) && is_error({"--xcode-install", "--accept-license"}) &&
              is_error({"--xcode-install", "a.xip", "b.xip", "--accept-license"}) && is_error({"--status", "--xcode-install", "a.xip"}));
        const auto xa = P({"--xcode-install", "/x/Xcode_16.xip", "--accept-license"});
        CHECK(xa.error.empty() && xa.opt.verb == Verb::XcodeInstall && xa.opt.args == Args{"/x/Xcode_16.xip"});
        CHECK(P({"-l", "--xcode-install", "x.xip"}).error == "--xcode-install takes no other command option");
        CHECK(P({"--xcode-install"}).error == "usage: quince --xcode-install <Xcode.xip> --accept-license");
    }

    {   // Auto-update: --update [--check | --rollback] is the whole command line.
        const auto u = P({"--update"});
        CHECK(u.error.empty() && u.opt.verb == Verb::Update && u.opt.args.empty());
        CHECK(P({"--update", "--check"}).opt.verb == Verb::Update && P({"--update", "--check"}).opt.args == Args{"--check"});
        CHECK(P({"--update", "--rollback"}).opt.args == Args{"--rollback"});
        CHECK(P({"--update", "--force"}).error == "usage: quince --update [--check | --rollback]");
        CHECK(is_error({"--update", "--check", "--rollback"}) && is_error({"-l", "--update"}) && is_error({"--update", "x"}));
    }
    {   // P6 U4: --export-diagnostics [<dir>] is the whole command line.
        const auto d = P({"--export-diagnostics"});
        CHECK(d.error.empty() && d.opt.verb == Verb::Diagnostics && d.opt.args.empty());
        const auto dd = P({"--export-diagnostics", "/home/u/reports"});
        CHECK(dd.error.empty() && dd.opt.verb == Verb::Diagnostics && dd.opt.args == Args{"/home/u/reports"});
        CHECK(P({"--export-diagnostics", "a", "b"}).error == "usage: quince --export-diagnostics [<dir>]");
        CHECK(is_error({"-l", "--export-diagnostics"}) && is_error({"--export-diagnostics", "--cd"}));
    }

    {   // P4 K1: the file only; the password is never an argument.
        const auto k = P({"--keychain-import", "/home/u/certs/dev.p12"});
        CHECK(k.error.empty() && k.opt.verb == Verb::KeychainImport && k.opt.args == std::vector<std::string>{"/home/u/certs/dev.p12"});
        CHECK(is_error({"--keychain-import"}) && is_error({"--keychain-import", "a.p12", "secret"}) &&
              is_error({"--keychain-import", "--password"}));
        CHECK(P({"--keychain-unlock"}).opt.verb == Verb::KeychainUnlock && is_error({"--keychain-unlock", "x"}));
        const auto x = P({"--keychain-import", "/x/id.p12"});
        CHECK(x.error.empty() && x.opt.verb == Verb::KeychainImport && x.opt.args == Args{"/x/id.p12"});
        CHECK(is_error({"--keychain-import", "a.p12", "--cd", "x"}));
        // P2 X1: not a tty: the first line of stdin, one trailing \r dropped.
        int fds[2];
        CHECK(::pipe(fds) == 0);
        const std::string piped = "pw\r\nrest";
        CHECK(::write(fds[1], piped.data(), piped.size()) == static_cast<ssize_t>(piped.size()));
        ::close(fds[1]);
        CHECK(wsmac::read_secret_line(fds[0], "Password for x.p12: ") == std::optional<std::string>("pw"));
        ::close(fds[0]);
        // S1 (X1 minor), S1r-4: 4096 bytes without a newline is refused (nullopt), never cut, and no
        // more is read, so endless stdin cannot grow memory. 4095 bytes and a newline are a line.
        CHECK(::pipe(fds) == 0);
        const std::string endless(5000, 'a');
        CHECK(::write(fds[1], endless.data(), endless.size()) == static_cast<ssize_t>(endless.size()));
        ::close(fds[1]);
        CHECK(!wsmac::read_secret_line(fds[0], "").has_value());
        ::close(fds[0]);
        CHECK(::pipe(fds) == 0);
        const std::string longest = std::string(4095, 'b') + "\n";
        CHECK(::write(fds[1], longest.data(), longest.size()) == static_cast<ssize_t>(longest.size()));
        ::close(fds[1]);
        CHECK(wsmac::read_secret_line(fds[0], "") == std::optional<std::string>(std::string(4095, 'b')));
        ::close(fds[0]);
        // S1 (X1 minor): SIGTERM, SIGHUP and SIGQUIT, like SIGINT, turn echo back on before they end
        // the process (a pty stands in for the terminal).
        for (const int sig : {SIGINT, SIGTERM, SIGHUP, SIGQUIT}) {
            int m = -1, s = -1;
            CHECK(::openpty(&m, &s, nullptr, nullptr, nullptr) == 0);
            const pid_t pid = ::fork();
            if (pid == 0) {
                const rlimit no_core{0, 0};
                ::setrlimit(RLIMIT_CORE, &no_core);
                ::close(m);
                wsmac::read_secret_line(s, "");
                ::_exit(0);
            }
            termios t{};
            bool quiet = false;
            for (int i = 0; i < 250 && !quiet; ++i) {
                quiet = ::tcgetattr(s, &t) == 0 && !(t.c_lflag & ECHO);
                if (!quiet) ::usleep(20000);
            }
            ::kill(pid, sig);
            int st = 0;
            ::waitpid(pid, &st, 0);
            CHECK(quiet && WIFSIGNALED(st) && WTERMSIG(st) == sig);
            CHECK(::tcgetattr(s, &t) == 0 && (t.c_lflag & ECHO));
            ::close(m);
            ::close(s);
        }
    }
    {   // P4 V1: --snapshot <name> lists, --snapshot <name> <snap> takes one; restore and delete need both.
        const auto l = P({"--snapshot", "wsmac-default"});
        CHECK(l.error.empty() && l.opt.verb == Verb::Snapshot && *l.opt.instance == "wsmac-default" && l.opt.args.empty());
        const auto c = P({"--snapshot", "wsmac-default", "clean"});
        CHECK(c.opt.verb == Verb::Snapshot && c.opt.args == std::vector<std::string>{"clean"});
        CHECK(P({"--restore", "wsmac-default", "clean"}).opt.verb == Verb::Restore);
        CHECK(P({"--snapshot-delete", "wsmac-default", "clean"}).opt.verb == Verb::SnapshotDelete);
        CHECK(is_error({"--restore", "wsmac-default"}) && is_error({"--snapshot-delete", "wsmac-default"}) &&
              is_error({"--snapshot", "wsmac-default", "Bad Name"}) && is_error({"--snapshot", "wsmac-default", "a", "b"}) &&
              is_error({"--snapshot", "Bad"}));
    }
    {   // P4 V2
        const auto c = P({"--clone", "wsmac-default", "clone-1"});
        CHECK(c.error.empty() && c.opt.verb == Verb::Clone && *c.opt.instance == "wsmac-default" && c.opt.args == std::vector<std::string>{"clone-1"});
        CHECK(is_error({"--clone", "wsmac-default"}) && is_error({"--clone", "wsmac-default", "Bad"}) &&
              is_error({"--clone", "a", "b", "c"}));
    }
    CHECK(P({"--quit"}).opt.verb == Verb::Quit && is_error({"--quit", "now"}));   // P5 Q1
    {   // P4 C1: the instance verbs run (no "later release" gate any more).
        CHECK(is_error({"--clone", "a"}) && P({"--clone", "a", "b"}).opt.verb == Verb::Clone);
        CHECK(P({"--snapshot", "a"}).opt.args.empty() && P({"--snapshot", "a", "s"}).opt.args == Args{"s"} && P({"--snapshot", "a", "s"}).opt.verb == Verb::Snapshot);
        CHECK(is_error({"--restore", "a"}) && P({"--restore", "a", "s"}).opt.verb == Verb::Restore);
    }

    {   // G1: quince --config list | get <key> | set <key> <value>, the whole command line (usage errors: rc 2).
        auto s = P({"--config", "set", "network.localhostForwarding", "false"});
        CHECK(s.error.empty() && s.opt.verb == Verb::Config && (s.opt.args == Args{"set", "network.localhostForwarding", "false"}));
        CHECK(P({"--config", "list"}).opt.verb == Verb::Config && (P({"--config", "list"}).opt.args == Args{"list"}));
        CHECK((P({"--config", "get", "user.default"}).opt.args == Args{"get", "user.default"}));
        CHECK(is_error({"--config", "set", "network.localhostForwarding"}) && is_error({"--config"}) &&
              is_error({"--config", "get"}) && is_error({"--config", "list", "x"}) && is_error({"--config", "drop", "a"}) &&
              is_error({"--status", "--config", "list"}) && is_error({"--config", "set", "a", "b", "c"}));
        CHECK(P({"--config", "set", "user.default", ""}).error.empty());   // an empty value is the server's to judge
    }

    std::cout << "wsmac_cli_args_tests passed\n";
    return 0;
}
