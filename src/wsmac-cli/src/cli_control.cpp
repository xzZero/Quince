#include "wsmac/cli.hpp"

#include "wsm/api_client.hpp"
#include "wsm/file_access.hpp"
#include "wsm/guest_paths.hpp"
#include "wsm/version.hpp"
#include "wsm/vm_paths.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <iterator>
#include <thread>

#include <termios.h>
#include <unistd.h>

namespace wsmac {
namespace {

using json = nlohmann::json;

// Long VM routes block until done (wsmacd route timeout 900 s); wait a little longer.
constexpr uint32_t kLongTimeoutMs = 905000;

constexpr const char* kUsage =
    "Usage: quince [options] [command [args...]]\n"
    "\n"
    "Runs command in the macOS guest, or an interactive login shell when no command is given.\n"
    "\n"
    "Options:\n"
    "  -e, --exec          Run the command without the guest shell interpreting it\n"
    "  --cd <dir>          Start in <dir> (a Linux path inside a share, a guest path, or ~)\n"
    "  -u, --user <name>   Run as this guest user\n"
    "  --                  Treat every following word as part of the command\n"
    "\n"
    "Quote guest paths: quince --cd '~/dir' ... (an unquoted ~ is your Linux home)\n"
    "QUINCEENV passes the host variables it names to the guest command; other local users can read\n"
    "their values (ps, /proc), so never pass secrets that way (L-210)\n"
    "\n"
    "Commands:\n"
    "  --status            Show the state of the macOS runtime\n"
    "  -l, --list [-v] [-o | --usb]\n"
    "                      List the macOS instances (* = default); -v adds state and macOS,\n"
    "                      -o (--online) lists the macOS versions instead; --usb lists the USB\n"
    "                      devices that can be given to macOS (Settings > Devices connects them)\n"
    "  --unregister <name>  Delete an instance and its disk (stopped, not the default while others exist);\n"
    "                      one added with --import-in-place is only unregistered: its <dir> is kept\n"
    "  --export <name> <file.tar>\n"
    "                      Write a stopped instance to a tar. It holds the whole macOS disk (account,\n"
    "                      files, the auto-login password obfuscated in /etc/kcpassword) and vm.toml\n"
    "                      (host paths, the MAC address): keep exports private, as you would the computer\n"
    "  --snapshot <name> [<snapshot>]\n"
    "                      List a stopped instance's snapshots, or take one (disk and UEFI settings)\n"
    "  --restore <name> <snapshot>, --snapshot-delete <name> <snapshot>\n"
    "                      Put a stopped instance back to a snapshot, or delete the snapshot\n"
    "  --clone <name> <new name>\n"
    "                      Copy a stopped instance (its disk, account and settings) as a new instance\n"
    "  --keychain-import <file>\n"
    "                      Import a signing identity (.p12, .pfx; asks for its password) or a\n"
    "                      provisioning profile (.mobileprovision) into macOS for codesign and Xcode\n"
    "  --keychain-unlock   Unlock the macOS login keychain for codesign over quince\n"
    "  --update [--check | --rollback]\n"
    "                      Install a newer Quince from GitHub once its signature and checksum\n"
    "                      verify (while macOS runs, when macOS next shuts down); --check only\n"
    "                      reports; --rollback goes back to the version before the last update\n"
    "  --export-diagnostics [<dir>]\n"
    "                      Save a diagnostics archive for a bug report (logs, settings, host and\n"
    "                      setup state; no tokens, keys or passwords) to <dir>, else ~/Downloads\n"
    "  --import <name> <file.tar> [<dir>]\n"
    "                      Add an exported instance as <name>; then run --repair <name>\n"
    "  --import-in-place <name> <dir>\n"
    "                      Register an instance whose files are already in <dir>;\n"
    "                      --unregister never deletes <dir> or its files\n"
    "  --repair <name>     Set up Quince's macOS account in an instance again\n"
    "  --install [--version <macOS>] [--name <name>] --accept-license\n"
    "                      Install macOS (default tahoe) without the setup window; --accept-license\n"
    "                      accepts Apple's macOS licence; --name is needed once an instance exists;\n"
    "                      --allow-unsupported installs a listed version not supported yet (testing);\n"
    "                      --devtools then installs the developer tools (see below)\n"
    "  --devtools --accept-license\n"
    "                      Install the Xcode Command Line Tools and MacPorts in macOS; this accepts\n"
    "                      Apple's Command Line Tools licence\n"
    "  --xcode-install <Xcode.xip> --accept-license\n"
    "                      Install Xcode from Apple's .xip and its iOS platform; this accepts\n"
    "                      Apple's Xcode licence (an Apple silicon-only Xcode is refused)\n"
    "  --set-default <name>\n"
    "                      Make <name> the default instance (no macOS may be running)\n"
    "  --move-storage <folder> | --resume | --rollback | --delete-old\n"
    "                      Move Quince's storage (all instances, macOS stopped) to <folder>;\n"
    "                      --delete-old frees the old copy after macOS started from the new one\n"
    "  --resize-disk <size> [--restart]\n"
    "                      Make the selected instance's disk larger (such as 160G or 1T)\n"
    "  --set-resources [--memory <size>] [--cpus <n>] [--restart]\n"
    "                      Change memory and cores; without --restart they apply at the next start\n"
    "  --shutdown          Shut the guest down and stop the runtime\n"
    "  --terminate         Stop the runtime at once, without a guest shutdown\n"
    "  --path [-g|-l] <path>\n"
    "                      Convert a path: -g Linux to guest (default), -l guest to Linux\n"
    "  --ssh-proxy [<name>]\n"
    "                      Relay stdin/stdout to the guest SSH port (for ssh ProxyCommand); with\n"
    "                      a name, only while Quince works on that instance\n"
    "  --integrate [--remove]\n"
    "                      Add (or remove) the ssh entry \"quince-guest\" (\"quince-guest-<name>\" for\n"
    "                      each other instance) and the Quince shell launcher\n"
    "  --enable-file-access, --disable-file-access\n"
    "                      Open the macOS setting that lets quince read your shared folders\n"
    "                      (Privacy & Security > Full Disk Access for remote logins)\n"
    "                      and wait until you change it\n"
    "  --config list | get <key> | set <key> <value>\n"
    "                      Show or change a setting in quince.conf, as Settings does\n"
    "  --quit              Shut macOS down and quit Quince\n"
    "  --version           Show version information\n"
    "  --help              Show this help\n";

// The JSON reply of a call, or nothing after printing why to err.
bool g_unreachable = false;   // the last call() got no reply: exit 255
int g_status = 0;               // its HTTP status
std::string g_error;            // its error text: a busy 409 exits 5 (final review I2)
// One exit-code rule (dynamic-resources design): 5 only for "Busy, try again." on 409 or any 503.
int refused_code(int status, const std::string& why) { return (status == 409 && why == "Busy, try again.") || status == 503 ? 5 : 1; }
int call_failed() { return g_unreachable ? 255 : refused_code(g_status, g_error); }
std::optional<json> call(const std::string& method, const std::string& path, const std::string& token, uint16_t port,
                         uint32_t timeout_ms, std::ostream& err, const std::string& body = {}) {
    const auto reply = wsm::api::request(method, path, token, body, timeout_ms, port);
    g_unreachable = reply.status == 0;
    g_status = reply.status;
    g_error.clear();
    if (reply.status == 0) {
        err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n";
        return std::nullopt;
    }
    if (reply.status == 401) {
        err << "quince: Quince's service rejected the API token.\n";
        return std::nullopt;
    }
    json j = json::parse(reply.body, nullptr, false);
    if (reply.status != 200 || !j.is_object()) {
        const std::string why = j.is_object() && j.contains("error") && j["error"].is_string()
                                    ? j["error"].get<std::string>()
                                    : "HTTP " + std::to_string(reply.status);
        g_error = why;
        err << "quince: " << path << " failed: " << why << "\n";
        return std::nullopt;
    }
    return j;
}

int stop(const std::string& path, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    // /api/vm/stop is a job (P1 C3); /api/vm/terminate answers at once. run_job takes both.
    int status = 0;
    const auto j = wsm::api::run_job(path, json::object(), token, kLongTimeoutMs, port, {}, &status);
    if (!j) {
        err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ", or " << path << " did not finish.\n";
        return 255;
    }
    if (!j->is_object() || !j->value("ok", false)) {
        err << "quince: " << path << " failed: " << j->value("error", std::string("unknown error")) << "\n";
        return refused_code(status, j->value("error", std::string()));
    }
    out << "The macOS runtime is stopped.\n";
    return 0;
}

int path_tool(const Options& o, const std::vector<wsm::runtime::Share>& shares, std::ostream& out, std::ostream& err) {
    const std::string& input = o.args.at(1);
    const auto mapped = o.args.at(0) == "-g" ? wsm::runtime::host_to_guest(shares, input) : wsm::runtime::guest_to_host(shares, input);
    if (mapped) { out << *mapped << "\n"; return 0; }
    err << wsm::runtime::not_shared_message(input, "quince --path") << "\n";
    return 1;
}

// Text after the column; at least one space even for a long value.
std::string column(const std::string& text, size_t width) {
    return text + std::string(text.size() < width ? width - text.size() : 1, ' ');
}

int list_instances(bool verbose, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto j = call("GET", "/api/instances", token, port, 30000, err);
    if (!j) return call_failed();
    const std::string def = j->value("default", std::string());
    const auto items = j->contains("instances") && (*j)["instances"].is_array() ? (*j)["instances"] : json::array();
    if (items.empty()) { out << "No macOS instance is installed yet.\n"; return 0; }
    if (verbose) out << "  " << column("NAME", 16) << column("STATE", 11) << column("READY", 13) << column("MACOS", 11) << "GPU\n";
    for (const auto& i : items) {
        if (!i.is_object()) continue;
        const std::string name = i.value("name", std::string());
        out << (name == def ? "* " : "  ");
        if (!verbose) { out << name << "\n"; continue; }
        std::string state = i.value("state", std::string("unknown"));
        if (!state.empty()) state[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(state[0])));
        const std::string g = i.value("graphics", std::string());   // V2, optional: absent on an older quinced
        const std::string gpu = g == "reims-vgpu" ? "reims Metal" : g == "vmware-svga" ? "fallback" : "";   // no trailing spaces
        const std::string macos = i.value("macos", std::string());
        // L-408: "ready" (an import that needs --repair is not); absent on an older quinced: an empty cell.
        const std::string ready = !i.contains("ready") || !i["ready"].is_boolean() ? "" : i["ready"].get<bool>() ? "Ready" : "Needs repair";
        out << column(name, 16) << column(state, 11) << column(ready, 13) << (gpu.empty() ? macos : column(macos, 11) + gpu) << "\n";
    }
    return 0;
}

int list_versions(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto j = call("GET", "/api/versions", token, port, 30000, err);
    if (!j) return call_failed();
    out << "  " << column("NAME", 11) << column("FRIENDLY NAME", 16) << "GPU\n";
    if (j->contains("versions") && (*j)["versions"].is_array())
        for (const auto& v : (*j)["versions"]) {
            if (!v.is_object()) continue;
            // Round 6 C3: the label comes from reims-ctl's "graphics" only.
            const std::string g = v.value("graphics", std::string());
            out << "  " << column(v.value("slug", std::string()), 11)
                << column(v.value("name", std::string()) + (v.value("supported", false) ? "" : " (not supported yet)"), 16)
                << (g == "reims-vgpu" ? "reims Metal" : g == "vmware-svga" ? "fallback" : "") << "\n";
        }
    return 0;
}

// H11-2: GET /api/usb/devices. WHERE is bus:port (stable across a re-enumeration) or bus:addr.
int list_usb(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto j = call("GET", "/api/usb/devices", token, port, 30000, err);
    if (!j) return call_failed();
    out << "  " << column("ID", 11) << column("KIND", 11) << column("WHERE", 13) << "STATE\n";
    if (j->contains("devices") && (*j)["devices"].is_array())
        for (const auto& d : (*j)["devices"]) {
            if (!d.is_object()) continue;
            char id[16];
            std::snprintf(id, sizeof(id), "%04x:%04x", d.value("vendor", 0u) & 0xFFFFu, d.value("product", 0u) & 0xFFFFu);
            const std::string p = d.value("port", std::string());
            const std::string where = std::to_string(d.value("bus", 0u)) +
                (p.empty() ? ":addr " + std::to_string(d.value("address", 0u)) : ":port " + p);
            out << "  " << column(id, 11) << column(d.value("kind", std::string()), 11) << column(where, 13)
                << (d.contains("refused") && d["refused"].is_string() ? "refused: " + d["refused"].get<std::string>()
                    : d.value("attached", false) ? "attached" : "-") << "\n";
        }
    return 0;
}

std::string absolute_utf8(const std::string& p) {
    std::error_code ec;
    const auto a = std::filesystem::absolute(std::filesystem::path(p), ec);
    return ec ? p : a.string();
}

// P3 L2: unregister, export and import run as wsmacd jobs; this waits for the result.
int instance_job(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    json body{{"name", *o.instance}};
    const char* path = "/api/instances/unregister";
    if (o.verb == Verb::Export) { path = "/api/instances/export"; body["file"] = absolute_utf8(o.args.at(0)); }
    if (o.verb == Verb::Import) {
        path = "/api/instances/import";
        body["file"] = absolute_utf8(o.args.at(0));
        if (o.args.size() > 1) body["dir"] = absolute_utf8(o.args.at(1));
    }
    if (o.verb == Verb::ImportInPlace) { path = "/api/instances/import-in-place"; body["dir"] = absolute_utf8(o.args.at(0)); }
    if (o.verb == Verb::Clone) { path = "/api/instances/clone"; body["new_name"] = o.args.at(0); }   // P4 V2
    int status = 0;
    const auto j = wsm::api::run_job(path, body, token, 36000000, port, {}, &status);   // an export of a large disk takes hours
    if (!j || !j->is_object()) { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
    if (!j->value("ok", false)) { err << "quince: " << j->value("error", std::string("unknown error")) << "\n"; return refused_code(status, j->value("error", std::string())); }
    if (j->contains("hint") && (*j)["hint"].is_string()) out << (*j)["hint"].get<std::string>() << "\n";
    out << "Done.\n";
    return 0;
}

// Dynamic resources: --move-storage, --resize-disk, --set-resources run as wsmacd jobs.
// Exit codes: 0 done, 1 failed or refused, 5 busy, 255 wsmacd unreachable.
int resource_command(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    std::string path;
    json body = json::object();
    if (o.verb == Verb::MoveStorage) {
        path = o.storage_action == "move" ? "/api/settings/storage/move"
             : o.storage_action == "resume" ? "/api/settings/storage/move/resume"
             : o.storage_action == "rollback" ? "/api/settings/storage/move/rollback" : "/api/settings/storage/cleanup";
        if (o.storage_action == "move") body["destination"] = absolute_utf8(o.args.at(0));
    } else if (o.verb == Verb::ResizeDisk) {
        path = "/api/settings/disk";
        body = {{"size_gib", o.disk_bytes >> 30}, {"restart", o.restart}};
    } else {
        // An omitted value keeps the current one.
        const auto cur = call("GET", "/api/settings/resources", token, port, 10000, err);
        if (!cur) return call_failed();
        path = "/api/settings/resources";
        body = {{"cpus", o.cpus.value_or(cur->value("cpus", 0))}, {"memory_mib", o.memory_mib.value_or(cur->value("memory_mib", 0ull))},
                {"restart", o.restart}};
    }
    int status = 0;
    const auto j = wsm::api::run_job(path, body, token, 36000000, port, {}, &status);   // a copy of a large disk takes hours
    if (!j || !j->is_object()) { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
    if (!j->value("ok", false)) {
        if (j->value("cancelled", false)) { err << "quince: no folder was chosen.\n"; return 1; }
        const std::string why = j->value("error", std::string("unknown error"));
        err << "quince: " << why << "\n";
        return refused_code(status, why);
    }
    if (j->value("warn_overcommit", false))
        err << "quince: warning: the disk can now grow larger than the free space on its drive. If the drive fills up, macOS pauses.\n";
    if (o.verb == Verb::MoveStorage && o.storage_action == "delete-old")
        out << "The old copy was deleted (" << j->value("freed_bytes", 0ull) / 1000000000ull << " GB freed).\n";
    else if (o.verb == Verb::MoveStorage && o.storage_action == "rollback")
        out << "The move was rolled back. The storage stays where it was.\n";
    else if (o.verb == Verb::MoveStorage && j->value("same_volume", false))   // L-321: a rename leaves no old copy
        out << "The storage is now in " << j->value("path", std::string()) << ".\n";
    else if (o.verb == Verb::MoveStorage)
        out << "The storage is now in " << j->value("path", std::string())
            << ". Start macOS once, then run quince --move-storage --delete-old to free the old copy.\n";
    else if (j->value("applies", std::string()) == "now")
        out << "Done. macOS was restarted with the new settings.\n";
    else
        out << "Saved. It applies the next time macOS starts" << (j->value("restart_needed", false) ? " (add --restart to restart now)" : "") << ".\n";
    return 0;
}

int repair(const std::string& name, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    if (!call("POST", "/api/setup/repair", token, port, 30000, err, json{{"vm", name}}.dump())) return call_failed();
    std::string last;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const auto p = call("GET", "/api/setup/progress", token, port, 10000, err);
        if (!p) return call_failed();
        const std::string line = p->value("title", std::string()) + " " + p->value("detail", std::string());
        if (line != last) { out << line << std::endl; last = line; }   // L-308: shown at once when redirected
        if (!p->value("busy", false)) {
            if (p->value("state", std::string()) == "ready") return 0;
            err << "quince: " << p->value("error", std::string("the repair failed")) << "\n";
            return 1;
        }
    }
}

// The "error" text of a JSON reply, else its HTTP status.
std::string reply_error(const wsm::api::Reply& r) {
    const json j = json::parse(r.body, nullptr, false);
    return j.is_object() && j.contains("error") && j["error"].is_string() ? j["error"].get<std::string>()
                                                                          : "HTTP " + std::to_string(r.status);
}

// --config (G1): the Manager's routes. list prints "# <file>" and "key = value" per settable key;
// get prints one value (rc 1 for an unknown key); set sends "true"/"false" as a JSON bool, like the
// Manager, and prints when it applies, or quinced's 400 reason (rc 1).
// Auto-update: quinced checks (POST /api/update/check) and installs (the job runs the AppRun verb, which verifies).
int update_command(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto st = call("POST", "/api/update/check", token, port, 60000, err);
    if (!st) return call_failed();
    const auto text = [&st](const char* k) { return st->contains(k) && (*st)[k].is_string() ? (*st)[k].get<std::string>() : std::string(); };
    const std::string latest = text("latest");
    if (!text("error").empty()) { err << "quince: " << text("error") << "\n"; return 1; }
    if (!st->value("available", false)) { out << "Quince " << text("current") << " is up to date.\n"; return 0; }
    if (o.args == std::vector<std::string>{"--check"}) { out << "Quince " << latest << " is available (" << text("page_url") << ").\n"; return 0; }
    if (!st->value("is_signed", false)) {
        err << "quince: Quince " << latest << " is available. It isn't signed, so Quince won't install it: download it from the release page.\n"
            << "  " << text("page_url") << "\n";
        return 1;
    }
    out << "Downloading and verifying Quince " << latest << "...\n" << std::flush;
    const auto j = wsm::api::run_job("/api/update/install", json::object(), token, 2 * 3600 * 1000, port);
    const auto installed = [&] { out << "Quince " << latest << " is installed. Quince's service restarts with it.\n"; return 0; };
    if (j && j->value("ok", false)) {
        if (j->value("staged", false)) { out << "Quince " << latest << " is ready. Applies when macOS next shuts down.\n"; return 0; }
        return installed();
    }
    // The install ends by restarting quinced, which can take the job's answer with it: the new service's version tells.
    if (!j || j->value("error", std::string()) == "The operation's result was lost.") {
        for (int i = 0; i < 60; ++i) {
            const auto h = wsm::api::request("GET", "/api/health", token, {}, 2000, port);
            const json hj = json::parse(h.body, nullptr, false);
            if (h.status == 200 && hj.is_object() && hj.value("version", std::string()) == latest) return installed();
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        err << "quince: Quince's service stopped answering during the update; run quince --version to see which version runs.\n";
        return 1;
    }
    err << "quince: " << j->value("error", std::string("the update failed")) << "\n";
    return 1;
}

int config_command(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto text = [](const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); };
    if (o.args[0] == "set") {
        const std::string& value = o.args[2];
        const json body{{"key", o.args[1]}, {"value", value == "true" ? json(true) : value == "false" ? json(false) : json(value)}};
        const auto j = call("POST", "/api/settings/wsmacconfig", token, port, 10000, err, body.dump());
        if (!j) return call_failed();
        out << "applies: " << (j->value("applies", "") == "now" ? "now" : "next start") << "\n";
        return 0;
    }
    const auto j = call("GET", "/api/settings/wsmacconfig", token, port, 10000, err);
    if (!j || !j->contains("values") || !(*j)["values"].is_object()) return 1;
    const json& values = (*j)["values"];
    if (o.args[0] == "get") {
        const std::string& key = o.args[1];
        // A file-only key (interop.allow, ports.rules...) is known, only not settable here (review M3).
        if (wsm::runtime::wsmac_config_value_error(key, "").rfind("file only", 0) == 0) {
            if (key == "interop.allow" && j->contains("interop_allow") && (*j)["interop_allow"].is_array()) {
                std::string list;
                for (const auto& a : (*j)["interop_allow"]) list += (list.empty() ? "" : ", ") + text(a);
                out << list << "  (file only)\n";
            } else {
                out << "(file only: see quince.conf)\n";
            }
            return 0;
        }
        if (!values.contains(key)) { err << "quince: unknown setting: " << key << "\n"; return 1; }
        out << text(values[o.args[1]]) << "\n";
        return 0;
    }
    out << "# " << j->value("path", "") << "\n";
    for (const auto& [key, v] : values.items()) out << key << " = " << text(v) << "\n";
    return 0;
}


// read_secret_line: the saved terminal, for the SIGINT/SIGTERM/SIGHUP/SIGQUIT handler (one prompt at a time).
struct termios g_saved_tty {};
int g_tty_fd = -1;

void restore_tty_and_reraise(int sig) {
    ::tcsetattr(g_tty_fd, TCSAFLUSH, &g_saved_tty);   // async-signal-safe
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}

} // namespace

int run_file_access(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                    std::chrono::milliseconds poll, int polls) {
    const std::string want = o.file_access_on ? "on" : "off";
    const auto state = [&]() -> std::optional<std::string> {
        const auto j = call("GET", "/api/settings/file-access", token, port, 35000, err);
        if (!j) return std::nullopt;
        return j->value("state", std::string("unknown"));
    };
    auto now = state();
    if (!now) return 255;
    out << "File access for quince (Full Disk Access for remote logins): " << *now << "\n";
    if (*now == want) return 0;
    if (o.file_access_on)
        out << "This lets any SSH login to the Mac read all of its files. Only this computer can log in, with Quince's key.\n";
    if (!call("POST", "/api/settings/file-access/open", token, port, 35000, err, "{}")) return call_failed();
    out << "Opened System Settings in macOS.\n" << wsm::runtime::file_access_steps(o.file_access_on) << "\n"
        << "Waiting for the change..." << std::endl;
    for (int i = 0; i < polls; ++i) {
        std::this_thread::sleep_for(poll);
        now = state();
        if (!now) return 255;
        if (*now == want) {
            out << "File access for quince: " << *now << "\n";
            return 0;
        }
    }
    out << "File access for quince is still " << *now << ". Run this command again after changing the setting.\n";
    return 1;
}

int run_install(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                const std::atomic<bool>* cancelled, std::chrono::milliseconds poll) {
    if (!o.accept_license) {
        err << "quince: installing macOS needs Apple's macOS Software License Agreement:\n"
               "  https://www.apple.com/legal/sla/\n"
               "Read it, then run the command again with --accept-license to accept it.\n";
        return 3;
    }
    auto unreachable = [&] { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; };
    // The instance: --name, or the default one (wsmacd's choice) while none exists yet.
    const auto list = wsm::api::request("GET", "/api/instances", token, {}, 30000, port);
    if (list.status == 0) return unreachable();
    const json lj = json::parse(list.body, nullptr, false);
    if (list.status != 200 || !lj.is_object()) { err << "quince: /api/instances failed: " << reply_error(list) << "\n"; return 1; }
    const json items = lj.contains("instances") && lj["instances"].is_array() ? lj["instances"] : json::array();
    if (!o.instance && !items.empty()) {
        err << "quince: a macOS instance exists already; name the new one with --name <name>.\n";
        return 2;
    }
    for (const auto& i : items)
        if (o.instance && i.is_object() && i.value("name", std::string()) == *o.instance && i.value("ready", false)) {
            err << "quince: " << *o.instance << " is already installed.\n";
            return 2;
        }
    json body{{"license_accepted", true}, {"macos", o.macos}, {"via", "quince --install --accept-license"}};
    if (o.instance) body["instance"] = *o.instance;
    if (o.allow_unsupported) body["allow_unsupported"] = true;
    const auto begin = wsm::api::request("POST", "/api/setup/begin", token, body.dump(), 30000, port);
    if (begin.status == 0) return unreachable();
    if (begin.status != 200) {
        const std::string why = reply_error(begin);
        err << "quince: " << why << "\n";
        if (begin.status == 409) return 5;
        if (begin.status == 400 && why.rfind("Unknown or unsupported macOS version", 0) == 0) return 4;
        return 1;
    }
    std::string last;
    for (;;) {
        // In short slices, so Ctrl+C is answered at once.
        for (auto waited = std::chrono::milliseconds(0);; waited += std::chrono::milliseconds(50)) {
            if (cancelled && cancelled->load()) {
                wsm::api::request("POST", "/api/setup/cancel", token, "{}", 30000, port);
                out << "Setup cancelled; your download is kept.\n";
                return 130;
            }
            if (waited >= poll) break;
            std::this_thread::sleep_for(std::min<std::chrono::milliseconds>(std::chrono::milliseconds(50), poll - waited));
        }
        const auto r = wsm::api::request("GET", "/api/setup/progress", token, {}, 10000, port);
        if (r.status == 0) return unreachable();
        const json p = json::parse(r.body, nullptr, false);
        if (r.status != 200 || !p.is_object()) { err << "quince: /api/setup/progress failed: " << reply_error(r) << "\n"; return 1; }
        char pct[16];
        std::snprintf(pct, sizeof(pct), "[%3d%%] ", static_cast<int>(p.value("percent", 0.0)));
        const std::string detail = p.value("detail", std::string());
        const std::string line = pct + p.value("title", std::string()) + (detail.empty() ? "" : ": " + detail);
        if (line != last) { out << line << std::endl; last = line; }   // L-308: shown at once when redirected
        if (!p.value("busy", false)) {
            if (p.value("state", std::string()) == "ready") return o.devtools ? run_devtools(token, port, out, err) : 0;
            const std::string why = p.value("error", std::string());
            err << "quince: " << (why.empty() ? "setup stopped." : why) << "\n";
            return 1;
        }
    }
}

int run_devtools(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err, uint32_t guest_wait_ms) {
    if (!wait_for_guest(token, port, guest_wait_ms)) {
        err << "quince: the macOS guest did not answer within " << guest_wait_ms / 60000 << " minutes.\n";
        return 255;
    }
    const Heartbeat keep_awake(token, port);
    std::string last;
    const auto j = wsm::api::run_job("/api/devtools/install", json{{"accept_license", true}}, token, kDevtoolsWaitMs, port,
                                     [&](const json& st) {
                                         const std::string stage = st.value("stage", std::string());
                                         if (!stage.empty() && stage != last) { out << stage << std::endl; last = stage; }
                                     });
    if (!j || !j->is_object()) { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
    if (!j->value("ok", false)) { err << "quince: " << j->value("error", std::string("the developer tools install failed")) << "\n"; return 1; }
    out << "Command Line Tools " << j->value("clt", std::string("?")) << " and MacPorts " << j->value("port", std::string("?"))
        << " are installed.\n";
    return 0;
}

int run_xcode_install(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                      std::chrono::milliseconds poll) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::path(o.args.at(0)), ec)) {
        err << "quince: " << o.args.at(0) << " was not found.\n";
        return 1;
    }
    const json body{{"path", absolute_utf8(o.args.at(0))}, {"accept_license", true}, {"ios_platform", true}, {"open_after", false}};
    const auto started = call("POST", "/api/apps/install", token, port, 30000, err, body.dump());
    if (!started) return 255;
    const uint64_t job = started->value("job", 0ull);
    const Heartbeat keep_awake(token, port);   // unpacking Xcode takes up to two hours
    std::string last;
    for (;;) {
        std::this_thread::sleep_for(poll);
        const auto s = call("GET", "/api/apps/install/status", token, port, 30000, err);
        if (!s) return 255;
        if (s->value("job", 0ull) != job) { err << "quince: another install replaced this one.\n"; return 1; }
        const std::string stage = s->value("stage", std::string());
        if (!stage.empty() && stage != last) { out << stage << std::endl; last = stage; }
        if (!s->value("done", false)) continue;
        if (s->value("ok", false)) { out << "Xcode is installed.\n"; return 0; }
        err << "quince: " << s->value("error", std::string("the install failed")) << "\n";
        return 1;
    }
}

