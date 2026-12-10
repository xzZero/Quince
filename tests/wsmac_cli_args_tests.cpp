// wsmac.exe argument parsing (P2 A2): verbs, options before the command, "--", and usage errors.
#include "wsmac/cli.hpp"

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

using wsmac::Verb;
using Args = std::vector<std::wstring>;

static wsmac::ParseResult P(const Args& a) { return wsmac::parse_args(a); }
static bool is_error(const Args& a) { return !P(a).error.empty(); }

int main() {
    CHECK(P({}).error.empty() && P({}).opt.verb == Verb::Shell);

    {   // quoted_words: one flag per word as the CRT splits the command line, true when the word's
        // raw text holds a double quote (the user quoted it).
        using Q = std::vector<bool>;
        CHECK(wsmac::quoted_words(LR"(wsmac.exe sh -c "umask 077; cat > f")") == (Q{false, false, false, true}));
        CHECK(wsmac::quoted_words(LR"("C:\Program Files\w.exe" echo $HOME *.txt a;b)") == (Q{true, false, false, false, false}));
        CHECK(wsmac::quoted_words(L"w  a\\\"b\t\"a\"\"b\" x\"y z\"w  ") == (Q{false, true, true, true}));
        CHECK(wsmac::quoted_words(LR"(w "" x)") == (Q{false, true, false}));
        CHECK(wsmac::quoted_words(LR"(w a\\"b c" d)") == (Q{false, true, false}));   // 2n backslashes: the quote opens
        CHECK(wsmac::quoted_words(LR"(w a\b)") == (Q{false, false}));
        CHECK(wsmac::quoted_words(L"w") == (Q{false}));
        CHECK(wsmac::quoted_words(LR"("a b"c d)") == (Q{true, false}));   // the program name: quotes, no escapes
    }

    {   // P3 H2 version_verb_vs_install_option: --version alone is WSMac's version; after --install
        // it names macOS.
        CHECK(P({L"--version"}).error.empty() && P({L"--version"}).opt.verb == Verb::Version);
        const auto in = P({L"--install", L"--version", L"sonoma", L"--accept-license"});
        CHECK(in.error.empty() && in.opt.verb == Verb::Install && in.opt.macos == "sonoma" && in.opt.accept_license);
        CHECK(!in.opt.instance);
        CHECK(is_error({L"--install", L"--version"}));
        const auto bare = P({L"--install"});
        CHECK(bare.error.empty() && bare.opt.verb == Verb::Install && !bare.opt.accept_license && bare.opt.macos == "tahoe");
        const auto named = P({L"--install", L"--name", L"tahoe-2", L"--accept-license"});
        CHECK(named.error.empty() && named.opt.instance == std::optional<std::string>("tahoe-2"));
        CHECK(is_error({L"--install", L"--name", L"Bad"}));
        CHECK(is_error({L"--install", L"--name"}));
        CHECK(is_error({L"--install", L"--cd", L"x"}));
        CHECK(is_error({L"--install", L"uname"}));
        CHECK(is_error({L"--status", L"--install"}));
        CHECK(is_error({L"--accept-license"}));   // only with --install
        // P3 V2: --allow-unsupported lets a T2 run install a known version not yet supported.
        const auto t2 = P({L"--install", L"--version", L"sequoia", L"--allow-unsupported", L"--accept-license"});
        CHECK(t2.error.empty() && t2.opt.verb == Verb::Install && t2.opt.macos == "sequoia" && t2.opt.allow_unsupported);
        CHECK(!in.opt.allow_unsupported);
        CHECK(is_error({L"--allow-unsupported"}));   // only with --install
    }

    {   // P3 L1: instance list, versions and the default instance.
        const auto lv = P({L"-l", L"-v"});
        CHECK(lv.error.empty() && lv.opt.verb == Verb::List && lv.opt.verbose && !lv.opt.online);
        const auto lo = P({L"--list", L"--online"});
        CHECK(lo.error.empty() && lo.opt.verb == Verb::List && lo.opt.online);
        CHECK(P({L"-l", L"-o"}).opt.online);
        // H11-2: the USB devices WSMac can give to macOS.
        const auto lu = P({L"--list", L"--usb"});
        CHECK(lu.error.empty() && lu.opt.verb == Verb::List && lu.opt.usb && !lu.opt.online);
        CHECK(is_error({L"--usb"}));                    // only with --list
        CHECK(is_error({L"-l", L"--usb", L"-o"}));      // one listing at a time
        const auto sd = P({L"--set-default", L"sonoma"});
        CHECK(sd.error.empty() && sd.opt.verb == Verb::SetDefault && sd.opt.instance && *sd.opt.instance == "sonoma");
        CHECK(is_error({L"--set-default"}));
        CHECK(is_error({L"--set-default", L"Bad"}));
        CHECK(is_error({L"-v"}));   // only with --list
        CHECK(is_error({L"-l", L"ls"}));
    }
    {   // P3 L2
        const auto ex = P({L"--export", L"copy-1", L"H:\\x.tar"});
        CHECK(ex.error.empty() && ex.opt.verb == Verb::Export && *ex.opt.instance == "copy-1" && ex.opt.args == Args{L"H:\\x.tar"});
        const auto im = P({L"--import", L"copy-1", L"x.tar", L"H:\\vms\\copy-1"});
        CHECK(im.error.empty() && im.opt.verb == Verb::Import && im.opt.args.size() == 2);
        CHECK(P({L"--import", L"copy-1", L"x.tar"}).error.empty());
        CHECK(P({L"--import-in-place", L"copy-1", L"H:\\d"}).opt.verb == Verb::ImportInPlace);
        CHECK(P({L"--unregister", L"copy-1"}).opt.verb == Verb::Unregister);
        CHECK(P({L"--repair", L"copy-1"}).opt.verb == Verb::Repair);
        CHECK(is_error({L"--unregister"}) && is_error({L"--unregister", L"Bad"}) && is_error({L"--unregister", L"a", L"b"}));
        CHECK(is_error({L"--export", L"copy-1"}) && is_error({L"--import-in-place", L"copy-1"}));
        CHECK(is_error({L"-l", L"--unregister", L"copy-1"}));
    }

    auto run = P({L"uname", L"-a"});
    CHECK(run.error.empty() && run.opt.verb == Verb::Run && run.opt.args == (Args{L"uname", L"-a"}));
    auto ex = P({L"-e", L"ls"});
    CHECK(ex.opt.verb == Verb::Run && ex.opt.exec && ex.opt.args == Args{L"ls"});
    auto cd = P({L"--cd", L"C:\\x", L"pwd"});
    CHECK(cd.opt.cd && *cd.opt.cd == L"C:\\x" && cd.opt.args == Args{L"pwd"});
    auto user = P({L"-u", L"root", L"id"});
    CHECK(user.opt.user && *user.opt.user == "root" && user.opt.args == Args{L"id"});
    CHECK(P({L"--user", L"wsm"}).opt.verb == Verb::Shell);
    auto dashdash = P({L"--", L"--status"});
    CHECK(dashdash.error.empty() && dashdash.opt.verb == Verb::Run && dashdash.opt.args == Args{L"--status"});
    auto later = P({L"ls", L"-u"});                                    // options after the command word are the command's
    CHECK(later.error.empty() && later.opt.verb == Verb::Run && later.opt.args == (Args{L"ls", L"-u"}) && !later.opt.user);

    CHECK(P({L"--status"}).opt.verb == Verb::Status);
    CHECK(P({L"--shutdown"}).opt.verb == Verb::Shutdown);
    CHECK(P({L"--terminate"}).opt.verb == Verb::Terminate);
    CHECK(P({L"--version"}).opt.verb == Verb::Version);
    CHECK(P({L"--help"}).opt.verb == Verb::Help);
    CHECK(P({L"--ssh-proxy"}).opt.verb == Verb::SshProxy && !P({L"--ssh-proxy"}).opt.instance);
    // L-317: the per-instance ssh entries name their instance.
    auto proxy = P({L"--ssh-proxy", L"sonoma-t"});
    CHECK(proxy.error.empty() && proxy.opt.verb == Verb::SshProxy && proxy.opt.instance == std::string("sonoma-t") && proxy.opt.args.empty());
    CHECK(!P({L"--ssh-proxy", L"Bad"}).error.empty());
    CHECK(!P({L"--ssh-proxy", L"a", L"b"}).error.empty());
    auto integ = P({L"--integrate", L"--remove"});
    CHECK(integ.error.empty() && integ.opt.verb == Verb::Integrate && integ.opt.remove);

    auto path = P({L"--path", L"C:\\a"});
    CHECK(path.error.empty() && path.opt.verb == Verb::PathTool && path.opt.args == (Args{L"-u", L"C:\\a"}));
    auto pathw = P({L"--path", L"-w", L"/Volumes/C/a"});
    CHECK(pathw.error.empty() && pathw.opt.args == (Args{L"-w", L"/Volumes/C/a"}));

    CHECK(is_error({L"--cd"}));
    CHECK(is_error({L"--bogus"}));
    CHECK(is_error({L"-u"}));
    CHECK(is_error({L"-u", L"a;b"}));                                  // ^[a-z_][a-z0-9_-]{0,31}$
    CHECK(is_error({L"-u", L"Root"}));
    CHECK(is_error({L"--status", L"ls"}));                             // control verbs take no command
    CHECK(is_error({L"--status", L"--shutdown"}));
    CHECK(is_error({L"--remove"}));
    CHECK(is_error({L"--path"}));
    CHECK(is_error({L"--path", L"-w"}));
    CHECK(is_error({L"--path", L"-x", L"C:\\a"}));
    CHECK(is_error({L"--path", L"C:\\a", L"C:\\b"}));

    // C3: the guest working folder. --cd wins; else the Windows folder when it is inside a share; else ~.
    using wsm::runtime::DriveAccess;
    const std::vector<wsm::runtime::Share> shares = {{"WSMac-share", L"H:\\WSMac-share", DriveAccess::ReadWrite},
                                                     {"C", L"C:\\", DriveAccess::ReadOnly}};
    std::ostringstream note;
    const auto cwd = [&](std::vector<std::wstring> a, const std::wstring& win) {
        note.str("");
        return wsmac::resolve_guest_cwd(wsmac::parse_args(a).opt, win, shares, note);
    };
    const std::string hint = " is not shared with macOS; add it in WSMac Settings > Sharing; starting in ~\n";
    CHECK(cwd({L"--cd", L"~", L"pwd"}, L"H:\\x") == "~");
    CHECK(cwd({L"--cd", L"/tmp/a b", L"pwd"}, L"H:\\x") == "/tmp/a b");
    CHECK(cwd({L"--cd", L"~/devserver", L"pwd"}, L"H:\\x") == "~/devserver" && note.str().empty());   // L-223
    CHECK(cwd({L"--cd", L"~x", L"pwd"}, L"H:\\x") == "~");   // ~user is not a home path here
    CHECK(cwd({L"--cd", L"C:\\x", L"pwd"}, L"H:\\x") == "/Volumes/C/x");
    CHECK(cwd({L"--cd", L"D:\\x", L"pwd"}, L"H:\\x") == "~" && note.str() == "wsmac: D:\\x" + hint);
    CHECK(cwd({L"pwd"}, L"H:\\WSMac-share\\proj") == "/Volumes/WSMac-share/proj" && note.str().empty());
    CHECK(cwd({L"pwd"}, L"C:\\") == "/Volumes/C");
    CHECK(cwd({L"pwd"}, L"H:\\Coding") == "~" && note.str() == "wsmac: H:\\Coding" + hint);
    CHECK(cwd({L"pwd"}, L"\\\\server\\share") == "~" && !note.str().empty());
    CHECK(cwd({L"--cd", L"rel", L"pwd"}, L"H:\\x") == "~" && note.str() == "wsmac: rel" + hint);
    CHECK(cwd({}, L"H:\\WSMac-share") == "/Volumes/WSMac-share");                // the shell too

    // Dynamic resources C1: storage, disk and resources flags.
    {
        auto m = P({L"--move-storage", L"D:\\VMs"});
        CHECK(m.error.empty() && m.opt.verb == Verb::MoveStorage && m.opt.storage_action == "move" && m.opt.args.at(0) == L"D:\\VMs");
        CHECK(P({L"--move-storage", L"--resume"}).opt.storage_action == "resume");
        CHECK(P({L"--move-storage", L"--rollback"}).opt.storage_action == "rollback");
        CHECK(P({L"--move-storage", L"--delete-old"}).opt.storage_action == "delete-old");
        CHECK(is_error({L"--move-storage"}) && is_error({L"--move-storage", L"--bogus"}) &&
              is_error({L"--move-storage", L"D:\\a", L"D:\\b"}) && is_error({L"--status", L"--move-storage", L"D:\\a"}));
        auto d = P({L"--resize-disk", L"160G", L"--restart"});
        CHECK(d.error.empty() && d.opt.verb == Verb::ResizeDisk && d.opt.disk_bytes == 160ull << 30 && d.opt.restart);
        CHECK(P({L"--resize-disk", L"2T"}).opt.disk_bytes == 2ull << 40 && !P({L"--resize-disk", L"2T"}).opt.restart);
        CHECK(is_error({L"--resize-disk"}) && is_error({L"--resize-disk", L"160"}) && is_error({L"--resize-disk", L"1.5T"}) &&
              is_error({L"--resize-disk", L"160G", L"--cpus", L"2"}));
        auto r = P({L"--set-resources", L"--memory", L"6G", L"--cpus", L"4", L"--restart"});
        CHECK(r.error.empty() && r.opt.verb == Verb::SetResources && r.opt.memory_mib == 6144u && r.opt.cpus == 4 && r.opt.restart);
        CHECK(P({L"--set-resources", L"--memory", L"5120M"}).opt.memory_mib == 5120u && !P({L"--set-resources", L"--memory", L"5120M"}).opt.cpus);
        CHECK(is_error({L"--set-resources"}) && is_error({L"--set-resources", L"--memory", L"6"}) &&
              is_error({L"--set-resources", L"--cpus", L"x"}) && is_error({L"--set-resources", L"--cpus", L"0"}) &&
              is_error({L"--set-resources", L"--cpus", L"4", L"pwd"}));
    }

    {   // P4 D2: --devtools needs --accept-license; with --install it is an option of the install.
        const auto dt = P({L"--devtools", L"--accept-license"});
        CHECK(dt.error.empty() && dt.opt.verb == Verb::Devtools && dt.opt.accept_license);
        CHECK(P({L"--accept-license", L"--devtools"}).error == "unknown option: --accept-license");
        CHECK(P({L"--devtools"}).error == wsmac::kDevtoolsLicenseText);
        CHECK(is_error({L"--devtools", L"--accept-license", L"brew"}) && is_error({L"--devtools", L"--cd", L"x"}) &&
              is_error({L"--status", L"--devtools"}));
        const auto in = P({L"--install", L"--name", L"p4-fresh", L"--accept-license", L"--devtools"});
        CHECK(in.error.empty() && in.opt.verb == Verb::Install && in.opt.devtools && in.opt.accept_license);
        CHECK(!P({L"--install", L"--accept-license"}).opt.devtools);
    }
    {   // P4 X1: --xcode-install <Xcode.xip> --accept-license; the licence text without consent.
        const auto x = P({L"--xcode-install", L"H:\\WSMac-share\\Xcode_26.6_Universal.xip", L"--accept-license"});
        CHECK(x.error.empty() && x.opt.verb == Verb::XcodeInstall && x.opt.args.size() == 1 && x.opt.accept_license);
        CHECK(P({L"--xcode-install", L"--accept-license", L"X.XIP"}).opt.verb == Verb::XcodeInstall);
        CHECK(P({L"--xcode-install", L"x.xip"}).error == wsmac::kXcodeLicenseText);
        CHECK(is_error({L"--xcode-install", L"x.zip", L"--accept-license"}) && is_error({L"--xcode-install", L"--accept-license"}) &&
              is_error({L"--xcode-install", L"a.xip", L"b.xip", L"--accept-license"}) && is_error({L"--status", L"--xcode-install", L"a.xip"}));
    }

    {   // P4 K1: the file only; the password is never an argument.
        const auto k = P({L"--keychain-import", L"C:\\certs\\dev.p12"});
        CHECK(k.error.empty() && k.opt.verb == Verb::KeychainImport && k.opt.args == std::vector<std::wstring>{L"C:\\certs\\dev.p12"});
        CHECK(is_error({L"--keychain-import"}) && is_error({L"--keychain-import", L"a.p12", L"secret"}) &&
              is_error({L"--keychain-import", L"--password"}));
        CHECK(P({L"--keychain-unlock"}).opt.verb == Verb::KeychainUnlock && is_error({L"--keychain-unlock", L"x"}));
    }
    {   // P4 V1: --snapshot <name> lists, --snapshot <name> <snap> takes one; restore and delete need both.
        const auto l = P({L"--snapshot", L"wsmac-default"});
        CHECK(l.error.empty() && l.opt.verb == Verb::Snapshot && *l.opt.instance == "wsmac-default" && l.opt.args.empty());
        const auto c = P({L"--snapshot", L"wsmac-default", L"clean"});
        CHECK(c.opt.verb == Verb::Snapshot && c.opt.args == std::vector<std::wstring>{L"clean"});
        CHECK(P({L"--restore", L"wsmac-default", L"clean"}).opt.verb == Verb::Restore);
        CHECK(P({L"--snapshot-delete", L"wsmac-default", L"clean"}).opt.verb == Verb::SnapshotDelete);
        CHECK(is_error({L"--restore", L"wsmac-default"}) && is_error({L"--snapshot-delete", L"wsmac-default"}) &&
              is_error({L"--snapshot", L"wsmac-default", L"Bad Name"}) && is_error({L"--snapshot", L"wsmac-default", L"a", L"b"}) &&
              is_error({L"--snapshot", L"Bad"}));
    }
    {   // P4 V2
        const auto c = P({L"--clone", L"wsmac-default", L"clone-1"});
        CHECK(c.error.empty() && c.opt.verb == Verb::Clone && *c.opt.instance == "wsmac-default" && c.opt.args == std::vector<std::wstring>{L"clone-1"});
        CHECK(is_error({L"--clone", L"wsmac-default"}) && is_error({L"--clone", L"wsmac-default", L"Bad"}) &&
              is_error({L"--clone", L"a", L"b", L"c"}));
    }
    CHECK(P({L"--quit"}).opt.verb == Verb::Quit && is_error({L"--quit", L"now"}));   // P5 Q1

    std::cout << "wsmac_cli_args_tests passed\n";
    return 0;
}
