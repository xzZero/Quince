#include "wsmac/cli.hpp"

#include "wsm/vm_paths.hpp"
#include "wsm/wsmac_config.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>

namespace wsmac {

ParseResult parse_args(const std::vector<std::string>& argv) {
    static const std::map<std::string, Verb> kVerbs = {
        {"--help", Verb::Help},           {"-h", Verb::Help},
        {"--version", Verb::Version},     {"--status", Verb::Status},
        {"--shutdown", Verb::Shutdown},   {"--terminate", Verb::Terminate},
        {"--ssh-proxy", Verb::SshProxy},  {"--integrate", Verb::Integrate},
        {"--path", Verb::PathTool},
        {"--list", Verb::List},           {"-l", Verb::List},
        {"--quit", Verb::Quit},           {"--keychain-unlock", Verb::KeychainUnlock},
    };
    ParseResult r;
    Options& o = r.opt;
    auto fail = [&r](std::string msg) { r.error = std::move(msg); return r; };
    bool verb_set = false;

    for (size_t i = 0; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (const auto v = kVerbs.find(a); v != kVerbs.end()) {
            if (verb_set) return fail("only one of --help, --version, --status, --shutdown, --terminate, --ssh-proxy, --integrate, --path");
            o.verb = v->second;
            verb_set = true;
            if (o.verb == Verb::SshProxy && i + 1 < argv.size() && !argv[i + 1].empty() && argv[i + 1][0] != '-') {
                // L-317: the per-instance ssh entries name their instance.
                const std::string name = argv[++i];
                if (!wsm::runtime::valid_instance_name(name)) return fail("invalid instance name: " + name);
                o.instance = name;
            }
            if (o.verb == Verb::PathTool) {
                const std::vector<std::string> rest(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
                const auto is_mode = [](const std::string& m) { return m == "-g" || m == "-l"; };   // C1: quincepath's flags
                if (rest.size() == 1 && !is_mode(rest[0])) o.args = {"-g", rest[0]};
                else if (rest.size() == 2 && is_mode(rest[0])) o.args = rest;
                else return fail("usage: quince --path [-g|-l] <path>");
                if (o.exec || o.cd || o.user || o.remove) return fail("--path takes no other option");
                return r;
            }
        } else if (a == "--unregister" || a == "--export" || a == "--import" || a == "--import-in-place" ||
                   a == "--repair" || a == "--snapshot" || a == "--restore" || a == "--snapshot-delete" || a == "--clone") {
            // P3 L2: <name> then the verb's paths; nothing else may follow.
            if (verb_set) return fail("only one command option at a time");
            const std::vector<std::string> rest(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
            const bool snap = a == "--snapshot" || a == "--restore" || a == "--snapshot-delete";   // P4 V1
            const size_t lo = a == "--export" || a == "--import" || a == "--import-in-place" || a == "--restore" ||
                              a == "--snapshot-delete" || a == "--clone" ? 2 : 1;
            const size_t hi = a == "--import" ? 3 : a == "--snapshot" ? 2 : lo;
            if (rest.size() < lo || rest.size() > hi) return fail("usage: quince " + a + (lo == 1 ? " <name>" :
                a == "--export" ? " <name> <file.tar>" : a == "--import" ? " <name> <file.tar> [<dir>]" :
                a == "--snapshot" ? " <name> [<snapshot>]" : snap ? " <name> <snapshot>" : a == "--clone" ? " <name> <new name>" : " <name> <dir>"));
            const std::string name = rest[0];
            if (!wsm::runtime::valid_instance_name(name)) return fail("invalid instance name: " + name);
            o.verb = a == "--unregister" ? Verb::Unregister : a == "--export" ? Verb::Export : a == "--import" ? Verb::Import
                   : a == "--import-in-place" ? Verb::ImportInPlace : a == "--snapshot" ? Verb::Snapshot
                   : a == "--restore" ? Verb::Restore : a == "--snapshot-delete" ? Verb::SnapshotDelete : a == "--clone" ? Verb::Clone : Verb::Repair;
            if (a == "--clone" && !wsm::runtime::valid_instance_name(rest[1]))   // P4 V2
                return fail("invalid instance name: " + rest[1]);
            if (snap && rest.size() == 2 && !wsm::runtime::valid_instance_name(rest[1]))
                return fail("invalid snapshot name: " + rest[1] + " (a-z, 0-9 and -)");
            o.instance = name;
            o.args.assign(rest.begin() + 1, rest.end());
            if (o.exec || o.cd || o.user || o.remove || o.verbose || o.online || o.usb) return fail(a + " takes no other option");
            return r;
        } else if (a == "--config") {
            // G1 (WSL-style): --config list | get <key> | set <key> <value> is the whole command line.
            const std::vector<std::string> rest(argv.begin() + 1, argv.end());
            const bool ok = i == 0 && !rest.empty() &&
                            ((rest[0] == "list" && rest.size() == 1) || (rest[0] == "get" && rest.size() == 2) ||
                             (rest[0] == "set" && rest.size() == 3));
            if (!ok) return fail("usage: quince --config list | get <key> | set <key> <value>");
            o.verb = Verb::Config;
            o.args = rest;
            return r;
        } else if (a == "--update") {
            // Auto-update: --update [--check | --rollback] is the whole command line.
            if (i != 0 || argv.size() > 2 || (argv.size() == 2 && argv[1] != "--check" && argv[1] != "--rollback"))
                return fail("usage: quince --update [--check | --rollback]");
            o.verb = Verb::Update;
            if (argv.size() == 2) o.args = {argv[1]};
            return r;
        } else if (a == "--export-diagnostics") {
            // P6 U4: --export-diagnostics [<dir>] is the whole command line.
            if (i != 0 || argv.size() > 2 || (argv.size() == 2 && (argv[1].empty() || argv[1][0] == '-')))
                return fail("usage: quince --export-diagnostics [<dir>]");
            o.verb = Verb::Diagnostics;
            if (argv.size() == 2) o.args = {argv[1]};
            return r;
        } else if (a == "--enable-file-access" || a == "--disable-file-access") {
            if (argv.size() != 1) return fail(a + " takes no other option");
            o.verb = Verb::FileAccess;
            o.file_access_on = a == "--enable-file-access";
            return r;
        } else if (a == "--install") {
            // P3 H2: --install [--version <slug>] [--name <instance>] --accept-license, nothing else.
            // --version here names macOS; anywhere else it is Quince's own version verb.
            if (verb_set || o.exec || o.cd || o.user || o.remove || o.verbose || o.online || o.usb) return fail("--install takes no other option");
            o.verb = Verb::Install;
            for (size_t k = i + 1; k < argv.size(); ++k) {
                const std::string& b = argv[k];
                if (b == "--accept-license") { o.accept_license = true; continue; }
                if (b == "--allow-unsupported") { o.allow_unsupported = true; continue; }   // P3 V2 T2 runs
                if (b == "--devtools") { o.devtools = true; continue; }   // P4 D2: one --accept-license covers both
                if ((b != "--version" && b != "--name") || k + 1 >= argv.size())
                    return fail("usage: quince --install [--version <macOS>] [--name <instance>] [--allow-unsupported] [--devtools] --accept-license");
                const std::string value = argv[++k];
                if (value.empty() || value[0] == '-') return fail("--install " + b + " needs a value");
                if (b == "--version") { o.macos = value; continue; }
                if (!wsm::runtime::valid_instance_name(value)) return fail("invalid instance name: " + value);
                o.instance = value;
            }
            return r;
        } else if (a == "--devtools") {
            // P4 D2: the whole command line is --devtools --accept-license.
            if (verb_set || o.exec || o.cd || o.user || o.remove || o.verbose || o.online) return fail("--devtools takes no other option");
            for (size_t k = 0; k < argv.size(); ++k)
                if (k != i && argv[k] != "--accept-license") return fail("usage: quince --devtools --accept-license");
            if (argv.size() != 2) return fail(kDevtoolsLicenseText);
            o.verb = Verb::Devtools;
            o.accept_license = true;
            return r;
        } else if (a == "--keychain-import") {
            // P4 K1: --keychain-import <file> is the whole command line; the password never is.
            if (verb_set || i != 0 || argv.size() != 2 || argv[1].empty() || argv[1][0] == '-')
                return fail("usage: quince --keychain-import <file.p12|.pfx|.mobileprovision|.provisionprofile>");
            o.verb = Verb::KeychainImport;
            o.args = {argv[1]};
            return r;
        } else if (a == "--xcode-install") {
            // P4 X1: --xcode-install <Xcode.xip> --accept-license is the whole command line.
            if (verb_set || i != 0) return fail("--xcode-install takes no other command option");
            const std::string usage = "usage: quince --xcode-install <Xcode.xip> --accept-license";
            for (size_t k = 1; k < argv.size(); ++k) {
                if (argv[k] == "--accept-license") { o.accept_license = true; continue; }
                if (!o.args.empty() || argv[k].empty() || argv[k][0] == '-') return fail(usage);
                o.args.push_back(argv[k]);
            }
            if (o.args.empty()) return fail(usage);
            std::string ext = std::filesystem::path(o.args[0]).extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            if (ext != ".xip") return fail("--xcode-install takes Apple's Xcode .xip archive");
            if (!o.accept_license) return fail(kXcodeLicenseText);
            o.verb = Verb::XcodeInstall;
            return r;
        } else if (a == "--move-storage" || a == "--resize-disk" || a == "--set-resources") {
            // Dynamic resources: each is the whole command line.
            if (verb_set || i != 0) return fail(a + " takes no other command option");
            const std::vector<std::string> rest(argv.begin() + 1, argv.end());
            if (a == "--move-storage") {
                o.verb = Verb::MoveStorage;
                if (rest.size() != 1) return fail("usage: quince --move-storage <folder> | --resume | --rollback | --delete-old");
                if (rest[0] == "--resume") o.storage_action = "resume";
                else if (rest[0] == "--rollback") o.storage_action = "rollback";
                else if (rest[0] == "--delete-old") o.storage_action = "delete-old";
                else if (!rest[0].empty() && rest[0][0] != '-') { o.storage_action = "move"; o.args = rest; }
                else return fail("usage: quince --move-storage <folder> | --resume | --rollback | --delete-old");
                return r;
            }
            o.verb = a == "--resize-disk" ? Verb::ResizeDisk : Verb::SetResources;
            for (size_t k = 0; k < rest.size(); ++k) {
                const std::string& b = rest[k];
                if (b == "--restart") { o.restart = true; continue; }
                if (o.verb == Verb::ResizeDisk && k == 0) {
                    const auto bytes = wsm::runtime::parse_disk_size(b);
                    if (!bytes) return fail("--resize-disk takes a size such as 160G or 2T");
                    o.disk_bytes = *bytes;
                    continue;
                }
                if (o.verb == Verb::SetResources && (b == "--memory" || b == "--cpus") && k + 1 < rest.size()) {
                    const std::string value = rest[++k];
                    const bool memory = b == "--memory";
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
                return fail(o.verb == Verb::ResizeDisk ? "usage: quince --resize-disk <size> [--restart]"
                                                        : "usage: quince --set-resources [--memory <size>] [--cpus <n>] [--restart]");
            }
            if (o.verb == Verb::ResizeDisk && !o.disk_bytes) return fail("usage: quince --resize-disk <size> [--restart]");
            if (o.verb == Verb::SetResources && !o.memory_mib && !o.cpus)
                return fail("usage: quince --set-resources [--memory <size>] [--cpus <n>] [--restart]");
            return r;
        } else if (a == "--set-default") {
            if (verb_set) return fail("only one command option at a time");
            if (i + 1 >= argv.size()) return fail("--set-default needs an instance name");
            const std::string name = argv[++i];
            if (!wsm::runtime::valid_instance_name(name)) return fail("invalid instance name: " + name);
            o.verb = Verb::SetDefault;
            o.instance = name;
            verb_set = true;
        } else if (a == "-v" || a == "--verbose") {
            o.verbose = true;
        } else if (a == "-o" || a == "--online") {
            o.online = true;
        } else if (a == "--usb") {
            o.usb = true;
        } else if (a == "--remove") {
            o.remove = true;
        } else if (a == "-e" || a == "--exec") {
            o.exec = true;
        } else if (a == "--cd") {
            if (i + 1 >= argv.size()) return fail("--cd needs a directory");
            o.cd = argv[++i];
        } else if (a == "-u" || a == "--user") {
            if (i + 1 >= argv.size()) return fail(a + " needs a user name");
            const std::string user = argv[++i];
            if (!wsm::runtime::wsmac_config_detail::is_user_name(user)) return fail("invalid user name: " + user);
            o.user = user;
        } else if (a == "--") {
            o.args.assign(argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end());
            break;
        } else if (!a.empty() && a[0] == '-') {
            return fail("unknown option: " + a);
        } else {
            // The first command word ends quince's options: the rest belongs to the command.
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


std::optional<std::string> effective_user(const Options& o, const wsm::runtime::WsmacConfig& cfg) {
    if (o.user) return o.user;
    if (cfg.user_default != "wsm") return cfg.user_default;
    return std::nullopt;
}

} // namespace wsmac