std::optional<std::string> read_secret_line(int fd, const std::string& prompt) {
    constexpr int kSignals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};   // each would leave echo off
    struct sigaction old[std::size(kSignals)] {};
    const bool tty = ::isatty(fd) == 1 && ::tcgetattr(fd, &g_saved_tty) == 0;
    if (tty) {
        std::cerr << prompt << std::flush;
        g_tty_fd = fd;
        struct sigaction sa {};
        sa.sa_handler = restore_tty_and_reraise;
        sigemptyset(&sa.sa_mask);
        for (const int s : kSignals) sigaddset(&sa.sa_mask, s);
        for (size_t i = 0; i < std::size(kSignals); ++i) ::sigaction(kSignals[i], &sa, &old[i]);
        struct termios quiet = g_saved_tty;
        quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        ::tcsetattr(fd, TCSAFLUSH, &quiet);
    }
    // One byte at a time: nothing after the line is consumed. At most 4096 bytes (a tty's own
    // line limit), so a redirected stdin without a newline cannot grow memory; such a line is refused.
    std::string line;
    bool ended = false;   // a newline or EOF before 4096 bytes
    for (char c; line.size() < 4096;) {
        const ssize_t n = ::read(fd, &c, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || c == '\n') { ended = true; break; }
        line += c;
    }
    if (tty) {
        ::tcsetattr(fd, TCSAFLUSH, &g_saved_tty);
        for (size_t i = 0; i < std::size(kSignals); ++i) ::sigaction(kSignals[i], &old[i], nullptr);
        std::cerr << "\n";
    }
    if (!ended) return std::nullopt;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

