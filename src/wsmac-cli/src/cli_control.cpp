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
#include <cstdio>

namespace wsmac {
namespace {

using json = nlohmann::json;

// Long VM routes block until done (wsmacd route timeout 900 s); wait a little longer.
constexpr DWORD kLongTimeoutMs = 905000;

constexpr const char* kUsage =
    "Usage: wsmac [options] [command [args...]]\n"
    "\n"
    "Runs command in the macOS guest, or an interactive login shell when no command is given.\n"
    "\n"
    "Options:\n"
    "  -e, --exec          Run the command without the guest shell interpreting it\n"
    "  --cd <dir>          Start in <dir> (a Windows path, a guest path, or ~)\n"
    "  -u, --user <name>   Run as this guest user\n"
    "  --                  Treat every following word as part of the command\n"
    "\n"
    "Commands:\n"
    "  --status            Show the state of the macOS runtime\n"
    "  -l, --list [-v] [-o]\n"
    "                      List the macOS instances (* = default); -v adds state and macOS,\n"
    "                      -o (--online) lists the macOS versions instead\n"
    "  --unregister <name>  Delete an instance and its disk (stopped, not the default while others exist);\n"
    "                      one added with --import-in-place is only unregistered: its <dir> is kept\n"
    "  --export <name> <file.tar>\n"
    "                      Write a stopped instance to a tar. It holds the whole macOS disk (account,\n"
    "                      files, the auto-login password obfuscated in /etc/kcpassword) and vm.toml\n"
    "                      (host paths, the MAC address): keep exports private, as you would the PC\n"
    "  --import <name> <file.tar> [<dir>]\n"
    "                      Add an exported instance as <name>; then run --repair <name>\n"
    "  --import-in-place <name> <dir>\n"
    "                      Register an instance whose files are already in <dir>;\n"
    "                      --unregister never deletes <dir> or its files\n"
    "  --repair <name>     Set up WSMac's macOS account in an instance again\n"
    "  --install [--version <macOS>] [--name <name>] --accept-license\n"
    "                      Install macOS (default tahoe) without the setup window; --accept-license\n"
    "                      accepts Apple's macOS licence; --name is needed once an instance exists;\n"
    "                      --allow-unsupported installs a listed version not supported yet (testing)\n"
    "  --set-default <name>\n"
    "                      Make <name> the default instance (no macOS may be running)\n"
    "  --move-storage <folder> | --resume | --rollback | --delete-old\n"
    "                      Move WSMac's storage (all instances, macOS stopped) to <folder>;\n"
    "                      --delete-old frees the old copy after macOS started from the new one\n"
    "  --resize-disk <size> [--restart]\n"
    "                      Make the selected instance's disk larger (such as 160G or 1T)\n"
    "  --set-resources [--memory <size>] [--cpus <n>] [--restart]\n"
    "                      Change memory and cores; without --restart they apply at the next start\n"
    "  --shutdown          Shut the guest down and stop the runtime\n"
    "  --terminate         Stop the runtime at once, without a guest shutdown\n"
    "  --path [-u|-w|-m] <path>\n"
    "                      Convert a path: -u Windows to guest (default), -w guest to Windows,\n"
    "                      -m guest to Windows with forward slashes\n"
    "  --ssh-proxy         Relay stdin/stdout to the guest SSH port (for ssh ProxyCommand)\n"
    "  --integrate [--remove]\n"
    "                      Add (or remove) the Windows Terminal profile and the SSH config entry\n"
    "  --enable-file-access, --disable-file-access\n"
    "                      Open the macOS setting that lets wsmac read your shared folders\n"
    "                      (Privacy & Security > Full Disk Access for remote logins)\n"
    "                      and wait until you change it\n"
    "  --version           Show version information\n"
    "  --help              Show this help\n";

// The JSON reply of a call, or nothing after printing why to err.
std::optional<json> call(const std::string& method, const std::string& path, const std::string& token, uint16_t port,
                         DWORD timeout_ms, std::ostream& err, const std::string& body = {}) {
    const auto reply = wsm::api::request(method, path, token, body, timeout_ms, port);
    if (reply.status == 0) {
        err << "wsmac: WSMac's service is not answering on 127.0.0.1:" << port << ".\n";
        return std::nullopt;
    }
    if (reply.status == 401) {
        err << "wsmac: WSMac's service rejected the API token.\n";
        return std::nullopt;
    }
    json j = json::parse(reply.body, nullptr, false);
    if (reply.status != 200 || !j.is_object()) {
        const std::string why = j.is_object() && j.contains("error") && j["error"].is_string()
                                    ? j["error"].get<std::string>()
                                    : "HTTP " + std::to_string(reply.status);
        err << "wsmac: " << path << " failed: " << why << "\n";
        return std::nullopt;
    }
    return j;
}

int stop(const std::string& path, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    // /api/vm/stop is a job (P1 C3); /api/vm/terminate answers at once. run_job takes both.
    const auto j = wsm::api::run_job(path, json::object(), token, kLongTimeoutMs, port);
    if (!j) {
        err << "wsmac: WSMac's service is not answering on 127.0.0.1:" << port << ", or " << path << " did not finish.\n";
        return 1;
    }
    if (!j->is_object() || !j->value("ok", false)) {
        err << "wsmac: " << path << " failed: " << j->value("error", std::string("unknown error")) << "\n";
        return 1;
    }
    out << "The macOS runtime is stopped.\n";
    return 0;
}

int path_tool(const Options& o, const std::vector<wsm::runtime::Share>& shares, std::ostream& out, std::ostream& err) {
    const std::wstring& mode = o.args.at(0);
    const std::wstring& input = o.args.at(1);
    if (mode == L"-u") {
        if (const auto guest = wsm::runtime::windows_to_guest(shares, input)) { out << *guest << "\n"; return 0; }
    } else if (auto win = wsm::runtime::guest_to_windows(shares, to_utf8(input))) {
        if (mode == L"-m") std::replace(win->begin(), win->end(), L'\\', L'/');
        out << to_utf8(*win) << "\n";
        return 0;
    }
    err << "wsmac --path: " << wsm::runtime::not_shared_message(to_utf8(input)) << "\n";
    return 1;
}

// Text after the column; at least one space even for a long value.
std::string column(const std::string& text, size_t width) {
    return text + std::string(text.size() < width ? width - text.size() : 1, ' ');
}

int list_instances(bool verbose, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto j = call("GET", "/api/instances", token, port, 30000, err);
    if (!j) return 1;
    const std::string def = j->value("default", std::string());
    const auto items = j->contains("instances") && (*j)["instances"].is_array() ? (*j)["instances"] : json::array();
    if (items.empty()) { out << "No macOS instance is installed yet.\n"; return 0; }
    if (verbose) out << "  " << column("NAME", 16) << column("STATE", 11) << "MACOS\n";
    for (const auto& i : items) {
        if (!i.is_object()) continue;
        const std::string name = i.value("name", std::string());
        out << (name == def ? "* " : "  ");
        if (!verbose) { out << name << "\n"; continue; }
        std::string state = i.value("state", std::string("unknown"));
        if (!state.empty()) state[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(state[0])));
        out << column(name, 16) << column(state, 11) << i.value("macos", std::string()) << "\n";
    }
    return 0;
}

int list_versions(const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    const auto j = call("GET", "/api/versions", token, port, 30000, err);
    if (!j) return 1;
    out << "  " << column("NAME", 11) << "FRIENDLY NAME\n";
    if (j->contains("versions") && (*j)["versions"].is_array())
        for (const auto& v : (*j)["versions"]) {
            if (!v.is_object()) continue;
            out << "  " << column(v.value("slug", std::string()), 11) << v.value("name", std::string())
                << (v.value("supported", false) ? "" : " (not supported yet)") << "\n";
        }
    return 0;
}

std::string absolute_utf8(const std::wstring& p) {
    std::error_code ec;
    const auto a = std::filesystem::absolute(std::filesystem::path(p), ec);
    return to_utf8(ec ? p : a.wstring());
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
    const auto j = wsm::api::run_job(path, body, token, 36000000, port);   // an export of a large disk takes hours
    if (!j || !j->is_object()) { err << "wsmac: WSMac's service is not answering on 127.0.0.1:" << port << ".\n"; return 1; }
    if (!j->value("ok", false)) { err << "wsmac: " << j->value("error", std::string("unknown error")) << "\n"; return 1; }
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
        if (!cur) return 1;
        path = "/api/settings/resources";
        body = {{"cpus", o.cpus.value_or(cur->value("cpus", 0))}, {"memory_mib", o.memory_mib.value_or(cur->value("memory_mib", 0ull))},
                {"restart", o.restart}};
    }
    const auto j = wsm::api::run_job(path, body, token, 36000000, port);   // a copy of a large disk takes hours
    if (!j || !j->is_object()) { err << "wsmac: WSMac's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; }
    if (!j->value("ok", false)) {
        if (j->value("cancelled", false)) { err << "wsmac: no folder was chosen.\n"; return 1; }
        const std::string why = j->value("error", std::string("unknown error"));
        err << "wsmac: " << why << "\n";
        return why == "Busy, try again." ? 5 : 1;
    }
    if (j->value("warn_overcommit", false))
        err << "wsmac: warning: the disk can now grow larger than the free space on its drive. If the drive fills up, macOS pauses.\n";
    if (o.verb == Verb::MoveStorage && o.storage_action == "delete-old")
        out << "The old copy was deleted (" << j->value("freed_bytes", 0ull) / 1000000000ull << " GB freed).\n";
    else if (o.verb == Verb::MoveStorage && o.storage_action == "rollback")
        out << "The move was rolled back. The storage stays where it was.\n";
    else if (o.verb == Verb::MoveStorage && j->value("same_volume", false))   // L-321: a rename leaves no old copy
        out << "The storage is now in " << j->value("path", std::string()) << ".\n";
    else if (o.verb == Verb::MoveStorage)
        out << "The storage is now in " << j->value("path", std::string())
            << ". Start macOS once, then run wsmac --move-storage --delete-old to free the old copy.\n";
    else if (j->value("applies", std::string()) == "now")
        out << "Done. macOS was restarted with the new settings.\n";
    else
        out << "Saved. It applies the next time macOS starts" << (j->value("restart_needed", false) ? " (add --restart to restart now)" : "") << ".\n";
    return 0;
}

int repair(const std::string& name, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err) {
    if (!call("POST", "/api/setup/repair", token, port, 30000, err, json{{"vm", name}}.dump())) return 1;
    std::string last;
    for (;;) {
        Sleep(2000);
        const auto p = call("GET", "/api/setup/progress", token, port, 10000, err);
        if (!p) return 1;
        const std::string line = p->value("title", std::string()) + " " + p->value("detail", std::string());
        if (line != last) { out << line << std::endl; last = line; }   // L-308: shown at once when redirected
        if (!p->value("busy", false)) {
            if (p->value("state", std::string()) == "ready") return 0;
            err << "wsmac: " << p->value("error", std::string("the repair failed")) << "\n";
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
    out << "File access for wsmac (Full Disk Access for remote logins): " << *now << "\n";
    if (*now == want) return 0;
    if (o.file_access_on)
        out << "This lets any SSH login to the Mac read all of its files. Only this PC can log in, with WSMac's key.\n";
    if (!call("POST", "/api/settings/file-access/open", token, port, 35000, err, "{}")) return 1;
    out << "Opened System Settings in macOS.\n" << wsm::runtime::file_access_steps(o.file_access_on) << "\n"
        << "Waiting for the change..." << std::endl;
    for (int i = 0; i < polls; ++i) {
        std::this_thread::sleep_for(poll);
        now = state();
        if (!now) return 255;
        if (*now == want) {
            out << "File access for wsmac: " << *now << "\n";
            return 0;
        }
    }
    out << "File access for wsmac is still " << *now << ". Run this command again after changing the setting.\n";
    return 1;
}

int run_install(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                const std::atomic<bool>* cancelled, std::chrono::milliseconds poll) {
    if (!o.accept_license) {
        err << "wsmac: installing macOS needs Apple's macOS Software License Agreement:\n"
               "  https://www.apple.com/legal/sla/\n"
               "Read it, then run the command again with --accept-license to accept it.\n";
        return 3;
    }
    auto unreachable = [&] { err << "wsmac: WSMac's service is not answering on 127.0.0.1:" << port << ".\n"; return 255; };
    // The instance: --name, or the default one (wsmacd's choice) while none exists yet.
    const auto list = wsm::api::request("GET", "/api/instances", token, {}, 30000, port);
    if (list.status == 0) return unreachable();
    const json lj = json::parse(list.body, nullptr, false);
    if (list.status != 200 || !lj.is_object()) { err << "wsmac: /api/instances failed: " << reply_error(list) << "\n"; return 1; }
    const json items = lj.contains("instances") && lj["instances"].is_array() ? lj["instances"] : json::array();
    if (!o.instance && !items.empty()) {
        err << "wsmac: a macOS instance exists already; name the new one with --name <name>.\n";
        return 2;
    }
    for (const auto& i : items)
        if (o.instance && i.is_object() && i.value("name", std::string()) == *o.instance && i.value("ready", false)) {
            err << "wsmac: " << *o.instance << " is already installed.\n";
            return 2;
        }
    json body{{"license_accepted", true}, {"macos", o.macos}, {"via", "wsmac --install --accept-license"}};
    if (o.instance) body["instance"] = *o.instance;
    if (o.allow_unsupported) body["allow_unsupported"] = true;
    const auto begin = wsm::api::request("POST", "/api/setup/begin", token, body.dump(), 30000, port);
    if (begin.status == 0) return unreachable();
    if (begin.status != 200) {
        const std::string why = reply_error(begin);
        err << "wsmac: " << why << "\n";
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
            Sleep(static_cast<DWORD>(std::min<long long>(50, (poll - waited).count())));
        }
        const auto r = wsm::api::request("GET", "/api/setup/progress", token, {}, 10000, port);
        if (r.status == 0) return unreachable();
        const json p = json::parse(r.body, nullptr, false);
        if (r.status != 200 || !p.is_object()) { err << "wsmac: /api/setup/progress failed: " << reply_error(r) << "\n"; return 1; }
        char pct[16];
        std::snprintf(pct, sizeof(pct), "[%3d%%] ", static_cast<int>(p.value("percent", 0.0)));
        const std::string detail = p.value("detail", std::string());
        const std::string line = pct + p.value("title", std::string()) + (detail.empty() ? "" : ": " + detail);
        if (line != last) { out << line << std::endl; last = line; }   // L-308: shown at once when redirected
        if (!p.value("busy", false)) {
            if (p.value("state", std::string()) == "ready") return 0;
            const std::string why = p.value("error", std::string());
            err << "wsmac: " << (why.empty() ? "setup stopped." : why) << "\n";
            return 1;
        }
    }
}

bool wait_for_guest(const std::string& token, uint16_t port, uint32_t timeout_ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    auto next_start = std::chrono::steady_clock::now();
    for (;;) {
        const auto reply = wsm::api::request("GET", "/api/vm/status", token, {}, 5000, port);
        const json j = json::parse(reply.body, nullptr, false);
        if (reply.status == 200 && j.is_object() && j.value("guest_connected", false)) {
            // The guest is the instance wsmacd runs, not necessarily the default one: its port and key.
            wsm::runtime::set_active_instance(j.value("instance", std::string()));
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
        Sleep(static_cast<DWORD>(std::min<long long>(left, 500)));
    }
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

int run_control(const Options& o, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err,
                const std::vector<wsm::runtime::Share>& shares) {
    switch (o.verb) {
    case Verb::Help:
        out << kUsage;
        return 0;
    case Verb::Version: {
        out << "WSMac version: " << wsm::kWsmVersion << "\n";
        // Best effort and quiet: --version works without the service.
        const auto reply = wsm::api::request("GET", "/api/health", token, {}, 2000, port);
        const json j = json::parse(reply.body, nullptr, false);
        if (reply.status == 200 && j.is_object() && j.contains("version") && j["version"].is_string())
            out << "wsmacd: " << j["version"].get<std::string>() << "\n";
        return 0;
    }
    case Verb::Status: {
        const auto j = call("GET", "/api/vm/status", token, port, 10000, err);
        if (!j) return 1;
        out << "State: " << j->value("state", std::string("unknown")) << "\n";
        if (j->contains("ssh_port") && (*j)["ssh_port"].is_number_integer())
            out << "SSH port: " << (*j)["ssh_port"].get<int>() << "\n";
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
        return o.online ? list_versions(token, port, out, err) : list_instances(o.verbose, token, port, out, err);
    case Verb::Unregister:
    case Verb::Export:
    case Verb::Import:
    case Verb::ImportInPlace:
        return instance_job(o, token, port, out, err);
    case Verb::Repair:
        return repair(*o.instance, token, port, out, err);
    case Verb::Install:
        return run_install(o, token, port, out, err);
    case Verb::FileAccess:
        return run_file_access(o, token, port, out, err);
    case Verb::SetDefault: {
        const auto j = call("POST", "/api/instances/default", token, port, 30000, err, json{{"name", *o.instance}}.dump());
        if (!j) return 1;
        out << *o.instance << " is now the default instance.\n";
        return 0;
    }
    case Verb::MoveStorage:
    case Verb::ResizeDisk:
    case Verb::SetResources:
        return resource_command(o, token, port, out, err);
    case Verb::Run:
    case Verb::Shell:
    case Verb::SshProxy:
    case Verb::Integrate:
        break;
    }
    err << "wsmac: this command is not implemented yet.\n";
    return 1;
}

} // namespace wsmac
