#include "wsmac/cli.hpp"

#include "wsm/vm_paths.hpp"
#include "wsm/wsmac_config.hpp"

#include <windows.h>

#include <algorithm>
#include <map>

namespace wsmac {

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? static_cast<size_t>(n) : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// The UCRT's split (parse_command_line): argv[0] toggles on quotes with no escapes; later words
// take 2n backslashes + quote as n backslashes and a quote toggle, 2n+1 as a literal quote, and
// "" inside quotes as a literal quote. Only the word boundaries and the quotes matter here.
std::vector<bool> quoted_words(const std::wstring& line) {
    std::vector<bool> out;
    size_t i = 0;
    const auto blank = [&](size_t k) { return k < line.size() && (line[k] == L' ' || line[k] == L'	'); };
    bool in = false, q = false;
    for (; i < line.size() && (in || !blank(i)); ++i)
        if (line[i] == L'"') { in = !in; q = true; }
    out.push_back(q);
    while (true) {
        while (blank(i)) ++i;
        if (i >= line.size()) break;
        in = false; q = false;
        while (i < line.size() && (in || !blank(i))) {
            size_t n = 0;
            while (i < line.size() && line[i] == L'\\') { ++n; ++i; }
            if (i >= line.size()) break;
            if (line[i] != L'"') { if (n == 0) ++i; continue; }
            q = true;
            if (n % 2 == 0) {
                if (in && i + 1 < line.size() && line[i + 1] == L'"') ++i;   // "" inside quotes
                else in = !in;
            }
            ++i;
        }
        out.push_back(q);
    }
    return out;
}

ParseResult parse_args(const std::vector<std::wstring>& argv) {
    static const std::map<std::wstring, Verb> kVerbs = {
        {L"--help", Verb::Help},           {L"-h", Verb::Help},
        {L"--version", Verb::Version},     {L"--status", Verb::Status},
        {L"--shutdown", Verb::Shutdown},   {L"--terminate", Verb::Terminate},
        {L"--ssh-proxy", Verb::SshProxy},  {L"--integrate", Verb::Integrate},
        {L"--path", Verb::PathTool},
        {L"--list", Verb::List},           {L"-l", Verb::List},
        {L"--quit", Verb::Quit},           {L"--keychain-unlock", Verb::KeychainUnlock},
    };
    ParseResult r;
    Options& o = r.opt;
    auto fail = [&r](std::string msg) { r.error = std::move(msg); return r; };
    bool verb_set = false;

    for (size_t i = 0; i < argv.size(); ++i) {
        const std::wstring& a = argv[i];
        if (const auto v = kVerbs.find(a); v != kVerbs.end()) {
            if (verb_set) return fail("only one of --help, --version, --status, --shutdown, --terminate, --ssh-proxy, --integrate, --path");
            o.verb = v->second;
            verb_set = true;
            if (o.verb == Verb::SshProxy && i + 1 < argv.size() && !argv[i + 1].empty() && argv[i + 1][0] != L'-') {
                // L-317: the per-instance ssh entries name their instance.
                const std::string name = to_utf8(argv[++i]);
                if (!wsm::runtime::valid_instance_name(name)) return fail("invalid instance name: " + name);
                o.instance = name;
            }
            if (o.verb == Verb::PathTool) {
                const std::vector<std::wstring> rest(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
                const auto is_mode = [](const std::wstring& m) { return m == L"-u" || m == L"-w" || m == L"-m"; };
                if (rest.size() == 1 && !is_mode(rest[0])) o.args = {L"-u", rest[0]};
                else if (rest.size() == 2 && is_mode(rest[0])) o.args = rest;
                else return fail("usage: wsmac --path [-u|-w|-m] <path>");
                if (o.exec || o.cd || o.user || o.remove) return fail("--path takes no other option");
                return r;
            }
        } else if (a == L"--unregister" || a == L"--export" || a == L"--import" || a == L"--import-in-place" ||
                   a == L"--repair" || a == L"--snapshot" || a == L"--restore" || a == L"--snapshot-delete" || a == L"--clone") {
            // P3 L2: <name> then the verb's paths; nothing else may follow.
            if (verb_set) return fail("only one command option at a time");
            const std::vector<std::wstring> rest(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
            const bool snap = a == L"--snapshot" || a == L"--restore" || a == L"--snapshot-delete";   // P4 V1
            const size_t lo = a == L"--export" || a == L"--import" || a == L"--import-in-place" || a == L"--restore" ||
                              a == L"--snapshot-delete" || a == L"--clone" ? 2 : 1;
            const size_t hi = a == L"--import" ? 3 : a == L"--snapshot" ? 2 : lo;
            if (rest.size() < lo || rest.size() > hi) return fail("usage: wsmac " + to_utf8(a) + (lo == 1 ? " <name>" :
                a == L"--export" ? " <name> <file.tar>" : a == L"--import" ? " <name> <file.tar> [<dir>]" :
                a == L"--snapshot" ? " <name> [<snapshot>]" : snap ? " <name> <snapshot>" : a == L"--clone" ? " <name> <new name>" : " <name> <dir>"));
            const std::string name = to_utf8(rest[0]);
            if (!wsm::runtime::valid_instance_name(name)) return fail("invalid instance name: " + name);
            o.verb = a == L"--unregister" ? Verb::Unregister : a == L"--export" ? Verb::Export : a == L"--import" ? Verb::Import
                   : a == L"--import-in-place" ? Verb::ImportInPlace : a == L"--snapshot" ? Verb::Snapshot
                   : a == L"--restore" ? Verb::Restore : a == L"--snapshot-delete" ? Verb::SnapshotDelete : a == L"--clone" ? Verb::Clone : Verb::Repair;
            if (a == L"--clone" && !wsm::runtime::valid_instance_name(to_utf8(rest[1])))   // P4 V2
                return fail("invalid instance name: " + to_utf8(rest[1]));
            if (snap && rest.size() == 2 && !wsm::runtime::valid_instance_name(to_utf8(rest[1])))
                return fail("invalid snapshot name: " + to_utf8(rest[1]) + " (a-z, 0-9 and -)");
            o.instance = name;
            o.args.assign(rest.begin() + 1, rest.end());
            if (o.exec || o.cd || o.user || o.remove || o.verbose || o.online || o.usb) return fail(to_utf8(a) + " takes no other option");
            return r;
        } else if (a == L"--enable-file-access" || a == L"--disable-file-access") {
            if (argv.size() != 1) return fail(to_utf8(a) + " takes no other option");
            o.verb = Verb::FileAccess;
            o.file_access_on = a == L"--enable-file-access";
            return r;
        } else if (a == L"--install") {
            // P3 H2: --install [--version <slug>] [--name <instance>] --accept-license, nothing else.
            // --version here names macOS; anywhere else it is WSMac's own version verb.
            if (verb_set || o.exec || o.cd || o.user || o.remove || o.verbose || o.online || o.usb) return fail("--install takes no other option");
            o.verb = Verb::Install;
            for (size_t k = i + 1; k < argv.size(); ++k) {
                const std::wstring& b = argv[k];
                if (b == L"--accept-license") { o.accept_license = true; continue; }
                if (b == L"--allow-unsupported") { o.allow_unsupported = true; continue; }   // P3 V2 T2 runs
                if (b == L"--devtools") { o.devtools = true; continue; }   // P4 D2: one --accept-license covers both
                if ((b != L"--version" && b != L"--name") || k + 1 >= argv.size())
                    return fail("usage: wsmac --install [--version <macOS>] [--name <instance>] [--allow-unsupported] [--devtools] --accept-license");
                const std::string value = to_utf8(argv[++k]);
                if (value.empty() || value[0] == '-') return fail("--install " + to_utf8(b) + " needs a value");
                if (b == L"--version") { o.macos = value; continue; }
                if (!wsm::runtime::valid_instance_name(value)) return fail("invalid instance name: " + value);
                o.instance = value;
            }
            return r;
        } else if (a == L"--devtools") {
            // P4 D2: the whole command line is --devtools --accept-license.
            if (verb_set || o.exec || o.cd || o.user || o.remove || o.verbose || o.online) return fail("--devtools takes no other option");
            for (size_t k = 0; k < argv.size(); ++k)
                if (k != i && argv[k] != L"--accept-license") return fail("usage: wsmac --devtools --accept-license");
            if (argv.size() != 2) return fail(kDevtoolsLicenseText);
            o.verb = Verb::Devtools;
            o.accept_license = true;
            return r;
        } else if (a == L"--keychain-import") {
            // P4 K1: --keychain-import <file> is the whole command line; the password never is.
            if (verb_set || i != 0 || argv.size() != 2 || argv[1].empty() || argv[1][0] == L'-')
                return fail("usage: wsmac --keychain-import <file.p12|.pfx|.mobileprovision|.provisionprofile>");
            o.verb = Verb::KeychainImport;
            o.args = {argv[1]};
            return r;
        } else if (a == L"--xcode-install") {
            // P4 X1: --xcode-install <Xcode.xip> --accept-license is the whole command line.
            if (verb_set || i != 0) return fail("--xcode-install takes no other command option");
            const std::wstring usage = L"usage: wsmac --xcode-install <Xcode.xip> --accept-license";
            for (size_t k = 1; k < argv.size(); ++k) {
                if (argv[k] == L"--accept-license") { o.accept_license = true; continue; }
                if (!o.args.empty() || argv[k].empty() || argv[k][0] == L'-') return fail(to_utf8(usage));
                o.args.push_back(argv[k]);
            }
            if (o.args.empty()) return fail(to_utf8(usage));
            std::wstring ext = std::filesystem::path(o.args[0]).extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
            if (ext != L".xip") return fail("--xcode-install takes Apple's Xcode .xip archive");
            if (!o.accept_license) return fail(kXcodeLicenseText);
            o.verb = Verb::XcodeInstall;
            return r;
        } else if (a == L"--move-storage" || a == L"--resize-disk" || a == L"--set-resources") {
            // Dynamic resources: each is the whole command line.
            if (verb_set || i != 0) return fail(to_utf8(a) + " takes no other command option");
            const std::vector<std::wstring> rest(argv.begin() + 1, argv.end());
            if (a == L"--move-storage") {
                o.verb = Verb::MoveStorage;
                if (rest.size() != 1) return fail("usage: wsmac --move-storage <folder> | --resume | --rollback | --delete-old");
                if (rest[0] == L"--resume") o.storage_action = "resume";
                else if (rest[0] == L"--rollback") o.storage_action = "rollback";
                else if (rest[0] == L"--delete-old") o.storage_action = "delete-old";
                else if (!rest[0].empty() && rest[0][0] != L'-') { o.storage_action = "move"; o.args = rest; }
                else return fail("usage: wsmac --move-storage <folder> | --resume | --rollback | --delete-old");
                return r;
            }
            o.verb = a == L"--resize-disk" ? Verb::ResizeDisk : Verb::SetResources;
            for (size_t k = 0; k < rest.size(); ++k) {
                const std::wstring& b = rest[k];
                if (b == L"--restart") { o.restart = true; continue; }
                if (o.verb == Verb::ResizeDisk && k == 0) {
                    const auto bytes = wsm::runtime::parse_disk_size(to_utf8(b));
                    if (!bytes) return fail("--resize-disk takes a size such as 160G or 2T");
                    o.disk_bytes = *bytes;
                    continue;
                }
                if (o.verb == Verb::SetResources && (b == L"--memory" || b == L"--cpus") && k + 1 < rest.size()) {
                    const std::string value = to_utf8(rest[++k]);
                    const bool memory = b == L"--memory";
                    const bool digits = value.size() > (memory ? 1u : 0u) && value.size() <= 7 &&
                                        std::all_of(value.begin(), value.end() - (memory ? 1 : 0), [](char c) { return c >= '0' && c <= '9'; });
                    if (!memory) {
                        if (!digits || std::stoi(value) < 1) return fail("--cpus takes a number of cores");
                        o.cpus = std::stoi(value);
                    } else {
                        const char unit = static_cast<char>(value.back() | 0x20);
                        if (!digits || (unit != 'm' && unit != 'g')) return fail("--memory takes a size such as 6G or 6144M");
                        const uint64_t n = std::stoull(value.substr(0, value.size() - 1));
                        o.memory_mib = unit == 'g' ? n * 1024 : n;
                    }
                    continue;
                }
                return fail(o.verb == Verb::ResizeDisk ? "usage: wsmac --resize-disk <size> [--restart]"
                                                        : "usage: wsmac --set-resources [--memory <size>] [--cpus <n>] [--restart]");
            }
            if (o.verb == Verb::ResizeDisk && !o.disk_bytes) return fail("usage: wsmac --resize-disk <size> [--restart]");
            if (o.verb == Verb::SetResources && !o.memory_mib && !o.cpus)
                return fail("usage: wsmac --set-resources [--memory <size>] [--cpus <n>] [--restart]");
            return r;
        } else if (a == L"--set-default") {
            if (verb_set) return fail("only one command option at a time");
            if (i + 1 >= argv.size()) return fail("--set-default needs an instance name");
            const std::string name = to_utf8(argv[++i]);
            if (!wsm::runtime::valid_instance_name(name)) return fail("invalid instance name: " + name);
            o.verb = Verb::SetDefault;
            o.instance = name;
            verb_set = true;
        } else if (a == L"-v" || a == L"--verbose") {
            o.verbose = true;
        } else if (a == L"-o" || a == L"--online") {
            o.online = true;
        } else if (a == L"--usb") {
            o.usb = true;
        } else if (a == L"--remove") {
            o.remove = true;
        } else if (a == L"-e" || a == L"--exec") {
            o.exec = true;
        } else if (a == L"--cd") {
            if (i + 1 >= argv.size()) return fail("--cd needs a directory");
            o.cd = argv[++i];
        } else if (a == L"-u" || a == L"--user") {
            if (i + 1 >= argv.size()) return fail(to_utf8(a) + " needs a user name");
            const std::string user = to_utf8(argv[++i]);
            if (!wsm::runtime::wsmac_config_detail::is_user_name(user)) return fail("invalid user name: " + user);
            o.user = user;
        } else if (a == L"--") {
            o.args.assign(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
            break;
        } else if (!a.empty() && a[0] == L'-') {
            return fail("unknown option: " + to_utf8(a));
        } else {
            // The first command word ends wsmac's options: the rest belongs to the command.
            o.args.assign(argv.begin() + static_cast<std::ptrdiff_t>(i), argv.end());
            break;
        }
    }

    if (o.remove && o.verb != Verb::Integrate) return fail("--remove needs --integrate");
    if ((o.verbose || o.online || o.usb) && o.verb != Verb::List) return fail("--verbose, --online and --usb need --list");
    if (o.online && o.usb) return fail("--online and --usb are separate lists");
    if (verb_set) {
        if (!o.args.empty() || o.exec || o.cd || o.user) return fail("this option takes no command, --cd, --exec or --user");
    } else {
        o.verb = o.args.empty() ? Verb::Shell : Verb::Run;
    }
    return r;
}

} // namespace wsmac