// P4 K1: quinced checks the file and runs the guest step as a job; the password is in the body only.
int keychain_command(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const bool import = o.verb == Verb::KeychainImport;
    const json body = import ? json{{"file", absolute_utf8(o.args.at(0))}, {"password", o.password}} : json::object();
    const auto j = wsm::api::run_job(import ? "/api/keychain/import" : "/api/keychain/unlock", body, token, 5 * 60 * 1000, port);
    if (!j || !j->is_object()) { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
    if (!j->value("ok", false)) { err << "quince: " << j->value("error", std::string("the keychain step failed")) << "\n"; return 1; }
    const std::string result = j->value("result", std::string());
    if (result == "unlocked") out << "The login keychain is unlocked.\n";
    else out << "Imported " << result << ".\n";   // "identity <name>" or "profile <UUID>"
    return 0;
}

// P4 V1: list, take, restore or delete a snapshot of a stopped instance.
int snapshot_command(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    if (o.verb == Verb::Snapshot && o.args.empty()) {
        const auto j = call("GET", "/api/instances/snapshots?name=" + *o.instance, token, port, 60000, err);
        if (!j) return call_failed();
        const auto list = j->contains("snapshots") && (*j)["snapshots"].is_array() ? (*j)["snapshots"] : json::array();
        if (list.empty()) out << *o.instance << " has no snapshots.\n";
        for (const auto& s : list) if (s.is_string()) out << s.get<std::string>() << "\n";
        return 0;
    }
    int status = 0;
    const char* action = o.verb == Verb::Snapshot ? "create" : o.verb == Verb::Restore ? "restore" : "delete";
    const auto j = wsm::api::run_job("/api/instances/snapshot",
                                     json{{"name", *o.instance}, {"snapshot", o.args.at(0)}, {"action", action}}, token,
                                     3 * 60 * 60 * 1000, port, {}, &status);
    if (!j || !j->is_object()) { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
    if (!j->value("ok", false)) { err << "quince: " << j->value("error", std::string("unknown error")) << "\n"; return refused_code(status, j->value("error", std::string())); }
    out << "Done.\n";
    return 0;
}

int run_quit(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
             const std::function<bool()>& daemon_running, std::chrono::milliseconds timeout) {
    // 202 is the answer; no answer at all is fine when wsmacd is already gone.
    const auto reply = wsm::api::request("POST", "/api/quit", token, "{}", 10000, port);
    if (reply.status != 202 && daemon_running()) {
        err << "quince: Quince did not accept the quit request: " << (reply.status ? reply_error(reply) : "no answer") << "\n";
        return 1;
    }
    out << "Shutting macOS down and quitting Quince..." << std::endl;
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (daemon_running()) {
        if (std::chrono::steady_clock::now() >= end) {
            err << "quince: Quince is still running after " << timeout.count() / 1000 << " s.\n";
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<long long>(500, timeout.count())));
    }
    out << "Quince has quit.\n";
    return 0;
}

bool wait_for_guest(const std::string& token, uint16_t port, uint32_t timeout_ms, uint16_t* ssh_port) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    auto next_start = std::chrono::steady_clock::now();
    for (;;) {
        const auto reply = wsm::api::request("GET", "/api/vm/status", token, {}, 5000, port);
        const json j = json::parse(reply.body, nullptr, false);
        if (reply.status == 200 && j.is_object() && j.value("guest_connected", false)) {
            // The guest is the instance wsmacd runs, not necessarily the default one: its port and key.
            wsm::runtime::set_active_instance(j.value("instance", std::string()));
            const auto sp = j.find("ssh_port");   // L-302: that instance's forward, as wsmacd reads it
            if (ssh_port && sp != j.end() && sp->is_number_integer() && sp->get<int>() > 0 && sp->get<int>() <= 65535)
                *ssh_port = static_cast<uint16_t>(sp->get<int>());
            return true;
        }
        // L-228: QEMU stops as "paused" on a WHPX VP exit after the start job ended. Only a new
        // start runs wsmacd's restart for it (ensure_running); once per 30 s at most.
        if (reply.status == 200 && j.is_object() && j.value("state", "") == "paused" &&
            std::chrono::steady_clock::now() >= next_start) {
            next_start = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            wsm::api::run_job("/api/vm/start", json::object(), token, 905000, port);
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<long long>(left, 500)));
    }
}

std::optional<uint16_t> ssh_proxy_port(const std::optional<std::string>& instance, const std::string& token, uint16_t port,
                                       uint32_t timeout_ms, std::ostream& err) {
    if (instance) {
        const auto current = wsm::api::service_instance(token, port);
        if (!current) { err << "quince: Quince's service did not answer.\n"; return std::nullopt; }
        if (*current != *instance) {
            err << "quince: this ssh entry is for " << *instance << ", but Quince works on " << *current
                << ". Run 'quince --set-default " << *instance << "' first.\n";
            return std::nullopt;
        }
    }
    const auto start = wsm::api::run_job("/api/vm/start", json::object(), token, 905000, port);
    if (!start || !start->is_object() || !start->value("ok", false)) { err << "quince: the macOS runtime didn't start.\n"; return std::nullopt; }
    uint16_t ssh_port = 0;
    if (!wait_for_guest(token, port, timeout_ms, &ssh_port) || !ssh_port) { err << "quince: the macOS guest did not answer.\n"; return std::nullopt; }
    return ssh_port;
}

bool guest_still_running(const std::string& token, uint16_t port) {
    const auto reply = wsm::api::request("GET", "/api/vm/status", token, {}, 3000, port);
    const json j = json::parse(reply.body, nullptr, false);
    if (reply.status != 200 || !j.is_object()) return true;
    const std::string state = j.value("state", std::string());
    for (const char* down : {"stopping", "stopped", "paused", "starting", "not_installed"})
        if (state == down) return false;
    return j.value("guest_connected", false);
}

bool heartbeat_once(const std::string& token, uint16_t port) {
    return wsm::api::request("POST", "/api/vm/keepalive", token, {}, 2000, port).status == 200;   // L2: ~Heartbeat joins this call, so a stuck wsmacd delays exit 2 s at most
}

Heartbeat::Heartbeat(std::string token, uint16_t port)
    : thread_([this, token = std::move(token), port] {
          std::unique_lock<std::mutex> lock(mu_);
          do {
              lock.unlock();
              heartbeat_once(token, port);   // a missed beat only shortens the hold; the session goes on
              lock.lock();
          } while (!cv_.wait_for(lock, std::chrono::seconds(30), [this] { return stop_; }));
      }) {}

Heartbeat::~Heartbeat() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

int update_rollback(const char* appimage, std::ostream& err) {
    if (!appimage || appimage[0] != '/') {
        err << "quince: --update --rollback: run it from the installed Quince (APPIMAGE is not set).\n";
        return 1;
    }
    execl(appimage, appimage, "update", "--rollback", static_cast<char*>(nullptr));
    err << "quince: cannot run " << appimage << ": " << std::strerror(errno) << "\n";
    return 1;
}

int run_control(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                const std::vector<wsm::runtime::Share>& shares) {
    switch (o.verb) {
    case Verb::Help:
        out << kUsage;
        return 0;
    case Verb::Version: {
        out << "Quince version: " << wsm::kWsmVersion << "\n";
        // Best effort and quiet: --version works without the service.
        const auto reply = wsm::api::request("GET", "/api/health", token, {}, 2000, port);
        const json j = json::parse(reply.body, nullptr, false);
        if (reply.status == 200 && j.is_object() && j.contains("version") && j["version"].is_string())
            out << "quinced: " << j["version"].get<std::string>() << "\n";
        return 0;
    }
    case Verb::Status: {
        const auto j = call("GET", "/api/vm/status", token, port, 10000, err);
        if (!j) return call_failed();
        out << "State: " << j->value("state", std::string("unknown")) << "\n";
        if (j->contains("ssh_port") && (*j)["ssh_port"].is_number_integer())
            out << "SSH port: " << (*j)["ssh_port"].get<int>() << "\n";
        if (j->contains("gpu_lost") && (*j)["gpu_lost"] == true) out << "Graphics device lost: restart macOS (quince --shutdown, then open an app).\n";
        // Best effort: a wsmacd without /api/forwards just prints nothing here.
        const auto fw = wsm::api::request("GET", "/api/forwards", token, {}, 5000, port);
        const json fj = json::parse(fw.body, nullptr, false);
        if (fw.status == 200 && fj.is_object() && fj.contains("ports") && fj["ports"].is_array() && !fj["ports"].empty()) {
            out << "Forwarded ports:";
            const char* sep = " ";
            for (const auto& p : fj["ports"])
                if (p.is_number_integer()) { out << sep << p.get<int>(); sep = ", "; }
            out << "\n";
        }
        return 0;
    }
    case Verb::Shutdown:
        return stop("/api/vm/stop", token, port, out, err);
    case Verb::Terminate:
        return stop("/api/vm/terminate", token, port, out, err);
    case Verb::PathTool:
        return path_tool(o, shares, out, err);
    case Verb::List:
        return o.usb ? list_usb(token, port, out, err)
             : o.online ? list_versions(token, port, out, err) : list_instances(o.verbose, token, port, out, err);
    case Verb::Unregister:
    case Verb::Export:
    case Verb::Import:
    case Verb::ImportInPlace:
    case Verb::Clone:
        return instance_job(o, token, port, out, err);
    case Verb::Repair:
        return repair(*o.instance, token, port, out, err);
    case Verb::Install:
        return run_install(o, token, port, out, err);
    case Verb::FileAccess:
        return run_file_access(o, token, port, out, err);
    case Verb::KeychainImport:
    case Verb::KeychainUnlock:
        return keychain_command(o, token, port, out, err);
    case Verb::Snapshot:
    case Verb::Restore:
    case Verb::SnapshotDelete:
        return snapshot_command(o, token, port, out, err);
    case Verb::Quit:
        break;   // main runs it: it needs the process check
    case Verb::Devtools: {   // upstream's main: start macOS first, then the job (run_devtools waits for the guest)
        const auto start = wsm::api::run_job("/api/vm/start", json::object(), token, 905000, port);
        if (!start || !start->is_object() || !start->value("ok", false)) {
            err << "quince: the macOS runtime didn't start.\n";
            return 255;
        }
        return run_devtools(token, port, out, err);
    }
    case Verb::XcodeInstall:
        return run_xcode_install(o, token, port, out, err);
    case Verb::SetDefault: {
        const auto j = call("POST", "/api/instances/default", token, port, 30000, err, json{{"name", *o.instance}}.dump());
        if (!j) return call_failed();
        out << *o.instance << " is now the default instance.\n";
        return 0;
    }
    case Verb::MoveStorage:
    case Verb::ResizeDisk:
    case Verb::SetResources:
        return resource_command(o, token, port, out, err);
    case Verb::Diagnostics: {   // P6 U4: quinced writes the archive; this prints where.
        const json body = o.args.empty() ? json::object() : json{{"dir", absolute_utf8(o.args[0])}};
        int status = 0;
        const auto j = wsm::api::run_job("/api/diagnostics/export", body, token, 5 * 60 * 1000, port, {}, &status);
        if (!j || !j->is_object()) { err << "quince: Quince's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
        if (!j->value("ok", false)) { err << "quince: " << j->value("error", std::string("unknown error")) << "\n"; return 1; }
        out << "Saved diagnostics to " << j->value("path", std::string()) << "\n";
        return 0;
    }
    case Verb::Config:
        return config_command(o, token, port, out, err);
    case Verb::Update:
        return update_command(o, token, port, out, err);
    case Verb::Run:
    case Verb::Shell:
    case Verb::SshProxy:
    case Verb::Integrate:
        break;
    }
    err << "quince: this command is not implemented yet.\n";
    return 1;
}

} // namespace wsmac
