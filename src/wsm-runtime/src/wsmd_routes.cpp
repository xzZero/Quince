// quinced's API routes on the ApiRouter (P1 Task A5a): the core group. Bodies are JSON objects
// (schema: docs/superpowers/plans/2026-12-06-P1-security.md). The interop (P2), desktop (P3) and
// instances (P4) groups are in wsmd_routes_{interop,desktop,instances}.cpp, built by their phase; the
// storage group (P3 D1) is in wsmd_routes_storage.cpp, registered at the end of register_wsmd_routes.
#include "wsm/conf_file.hpp"
#include "wsm/wsmd_routes.hpp"
#include "wsmd_routes_internal.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/gpu_choice.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/vm_paths.hpp"

#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/drive_kind.hpp"
#include "wsm/file_access.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/integrate.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/http_message.hpp"
#include "wsm/log_file.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/version.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/update_check.hpp"
#include "wsm/resource_change.hpp"

#include <fcntl.h>
#include <sys/utsname.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <iterator>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// Every handler has the router's (request, body) signature; many use neither.
#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace wsm::runtime {
namespace {

using wsm::http::Handler;
using wsm::http::HttpRequest;
using wsm::http::HttpResponse;
using json = nlohmann::json;
using namespace std::chrono_literals;

using namespace routes_internal;   // kDefault, busy_response, read_file_text

HttpResponse http_response(int code, const std::string& /*reason*/, const std::string& body,
                           const std::string& content_type = "application/json") {
    return HttpResponse{code, body, content_type, {}};
}


std::string json_escape_str(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out.append(2, '\\'); break;
            case '\n': out += "\\n"; break;
            case '\r': break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

// The shares as the API shows them (TD-06, owner's policy of 2026-12-07):
// {"ok":true,"shares":[{"path","mode","name","drive"}],"default":<path>}; "drive" is the whole
// filesystem ("/"). "name" is the share's folder in macOS, "" when it isn't served now.
HttpResponse shares_reply(const WsmdContext& ctx) {
    const std::filesystem::path root(ctx.root);
    const auto entries = load_shares(root);
    const auto served = effective_shares(entries);
    const auto u8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    json list = json::array();
    for (const auto& e : entries) {
        std::string name;
        for (const auto& s : served)
            if (s.root == e.path.lexically_normal() || s.root / "" == e.path.lexically_normal()) name = s.name;
        list.push_back({{"path", u8(e.path)}, {"mode", drive_access_name(e.access)}, {"name", name}, {"drive", is_drive_root(e.path)}, {"warn_write", share_needs_write_warning(e.path)}});
    }
    return wsm::http::json_response(200, {{"ok", true}, {"shares", list}, {"default", u8(default_share_folder(root))}});
}

// quince.conf with the [proxy] credentials (user:password@ in a proxy URL) replaced by <redacted>.
std::string redact_config(const std::string& text) {
    static const std::regex userinfo("[^\\s;=,@]+@");
    std::istringstream in(text);
    std::string out;
    bool proxy = false;
    for (std::string line; std::getline(in, line);) {
        const auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] == '[') proxy = line.find("[proxy]") == first;
        out += (proxy ? std::regex_replace(line, userinfo, "<redacted>@") : line) + "\n";
    }
    return out;
}

// Where a diagnostics archive goes when the request names no folder: ~/Downloads, else HOME.
std::filesystem::path default_report_dir() {
    std::error_code ec;
    const char* home = std::getenv("HOME");
    const std::filesystem::path h = home && *home ? home : "/";
    return std::filesystem::is_directory(h / "Downloads", ec) ? h / "Downloads" : h;
}

// Each line through redact_log_line (tokens, passwords, share URLs).
std::string redact_text(const std::string& text) {
    std::istringstream in(text);
    std::string out;
    for (std::string line; std::getline(in, line);) out += redact_log_line(line) + "\n";
    return out;
}

// The diagnostics archive (P6 U4), built from an allow-list (never a deny-list): version.txt
// (Quince's version, the kernel), system.json (distro, CPU, RAM, GPU), setup.json (the setup
// state and its error), quince.conf ([proxy] credentials redacted), the selected instance's
// vm.toml, logs/*.log* and that instance's qemu.log, and quinced's journal; all text redacted.
// Nothing under runtime/config (tokens, guest keys and passwords) is read. Written with
// /usr/bin/tar (no shell) to <out_dir>/quince-diagnostics-<UTC time>.tar.gz, 0600.
bool export_diagnostics(const std::string& root, const std::filesystem::path& out_dir, const ProvSnapshot& setup,
                        std::string& out_path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path logs = fs::path(root) / "logs";
    std::string hex;
    if (!wsm::core::ensure_private_dir(logs) || !wsm::core::random_hex(8, hex)) return false;
    const fs::path stage = fs::path(root) / "cache" / "tmp" / ("diagnostics-" + hex);
    if (!wsm::core::ensure_private_dir(stage)) return false;
    const auto read = [](const fs::path& p) {
        // O_NOFOLLOW: a link planted in logs/ never pulls in the file it points to; O_NONBLOCK: a
        // FIFO there never hangs the export (only a regular file is read, below).
        const int fd =
            wsm::core::secret_detail::open_retry(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        std::string data;
        struct stat st{};
        if (fd < 0) return data;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            char buf[65536];
            for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) != 0;) {
                if (n < 0) { if (errno == EINTR) continue; break; }
                data.append(buf, static_cast<size_t>(n));
            }
        }
        ::close(fd);
        return data;
    };
    bool ok = true;
    for (const auto& e : fs::directory_iterator(logs, ec)) {
        const std::string name = e.path().filename().string();
        if (name.find(".log") == std::string::npos || !e.is_regular_file(ec) || e.is_symlink(ec)) continue;
        ok = ok && wsm::core::write_secret_file(stage / "logs" / name, redact_text(read(e.path())));
    }
    const VmPaths vm = active_vm(root);
    if (const auto qemu = read(qemu_log_path(vm.vm_dir().string())); !qemu.empty())
        ok = ok && wsm::core::write_secret_file(stage / "logs" / "qemu.log", redact_text(qemu));
    utsname u{};
    ::uname(&u);
    ok = ok && wsm::core::write_secret_file(stage / "version.txt", std::string("Quince ") + wsm::kWsmVersion + "\nkernel " +
                                            u.release + " " + u.version + " " + u.machine + "\n");
    ok = ok && wsm::core::write_secret_file(stage / "system.json", wsm::core::host_report_to_json(wsm::core::probe_host_system(root)));
    ok = ok && wsm::core::write_secret_file(stage / "setup.json", redact_text(json{
        {"instance", vm.name}, {"state", prov_state_name(setup.state)}, {"percent", setup.percent},
        {"title", setup.title}, {"detail", setup.detail}, {"error", setup.error}}.dump(2, ' ', false, json::error_handler_t::replace)));
    if (const auto conf = read(wsmac_config_path()); !conf.empty())
        ok = ok && wsm::core::write_secret_file(stage / "quince.conf", redact_config(conf));
    if (const auto toml = read(vm.vm_toml()); !toml.empty())
        ok = ok && wsm::core::write_secret_file(stage / "vm.toml", redact_text(toml));
    {   // quinced's own stderr (the systemd user journal), best effort: a host without one adds nothing.
        const fs::path raw = stage / "journal.raw";
        const int jfd = ::open(raw.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        SpawnOptions jo;
        jo.stdio = {-1, jfd, jfd};
        const pid_t jp = jfd < 0 ? -1 : spawn_owned({"/usr/bin/journalctl", "--user", "-u", wsm::product::kDaemonUnit, "-n", "300",
                                                     "--no-pager", "-o", "short-iso"}, jo);
        if (jfd >= 0) ::close(jfd);
        const auto jrc = jp < 0 ? std::nullopt : wait_owned(jp, std::chrono::seconds(10));
        if (jp >= 0 && !jrc) kill_owned(jp, std::chrono::milliseconds(200));
        if (jrc == 0) ok = ok && wsm::core::write_secret_file(stage / "logs" / "quinced-journal.log", redact_text(read(raw)));
        fs::remove(raw, ec);
    }
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&now, &utc);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%SZ", &utc);
    fs::path out = out_dir / (std::string("quince-diagnostics-") + stamp + ".tar.gz");
    for (int i = 1; fs::exists(out, ec); ++i) out = out_dir / (std::string("quince-diagnostics-") + stamp + "-" + std::to_string(i) + ".tar.gz");
    // tar writes into the existing file and keeps its mode, so the archive is 0600 from the start.
    const int made = ok ? ::open(out.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    if (made >= 0) ::close(made);
    std::vector<std::string> tar_unset = kHeadlessUnsetEnv;   // and options a user's environment could add to tar
    tar_unset.insert(tar_unset.end(), {"TAR_OPTIONS", "POSIXLY_CORRECT"});
    const pid_t pid = made < 0 ? -1 : spawn_owned({"/usr/bin/tar", "-czf", out.string(), "-C", stage.string(), "."}, {.env = {{"LC_ALL", "C"}}, .unset_env = tar_unset});
    const auto rc = pid < 0 ? std::nullopt : wait_owned(pid, std::chrono::minutes(2));
    if (pid >= 0 && !rc) kill_owned(pid, std::chrono::milliseconds(200));
    fs::remove_all(stage, ec);
    if (rc != 0) {
        if (made >= 0) fs::remove(out, ec);
        return false;
    }
    out_path = out.string();
    return true;
}

// systemctl --user <args> quinced.service, no shell; its exit code (-1: not run or timed out).
int systemctl_user(const std::vector<std::string>& args) {
    std::vector<std::string> argv = {"/usr/bin/systemctl", "--user"};
    argv.insert(argv.end(), args.begin(), args.end());
    argv.push_back(wsm::product::kDaemonUnit);
    const pid_t pid = spawn_owned(argv);
    // 8 s plus the kill grace stays inside the calling route's 10 s timeout (kDefault).
    const auto rc = pid < 0 ? std::nullopt : wait_owned(pid, std::chrono::seconds(8));
    if (pid >= 0 && !rc) kill_owned(pid, std::chrono::milliseconds(200));
    return rc.value_or(-1);
}

bool configure_startup(WsmdContext& ctx, bool on) {
    return ctx.configure_startup ? ctx.configure_startup(on) : systemctl_user({on ? "enable" : "disable", "--quiet"}) == 0;
}

// ctx.guest_command, else guest_exec over the guest's ssh while the guest link is connected; -1 when not.
int run_guest_command(WsmdContext& ctx, const std::string& command, std::string* out, uint32_t timeout_ms = 20000) {
    BusyGuard busy(ctx.guest_busy);   // P2-JOBS: a long command keeps the VM awake
    if (ctx.guest_command) return ctx.guest_command(command, out);
    if (!ctx.guest_link.connected()) return -1;
    const int rc = guest_exec(guest_ssh_for_root(ctx.root), command, timeout_ms, out);
    ctx.guest_link.note_activity();
    return rc;
}

// ctx.open_file, else the desktop's default handler (xdg-open, detached); false without a display.
bool open_with_default(WsmdContext& ctx, const std::filesystem::path& p) {
    if (ctx.open_file) return ctx.open_file(p);
    if (!std::getenv("WAYLAND_DISPLAY") && !std::getenv("DISPLAY")) return false;
    return spawn_detached({"/usr/bin/xdg-open", p.string()}) > 0;
}

// argv without a shell (3 s); its exit code, -1 when it did not run.
// Its output (a few bytes) is read after it exits, so it cannot fill the pipe.
int run_capture(const std::vector<std::string>& argv, std::string* out,
                std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    int fd = -1;
    SpawnOptions o;
    o.stdout_read = &fd;
    const pid_t pid = spawn_owned(argv, o);
    if (pid < 0) return -1;
    const auto rc = wait_owned(pid, timeout);
    if (!rc) kill_owned(pid, std::chrono::milliseconds(200));
    if (out) {
        out->clear();
        char buf[4096];
        for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) != 0;) {
            if (n < 0) { if (errno == EINTR) continue; break; }
            out->append(buf, static_cast<size_t>(n));
        }
    }
    ::close(fd);
    return rc.value_or(-1);
}

// ctx.gsettings, else /usr/bin/gsettings <args>.
int run_gsettings(WsmdContext& ctx, const std::vector<std::string>& args, std::string* out,
                  std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    if (ctx.gsettings) return ctx.gsettings(args, out);
    std::vector<std::string> argv = {ctx.gsettings_bin.empty() ? "/usr/bin/gsettings" : ctx.gsettings_bin};
    argv.insert(argv.end(), args.begin(), args.end());
    return run_capture(argv, out, timeout);
}

// Why the dash could not be read or changed. quinced started outside a desktop session (a plain systemd --user start) has no
// session bus, so gsettings cannot work (L-327).
std::string dash_error() {
    return std::getenv("DBUS_SESSION_BUS_ADDRESS") ? "Couldn't change the dash. GNOME Shell's settings aren't available."
        : "Quince can't reach your desktop session, so it can't change the dash. Open Quince from your desktop session.";
}

// GNOME's accent-color name as a palette colour (the nine presets of the Appearance page); GNOME's own default blue
// (#3584e4) otherwise (final review M1).
std::string gnome_accent(WsmdContext& ctx) {
    static const std::vector<std::pair<std::string, std::string>> palette = {
        {"blue", "#3584e4"}, {"teal", "#2190a4"}, {"green", "#3a944a"}, {"yellow", "#c88800"}, {"orange", "#ed5b00"},
        {"red", "#e62d42"}, {"pink", "#d56199"}, {"purple", "#9141ac"}, {"slate", "#6f8396"}};
    std::string out;
    if (run_gsettings(ctx, {"get", "org.gnome.desktop.interface", "accent-color"}, &out) != 0) return "#3584e4";
    for (const auto& [name, hex] : palette) if (out.find("'" + name + "'") != std::string::npos) return hex;
    return "#3584e4";
}

} // namespace

HostProxy host_proxy_for(WsmdContext& ctx) {
    // M3: up to 4 gsettings reads of 2 s each, from exclusive routes the Settings page calls often: reuse a recent one.
    static std::mutex mu;
    static const WsmdContext* who = nullptr;
    static std::chrono::steady_clock::time_point at;
    static HostProxy cached;
    std::lock_guard<std::mutex> l(mu);
    const auto now = std::chrono::steady_clock::now();
    if (who == &ctx && now - at < ctx.host_proxy_ttl) return cached;
    cached = read_host_proxy([&ctx](const std::vector<std::string>& args) {
        std::string out;
        return run_gsettings(ctx, args, &out, std::chrono::seconds(2)) == 0 ? out : std::string();
    });
    who = &ctx;
    at = now;
    return cached;
}

bool auto_start_enabled(WsmdContext& ctx) {
    return ctx.auto_start_enabled ? ctx.auto_start_enabled() : systemctl_user({"is-enabled", "--quiet"}) == 0;
}

// Auto-update (0.3.0). The check is one GET of GitHub's release list with a generic User-Agent; the install is
// the AppRun verb `update`, which alone downloads and verifies (gpgv, SHA-256) before anything is replaced.
namespace {

constexpr const char* kReleasesApi = "https://api.github.com/repos/xzZero/Quince/releases";
constexpr const char* kUpdatingText = "Quince is updating, try again in a minute.";

// The host proxy for curl, wget and the AppRun verb, as the Manager shows it (proxy.mode, else GNOME).
std::vector<std::pair<std::string, std::string>> update_proxy_env(WsmdContext& ctx) {
    const auto cfg = load_wsmac_config(wsmac_config_path());
    const auto eff = effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, [&ctx] { return host_proxy_for(ctx); });
    std::vector<std::pair<std::string, std::string>> env;
    if (!eff.https.empty()) env.emplace_back("https_proxy", "http://" + eff.https);
    std::string bypass;
    for (const auto& b : eff.bypass) bypass += (bypass.empty() ? "" : ",") + b;
    if (!env.empty() && !bypass.empty()) env.emplace_back("no_proxy", bypass);
    return env;
}

// curl, else wget, into a file under the data root (no pipe to fill), 20 s, no redirect: only api.github.com answers.
// -q / --no-config: the user's ~/.curlrc or ~/.wgetrc never changes what is sent or where.
// The body is capped at 8 MiB; a redirect's body is no release list, so the check reports an error.
int fetch_default(WsmdContext& ctx, const std::string& url, std::string* body) {
    namespace fs = std::filesystem;
    const std::string ua = std::string("Quince/") + wsm::kWsmVersion;
    const std::string tmp = (fs::path(ctx.root) / "update-fetch.tmp").string();
    std::vector<std::string> argv;
    std::error_code ec;
    if (fs::exists("/usr/bin/curl", ec))
        argv = {"/usr/bin/curl", "-q", "-fsS", "--proto", "=https", "--max-time", "20", "-A", ua, "-o", tmp, url};   // no redirect followed
    else if (fs::exists("/usr/bin/wget", ec))
        argv = {"/usr/bin/wget", "--no-config", "-q", "--https-only", "--max-redirect=0", "--tries=1", "--timeout=20", "-U", ua, "-O", tmp, url};
    else return -1;
    SpawnOptions o;
    o.env = update_proxy_env(ctx);
    const pid_t pid = spawn_owned(argv, o);
    const auto rc = pid < 0 ? std::nullopt : wait_owned(pid, std::chrono::seconds(30));
    if (pid >= 0 && !rc) kill_owned(pid, std::chrono::milliseconds(200));
    if (rc && *rc == 0 && fs::file_size(tmp, ec) <= (8u << 20)) *body = read_file_text(tmp);
    fs::remove(tmp, ec);
    return rc.value_or(-1);
}

std::filesystem::path installed_appimage(const WsmdContext& ctx) {
    if (!ctx.appimage.empty()) return ctx.appimage;
    const char* a = std::getenv("APPIMAGE");
    return a && *a == '/' ? std::filesystem::path(a) : std::filesystem::path();
}

int run_updater_default(WsmdContext& ctx, const std::vector<std::string>& args) {
    const auto img = installed_appimage(ctx);
    if (img.empty()) return -1;
    std::vector<std::string> argv = {img.string(), "update"};
    argv.insert(argv.end(), args.begin(), args.end());
    SpawnOptions o;   // its output goes to quinced's journal
    o.env = update_proxy_env(ctx);
    const pid_t pid = spawn_owned(argv, o);
    // Three downloads of up to 30 minutes each (AppRun's curl --max-time), then the checks.
    const auto rc = pid < 0 ? std::nullopt : wait_owned(pid, std::chrono::hours(2));
    if (pid >= 0 && !rc) kill_owned(pid, std::chrono::seconds(2));
    return rc.value_or(-1);
}

std::filesystem::path update_state_file(const WsmdContext& ctx) { return std::filesystem::path(ctx.root) / "update.json"; }

// The stored state (a missing or damaged file: a fresh one) plus what is true now: the running version,
// "available" (only a version above it) and "staged" (.update/ready beside the installed AppImage).
json update_status(const WsmdContext& ctx) {
    json st = json::parse(read_file_text(update_state_file(ctx).string()), nullptr, false);
    if (!st.is_object()) st = json::object();
    const auto str = [&st](const char* k) { return st.contains(k) && st[k].is_string() ? st[k].get<std::string>() : std::string(); };
    json out{{"last_check", st.contains("last_check") && st["last_check"].is_number_integer() ? st["last_check"].get<int64_t>() : 0},
             {"current", wsm::kWsmVersion}, {"latest", str("latest")}, {"page_url", str("page_url")},
             {"is_signed", st.contains("is_signed") && st["is_signed"] == true},
             {"error", st.contains("error") && st["error"].is_string() ? st["error"] : json()}};
    out["available"] = is_valid_version(out["latest"].get<std::string>()) && compare_versions(out["latest"].get<std::string>(), wsm::kWsmVersion) > 0;
    const auto img = installed_appimage(ctx);
    std::error_code ec;
    out["staged"] = !img.empty() && std::filesystem::is_symlink(img.parent_path() / ".update" / "ready", ec);
    return out;
}

bool write_update_state(const WsmdContext& ctx, const json& st) {
    const auto file = update_state_file(ctx);
    const auto tmp = file.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!(f << st.dump())) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, file, ec);
    return !ec;
}

} // namespace

ApplyResult apply_staged_update(WsmdContext& ctx) {
    static std::mutex mu;   // the install job and quinced's 10-minute loop
    std::lock_guard<std::mutex> lock(mu);
    const auto img = installed_appimage(ctx);
    std::error_code ec;
    const auto v = img.empty() ? std::filesystem::path() : std::filesystem::read_symlink(img.parent_path() / ".update" / "ready", ec);
    if (ec || v.empty() || !is_valid_version(v.string())) return ApplyResult::None;
    if (wsm::runtime::running_instance(ctx.root)) return ApplyResult::Held;   // N4: no hold at all while macOS runs
    const auto release = [&ctx](ApplyResult r) { ctx.runtime.block_starts(""); return r; };
    // C2, N1: under update_gate, hold macOS starts (and so every job route and setup), check that nothing runs, and
    // register the apply as a serial job: nothing can begin between the check and the restart.
    auto rc = std::make_shared<std::atomic<int>>(-1);
    uint64_t id = 0;
    {
        std::lock_guard<std::mutex> gate(ctx.update_gate);
        ctx.runtime.block_starts(kUpdatingText);
        const bool idle = !wsm::runtime::running_instance(ctx.root) && !ctx.jobs.any_running_except("update") &&
                          !ctx.installer.busy() && !ctx.provisioner.busy();
        if (!idle) return release(ApplyResult::Held);
        id = ctx.jobs.start("update-apply", [&ctx, rc] {
            *rc = ctx.run_updater ? ctx.run_updater({"--apply"}) : run_updater_default(ctx, {"--apply"});
            return json{{"ok", *rc == 0}};
        }, true);
    }
    if (id == 0) return release(ApplyResult::Held);   // a serial job got in first
    while (ctx.jobs.running("update-apply")) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (rc->load() != 0) return release(ApplyResult::Failed);
    // The AppRun verb asked systemd to restart quinced; a quinced outside the unit is not restarted, so lift the hold later.
    std::thread([&rt = ctx.runtime] { std::this_thread::sleep_for(std::chrono::minutes(2)); rt.block_starts(""); }).detach();
    return ApplyResult::Applied;
}

json check_for_update(WsmdContext& ctx, bool force) {
    static std::mutex mu;   // the daily timer and POST /api/update/check
    std::lock_guard<std::mutex> lock(mu);
    json st = update_status(ctx);
    const auto cfg = load_wsmac_config(wsmac_config_path());
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    const int64_t last = st["last_check"].get<int64_t>();
    // Automatic checks only when daily and due; an explicit one (force: the user asked) always asks.
    if (!force && (!cfg.update_check_daily || (last > 0 && now - last < 24 * 3600 && now >= last))) return st;
    std::string body;
    const int rc = ctx.fetch ? ctx.fetch(kReleasesApi, &body) : fetch_default(ctx, kReleasesApi, &body);
    const json releases = rc == 0 ? json::parse(body, nullptr, false) : json();
    st["last_check"] = now;   // a failure waits for the next day too
    if (rc != 0) {
        st["error"] = "Quince couldn't reach GitHub to check for updates. It tries again tomorrow.";
    } else if (!releases.is_array()) {   // GitHub's rate limit answers an object with a message
        st["error"] = "GitHub didn't send the release list. Quince tries again tomorrow.";
    } else {
        const auto u = pick_update(releases, wsm::kWsmVersion, cfg.update_prerelease);
        st["latest"] = u ? u->version : std::string();
        st["is_signed"] = u && u->is_signed;
        st["page_url"] = u ? u->page_url : std::string();
        st["error"] = nullptr;
    }
    json stored = st;
    for (const char* k : {"available", "staged", "current"}) stored.erase(k);
    stored["current"] = wsm::kWsmVersion;
    if (!write_update_state(ctx, stored)) return st;
    return update_status(ctx);
}

std::string ui_scale_setting(const std::string& root) {
    std::ifstream f(std::filesystem::path(root) / "runtime" / "config" / "ui-scale");
    std::string v;
    std::getline(f, v);
    while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
    if (v.empty() || v.size() > 3 || v.find_first_not_of("0123456789") != std::string::npos) return "auto";
    const int pct = std::stoi(v);
    return pct >= 100 && pct <= 300 && pct % 25 == 0 ? v : "auto";
}

float ui_scale_factor(const std::string& setting) {
    return setting == "auto" ? 1.0f : std::clamp(static_cast<float>(std::atoi(setting.c_str())) / 100.0f, 1.0f, 3.0f);
}

std::optional<std::string> portal_response_path(const std::string& line, const std::string& handle) {
    const std::string head = handle + ": org.freedesktop.portal.Request.Response (uint32 ";
    if (handle.empty() || line.rfind(head, 0) != 0) return std::nullopt;
    if (line.compare(head.size(), 2, "0,") != 0) return std::string();   // 1 cancelled, 2 failed
    const auto at = line.find("'uris': <[", head.size());
    if (at == std::string::npos || at + 11 > line.size()) return std::string();
    // GVariant text: the string is in '...' (or "..." when it holds a '), backslash escapes inside.
    const char quote = line[at + 10];
    if (quote != '\'' && quote != '"') return std::string();
    std::string uri;
    size_t i = at + 11;
    for (; i < line.size() && line[i] != quote; ++i) {
        if (line[i] == '\\' && i + 1 < line.size()) ++i;
        uri += line[i];
    }
    if (i >= line.size() || uri.rfind("file:///", 0) != 0) return std::string();
    std::string path;
    for (size_t k = 7; k < uri.size(); ++k) {   // strict percent decoding; no NUL or control byte
        unsigned char c = static_cast<unsigned char>(uri[k]);
        if (c == '%') {
            if (k + 2 >= uri.size() || !std::isxdigit(static_cast<unsigned char>(uri[k + 1])) ||
                !std::isxdigit(static_cast<unsigned char>(uri[k + 2]))) return std::string();
            c = static_cast<unsigned char>(std::stoi(uri.substr(k + 1, 2), nullptr, 16));
            k += 2;
        }
        if (c < 0x20 || c == 0x7f) return std::string();
        path += static_cast<char>(c);
    }
    return path;
}

std::string portal_pick(const std::string& title, const std::string& options) {
    // The Response signal is watched before the request is made, so it cannot be missed.
    int mon_fd = -1;
    const pid_t mon = spawn_owned({"/usr/bin/gdbus", "monitor", "--session", "--dest", "org.freedesktop.portal.Desktop"},
                                  {.stdout_read = &mon_fd});
    if (mon < 0) return {};
    std::string buf, picked;
    const auto read_line = [&](std::chrono::steady_clock::time_point until, std::string& line) {
        for (;;) {
            if (const auto nl = buf.find('\n'); nl != std::string::npos) {
                line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                return true;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
            pollfd p{mon_fd, POLLIN, 0};
            if (left <= 0 || ::poll(&p, 1, static_cast<int>(std::min<long long>(left, 1000))) < 0) return false;
            if (!(p.revents & (POLLIN | POLLHUP))) continue;
            char tmp[4096];
            const ssize_t n = ::read(mon_fd, tmp, sizeof tmp);
            if (n <= 0 || buf.size() > (1u << 20)) return false;
            buf.append(tmp, static_cast<size_t>(n));
        }
    };
    std::string line;
    if (read_line(std::chrono::steady_clock::now() + std::chrono::seconds(5), line)) {   // "Monitoring signals ..."
        int call_fd = -1;
        const pid_t call = spawn_owned({"/usr/bin/gdbus", "call", "--session", "--dest", "org.freedesktop.portal.Desktop",
                                        "--object-path", "/org/freedesktop/portal/desktop", "--method",
                                        "org.freedesktop.portal.FileChooser.OpenFile", "", title,
                                        options}, {.stdout_read = &call_fd});
        std::string reply;
        if (call >= 0) {
            char tmp[1024];
            for (ssize_t n; reply.size() < 4096 && (n = ::read(call_fd, tmp, sizeof tmp)) != 0;) {
                if (n < 0) { if (errno == EINTR) continue; break; }
                reply.append(tmp, static_cast<size_t>(n));
            }
            ::close(call_fd);
            if (!wait_owned(call, std::chrono::seconds(10))) kill_owned(call, std::chrono::milliseconds(200));
        }
        // (objectpath '/org/freedesktop/portal/desktop/request/1_42/t',)
        const auto a = reply.find("'/org/freedesktop/portal/desktop/request/");
        const auto b = a == std::string::npos ? a : reply.find('\'', a + 1);
        const std::string handle = b == std::string::npos ? std::string() : reply.substr(a + 1, b - a - 1);
        const auto until = std::chrono::steady_clock::now() + std::chrono::minutes(5);
        while (!handle.empty() && read_line(until, line))
            if (const auto got = portal_response_path(line, handle)) { picked = *got; break; }
    }
    ::close(mon_fd);
    kill_owned(mon, std::chrono::milliseconds(200));
    return picked;
}

void register_wsmd_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    // M1 (P3 D1): a storage move in progress (or a damaged record of one) holds starts, setup and
    // every resource, GPU and disk change: macOS must not start on half-moved files.
    const auto move_wait = [&ctx]() -> std::optional<HttpResponse> {
        const auto why = wsm::runtime::move_block_reason(std::filesystem::path(ctx.root));
        if (why.empty()) return std::nullopt;
        return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
    };
    const Handler index_page = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string html = read_file_text((std::filesystem::path(ctx.ui_dir) / "index.html").string());
        resp = html.empty() ? http_response(404, "Not Found", "UI not found", "text/plain")
                            : http_response(200, "OK", html, "text/html; charset=utf-8");
        return resp;
    };
    r.add({"GET", "/", index_page, kDefault, false, true});
    r.add({"GET", "/index.html", index_page, kDefault, false, true});

    const Handler setup_page = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string html = read_file_text((std::filesystem::path(ctx.ui_dir) / "setup.html").string());
        resp = html.empty() ? http_response(404, "Not Found", "Setup not found", "text/plain")
                            : http_response(200, "OK", html, "text/html; charset=utf-8");
        return resp;
    };
    r.add({"GET", "/setup", setup_page, kDefault, false, true});
    r.add({"GET", "/setup.html", setup_page, kDefault, false, true});

    r.add({"GET", "/api/setup/plan", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        auto p = ctx.provisioner.plan();
        const auto storage_utf8 = wsm::runtime::runtime_storage_path(ctx.root).u8string();
        std::ostringstream o;
        o << "{\"reuse_installer\":" << (p.reuse_installer ? "true" : "false")
          << ",\"kvm_ready\":" << (p.kvm_ready ? "true" : "false")
          << ",\"kvm_problem\":\"" << json_escape_str(p.kvm_problem) << "\""
          << ",\"emulated\":" << (p.emulated ? "true" : "false")
          << ",\"macos_name\":\"" << json_escape_str(p.macos_name) << "\""
          << ",\"download_bytes\":" << p.download_bytes
          << ",\"disk_needed_bytes\":" << p.disk_needed_bytes
          << ",\"free_bytes\":" << p.free_bytes
          << ",\"drive\":\"" << json_escape_str(p.drive) << "\""
          << ",\"drive_kind\":\"" << p.drive_kind << "\""
          << ",\"fast_drive\":\"" << json_escape_str(p.fast_drive) << "\""
          << ",\"fast_drive_kind\":\"" << p.fast_drive_kind << "\""
          << ",\"fast_drive_free\":" << p.fast_drive_free
          << ",\"storage_path\":\"" << json_escape_str(std::string(reinterpret_cast<const char*>(storage_utf8.data()), storage_utf8.size())) << "\""
          << ",\"socket_path_ok\":" << (p.socket_path_ok ? "true" : "false")
          << ",\"socket_problem\":\"" << json_escape_str(p.socket_problem) << "\""
          << ",\"graphics\":\"" << p.graphics << "\""   // K5: reims-ctl's value for the chosen macOS
          << ",\"minutes\":" << p.minutes << "}";
        resp = http_response(200, "OK", o.str());
        return resp;
    }, kDefault, true, false});

    // Serial (TD-51): setup and VM jobs wait for the picker; a begin while it is open gets 409,
    // never a setup that the storage change then breaks.
    r.add({"POST", "/api/setup/storage", serial_job(ctx, fixed_kind("storage-dialog"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string error;
        if (ctx.provisioner.busy() || ctx.runtime.status().pid || std::filesystem::exists(ctx.runtime.current().setup_running())) {
            error = "Stop setup before changing its storage location.";
        } else {
            // FU-1: new storage is <picked>/Quince-Runtime; an older install keeps the WSMac-Runtime that
            // storage-path.txt records, never renamed.
            const auto selected = ctx.pick_storage ? ctx.pick_storage() : ctx.pick_folder ? ctx.pick_folder() : std::string();   // quinced: the portal
            if (selected.empty()) {
                resp = http_response(200, "OK", "{\"ok\":false,\"cancelled\":true}");
            } else if (wsm::runtime::select_runtime_storage(ctx.root, std::filesystem::path(selected) / "Quince-Runtime", error, ctx.free_bytes)) {
                resp = http_response(200, "OK", "{\"ok\":true}");
            }
        }
        if (!error.empty()) resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(error) + "\"}");
        return resp;
    }), kDefault, true, false});

    r.add({"GET", "/api/setup/progress", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.provisioner.to_json());
        return resp;
    }, kDefault, false, false});

    r.add({"POST", "/api/setup/begin", [&ctx, move_wait](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Auto-update: setup starts QEMU itself; never while an update is applied (held to the start, see update_gate).
        std::lock_guard<std::mutex> gate(ctx.update_gate);
        if (const auto why = ctx.runtime.start_block(); !why.empty()) return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
        if (ctx.jobs.serial_busy()) return busy_response();   // never beside a VM job (L-106)
        if (auto w = move_wait()) return *w;
        if (ctx.runtime.reims_ctl_state() == "missing")   // TD-07: checked at wsmacd startup
            return http_response(503, "Service Unavailable", "{\"ok\":false,\"error\":\"Quince's reims-ctl is missing or broken. Repair the Quince installation.\"}");
        const auto bad = [](const std::string& why) {
            return http_response(400, "Bad Request", json{{"ok", false}, {"error", why}}.dump());
        };
        const auto it = j.find("license_accepted");
        wsm::runtime::SetupRequest sr;
        sr.license_accepted = it != j.end() && it->is_boolean() && it->get<bool>();
        // P3 H1: optional instance, macOS version and licence source; anything else is refused.
        const auto text = [&j](const char* key, std::string fallback) -> std::optional<std::string> {
            const auto f = j.find(key);
            if (f == j.end()) return fallback;
            if (!f->is_string()) return std::nullopt;
            return f->get<std::string>();
        };
        const auto instance = text("instance", wsm::runtime::default_instance(ctx.root));
        const auto macos = text("macos", "tahoe");
        const auto via = text("via", "setup wizard");
        if (!instance || !wsm::runtime::valid_instance_name(*instance)) return bad("Invalid instance name.");
        // P3 V2: "allow_unsupported" (wsmac --install --allow-unsupported) installs a known version
        // that is not supported yet, for its T2 run; an unknown one stays refused.
        const auto allow = j.find("allow_unsupported");
        if (allow != j.end() && !allow->is_boolean()) return bad("allow_unsupported must be true or false.");
        sr.allow_unsupported = allow != j.end() && allow->get<bool>();
        const auto* profile = macos ? wsm::runtime::macos_profile(*macos) : nullptr;
        if (!profile || (!profile->supported && !sr.allow_unsupported))
            return bad("Unknown or unsupported macOS version: " + macos.value_or("") + ".");
        if (!via || (*via != "setup wizard" && *via != "quince --install --accept-license" && *via != "quinced API"))
            return bad("Unknown licence source.");
        sr.instance = *instance; sr.macos = *macos; sr.accepted_via = *via;
        if (!sr.license_accepted) return bad("Apple's license must be accepted before macOS can be installed.");
        // One macOS at a time: setting up another instance while one runs touches nothing.
        if (const auto running = wsm::runtime::running_instance(ctx.root); running && *running != sr.instance)
            return http_response(409, "Conflict", json{{"ok", false}, {"error", wsm::runtime::one_vm_message(*running)}}.dump());
        const auto vm = *wsm::runtime::vm_paths(ctx.root, sr.instance);
        std::string err;
        if (!ctx.runtime.select(vm, err) || !ctx.provisioner.select(vm, err))
            return http_response(409, "Conflict", json{{"ok", false}, {"error", err}}.dump());
        follow_instance_apps(ctx);
        if (ctx.provisioner.begin(sr, err)) resp = http_response(200, "OK", "{\"ok\":true}");
        else resp = bad(err);
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/setup/repair", [&ctx, move_wait](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Auto-update: setup starts QEMU itself; never while an update is applied (held to the start, see update_gate).
        std::lock_guard<std::mutex> gate(ctx.update_gate);
        if (const auto why = ctx.runtime.start_block(); !why.empty()) return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
        if (ctx.jobs.serial_busy()) return busy_response();
        if (auto w = move_wait()) return *w;   // I1: it starts macOS itself
        // Re-runs macOS's first-boot setup for WSM (account, key, auto-login, sudo) on an
        // installed runtime. Body: {"vm","ssh_port"}, both optional (default: the selected instance, 2322);
        // another VM is for testing the step on a copy. Progress: GET /api/setup/progress.
        const std::string vm_name = j.value("vm", ctx.runtime.current().name);
        const long long port_in = j.value("ssh_port", static_cast<long long>(wsm::product::kSshDefaultPort));
        if (port_in < 1 || port_in > 65535) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Bad SSH port.\"}");
        const int port = static_cast<int>(port_in);
        const bool safe = wsm::runtime::valid_instance_name(vm_name);   // also a test copy's name
        std::string err = safe ? "" : "Bad runtime name.";
        if (safe && ctx.provisioner.repair_first_boot(vm_name, port, err)) resp = http_response(200, "OK", "{\"ok\":true}");
        else resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(err) + "\"}");
        return resp;
    }, kDefault, true, false});

    // Not exclusive: a cancel must get through while setup or a long request holds the slot.
    r.add({"POST", "/api/setup/cancel", [&ctx](const HttpRequest& req, const json& j) {
        std::string err;
        if (ctx.provisioner.cancel(err)) return http_response(200, "OK", "{\"ok\":true}");
        return wsm::http::json_response(409, {{"ok", false}, {"error", err}});
    }, kDefault, false, false, false, true});

    r.add({"GET", "/ui/*", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Any file of the UI folder (styles, scripts, images), typed by extension. The decoded
        // name stays inside the UI folder, also after following links (TD-47).
        const auto decoded = wsm::http::url_decode(std::string_view(req.path).substr(4));
        if (!decoded || decoded->empty() || decoded->find("..") != std::string::npos ||
            decoded->find('\\') != std::string::npos || decoded->find('\0') != std::string::npos || decoded->front() == '/')
            return http_response(404, "Not Found", "", "text/plain");
        const std::string& name = *decoded;
        std::error_code ec;
        const auto base = std::filesystem::canonical(ctx.ui_dir, ec);
        const auto file = ec ? std::filesystem::path() : std::filesystem::canonical(
            std::filesystem::path(ctx.ui_dir) / std::filesystem::path(std::u8string(name.begin(), name.end())), ec);
        const auto rel = file.lexically_relative(base);
        if (ec || rel.empty() || *rel.begin() == ".." || !std::filesystem::is_regular_file(file, ec))
            return http_response(404, "Not Found", "", "text/plain");
        std::ifstream f(file, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        const size_t dot = name.rfind('.');
        const std::string ext = dot == std::string::npos ? std::string() : name.substr(dot);
        const char* ct = ext == ".css" ? "text/css; charset=utf-8"
                       : ext == ".js" ? "application/javascript; charset=utf-8"
                       : ext == ".png" ? "image/png"
                       : ext == ".svg" ? "image/svg+xml"
                       : ext == ".webp" ? "image/webp" : "application/octet-stream";
        resp = http_response(200, "OK", data, ct);
        return resp;
    }, kDefault, false, true});

    r.add({"GET", "/api/apps/icon", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const auto decoded_id = wsm::http::query_param(req.query, "id");
        if (!decoded_id) { resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid id.\"}"); }
        else {
        const std::string& id = *decoded_id;
        std::string png;
        // The PNG the installer kept (A6); app_icon_file is empty for an invalid id.
        if (const auto file = wsm::runtime::app_icon_file(ctx.root, id, ".png"); !file.empty()) png = read_file_text(file);
        // Apps that ship with macOS have icons before they are added (#141).
        bool safe_id = !id.empty() && id.size() < 200;
        for (char c : id) safe_id &= std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_';
        if (png.empty() && safe_id) png = read_file_text((std::filesystem::path(ctx.root) / "runtime/apps/icons/system" / (id + ".png")).string());
        resp = png.empty() ? http_response(404, "Not Found", "", "text/plain")
                           : http_response(200, "OK", png, "image/png");
        }
        return resp;
    }, kDefault, false, false});

    // The report saved last (UTF-8), for Show in folder (P6 U4): the client never sends a path.
    struct LastReport { std::mutex mu; std::string path; };
    const auto last_report = std::make_shared<LastReport>();
    // Body {"dir"} (optional): an existing absolute folder (quince --export-diagnostics <dir>);
    // without it ~/Downloads, else HOME (P6 U4). Result {ok, path} or {ok:false, error}.
    r.add({"POST", "/api/diagnostics/export", as_job(ctx, fixed_kind("diagnostics"), [&ctx, last_report](const HttpRequest&, const json& j) {
        std::filesystem::path dir = default_report_dir();
        if (j.is_object() && j.contains("dir")) {
            std::error_code ec;
            const auto& d = j["dir"];
            if (!d.is_string() || !std::filesystem::path(d.get<std::string>()).is_absolute() ||
                !std::filesystem::is_directory(d.get<std::string>(), ec))
                return wsm::http::json_response(200, {{"ok", false}, {"error", "Choose an existing folder for the report."}});
            dir = d.get<std::string>();
        }
        std::string out;
        if (!export_diagnostics(ctx.root, dir, ctx.provisioner.snapshot(), out))   // its path, never the file's contents
            return wsm::http::json_response(200, {{"ok", false}, {"error", "Quince couldn't write the report to " + dir.string() + "."}});
        { std::lock_guard<std::mutex> lk(last_report->mu); last_report->path = out; }
        return wsm::http::json_response(200, {{"ok", true}, {"path", out}});
    }), kDefault, true, false});

    r.add({"POST", "/api/diagnostics/show", [&ctx, last_report](const HttpRequest&, const json&) {
        std::string saved;
        { std::lock_guard<std::mutex> lk(last_report->mu); saved = last_report->path; }
        std::error_code ec;
        const auto file = std::filesystem::path(saved);
        if (saved.empty() || !std::filesystem::is_regular_file(file, ec))
            return wsm::http::json_response(404, {{"ok", false}, {"error", "Save a diagnostic report first."}});
        // The report's folder in the file manager; never a path from the request.
        if (!open_with_default(ctx, file.parent_path()))
            return wsm::http::json_response(500, {{"ok", false}, {"error", "The folder couldn't be opened."}});
        return wsm::http::json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    // Auto-update (0.3.0). status never sends anything; check asks GitHub now (an explicit check, also with [update] check = off);
    // install runs the installed AppImage's `update --version <v>` as a job (download, verify, stage), then applies it
    // only if nothing runs at that moment; else it applies when macOS next shuts down (apply_staged_update).
    r.add({"GET", "/api/update/status", [&ctx](const HttpRequest&, const json&) {
        return wsm::http::json_response(200, update_status(ctx));
    }, kDefault, false, false});
    r.add({"POST", "/api/update/check", [&ctx](const HttpRequest&, const json&) {
        return wsm::http::json_response(200, check_for_update(ctx, true));
    }, std::chrono::seconds(45), false, false});
    r.add({"POST", "/api/update/install", [&ctx](const HttpRequest&, const json&) {
        const auto st = update_status(ctx);
        const std::string v = st["latest"].get<std::string>();
        const auto refuse = [](const std::string& why) { return wsm::http::json_response(409, json{{"ok", false}, {"error", why}}); };
        if (st["available"] != true) return refuse("There is no newer Quince to install.");
        if (st["is_signed"] != true)
            return refuse("Quince " + v + " is available. It isn't signed, so Quince won't install it: download it from the release page.");
        if (!ctx.run_updater && installed_appimage(ctx).empty()) return refuse("Quince updates itself only when it runs from its AppImage.");
        if (ctx.jobs.running("update")) return refuse("An update is already running.");   // C1: one at a time
        // Stage (download and verify), then apply only if nothing runs at that moment (apply_staged_update decides).
        const uint64_t id = ctx.jobs.start("update", [&ctx, v] {
            const int rc = ctx.run_updater ? ctx.run_updater({"--version", v}) : run_updater_default(ctx, {"--version", v});
            if (rc != 0) return json{{"ok", false}, {"error", "Quince " + v + " wasn't installed: the download or its check failed. Nothing was changed."}};
            const auto r = apply_staged_update(ctx);
            if (r == ApplyResult::Applied) return json{{"ok", true}, {"version", v}, {"applied", true}, {"staged", false}};
            if (r == ApplyResult::Held) return json{{"ok", true}, {"version", v}, {"applied", false}, {"staged", true}};
            // N2: --apply failed (AppRun drops a stage that no longer verifies): say so, and whether anything is left.
            std::error_code e2;
            const bool left = std::filesystem::is_symlink(installed_appimage(ctx).parent_path() / ".update" / "ready", e2);
            return json{{"ok", false}, {"version", v}, {"applied", false}, {"staged", left},
                        {"error", "Quince " + v + " was downloaded and checked, but it couldn't be put in place. Nothing was changed."}};
        });
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

    r.add({"GET", "/api/health", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"status\":\"ok\",\"version\":\"") + wsm::kWsmVersion + "\",\"service\":\"wsmd\",\"reims_ctl\":\"" + ctx.runtime.reims_ctl_state() + "\"}");
        return resp;
    }, kDefault, false, false, false, true});

    r.add({"GET", "/api/share", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"enabled\":") + (ctx.share.enabled() ? "true" : "false") +
                             ",\"mac_path\":\"/Volumes/" + std::string(wsm::product::kShareName) + "\"}");
        return resp;
    }, kDefault, true, false});

    // Shared folders (TD-06, owner's policy of 2026-12-07, spec 9). POST replaces the list:
    // {"shares":[{"path":"/home/u/Quince-share","mode":"rw"},{"path":"/mnt/data","mode":"ro"}],
    // "confirm_home":bool}. Each path is an existing folder that P1's share policy allows.
    r.add({"GET", "/api/shares", [&ctx](const HttpRequest& req, const json& j) { return shares_reply(ctx); }, kDefault, false, false});

    // Both ways to add a share (this list and "Add folder…") save through here: a list that newly
    // adds $HOME needs confirmed (409 needs_confirm, with the folder's "path" so the Manager can
    // send it again with confirm_home), and the reply then carries the write warning (spec 9).
    const auto save_share_list = [&ctx](const std::vector<ShareEntry>& entries, bool confirmed) {
        const std::filesystem::path root(ctx.root);
        const auto home = canonical_share_root(wsm::core::home_dir());
        const auto is_home = [&home](const ShareEntry& e) { return home && canonical_share_root(e.path) == home; };
        const auto before = load_shares(root);
        const auto added = std::find_if(entries.begin(), entries.end(), is_home);
        const bool adds_home = added != entries.end() && std::none_of(before.begin(), before.end(), is_home);
        if (adds_home && !confirmed) {
            const auto s = added->path.u8string();
            return wsm::http::json_response(409, {{"ok", false}, {"needs_confirm", true},
                                                  {"path", std::string(reinterpret_cast<const char*>(s.data()), s.size())},
                                                  {"error", "Share your whole home folder with macOS? Mac apps can then read every file in it."}});
        }
        std::string err;
        if (!save_shares(root, entries, err)) return wsm::http::json_response(500, {{"ok", false}, {"error", err}});
        if (ctx.remount_share) ctx.remount_share();   // remount: links and C2 table follow
        if (!adds_home) return shares_reply(ctx);
        json body = json::parse(shares_reply(ctx).body);
        body["warning"] = "Your whole home folder is shared. With read and write, macOS can change any file in your home folder, "
                          "including programs and settings.";
        return wsm::http::json_response(200, body);
    };
    static constexpr const char* kShareRefused = "This folder can't be shared: it is the whole file system, a system folder, or it "
                                                 "holds keys or settings (such as ~/.ssh or Quince's own data).";

    r.add({"POST", "/api/shares", [save_share_list](const HttpRequest& req, const json& j) {
        const auto bad = [](const char* why) { return wsm::http::json_response(400, {{"ok", false}, {"error", why}}); };
        const auto list = j.find("shares");
        if (list == j.end() || !list->is_array() || list->size() > 32) return bad("Expected a list of shares.");
        if (j.contains("confirm_home") && !j["confirm_home"].is_boolean()) return bad("confirm_home must be true or false.");
        std::vector<ShareEntry> entries;
        for (const auto& s : *list) {
            DriveAccess a = DriveAccess::Off;
            if (!s.is_object() || !s.contains("path") || !s["path"].is_string() || !s.contains("mode") || !s["mode"].is_string() ||
                !parse_drive_access(s["mode"].get<std::string>(), a))
                return bad("Invalid share.");
            const std::string text = s["path"].get<std::string>();
            const std::filesystem::path p(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
            std::error_code ec;
            if (!p.is_absolute() || !std::filesystem::is_directory(p, ec)) return bad("Choose an existing folder on this computer.");
            if (!valid_share_path(p)) return bad(kShareRefused);   // P1 policy, surfaced
            entries.push_back({p, a});
        }
        return save_share_list(entries, j.value("confirm_home", false));
    }, kDefault, true, false});

    // Adds a folder the user picks in the portal: read-only until they change it, except the
    // default folder (default_share_access). A job: its result is what POST /api/shares answers,
    // including needs_confirm for $HOME (then the Manager sends the list with confirm_home).
    r.add({"POST", "/api/shares/add-folder", as_job(ctx, fixed_kind("share-folder-dialog"), [&ctx, save_share_list](const HttpRequest& req, const json& j) {
        if (j.is_object() && j.contains("confirm_home") && !j["confirm_home"].is_boolean())
            return wsm::http::json_response(400, {{"ok", false}, {"error", "confirm_home must be true or false."}});
        const auto picked = ctx.pick_folder ? ctx.pick_folder() : std::string();   // quinced: the portal (P3 W7)
        if (picked.empty()) return wsm::http::json_response(200, {{"ok", false}, {"cancelled", true}});
        const std::filesystem::path p(std::u8string(reinterpret_cast<const char8_t*>(picked.data()), picked.size()));
        std::error_code ec;   // as POST /api/shares: the portal may hand back a file or a vanished folder
        if (!p.is_absolute() || !std::filesystem::is_directory(p, ec))
            return wsm::http::json_response(400, {{"ok", false}, {"error", "Choose an existing folder on this computer."}});
        if (!valid_share_path(p)) return wsm::http::json_response(400, {{"ok", false}, {"error", kShareRefused}});
        auto entries = load_shares(std::filesystem::path(ctx.root));
        if (std::none_of(entries.begin(), entries.end(), [&](const ShareEntry& e) { return e.path == p; }))
            entries.push_back({p, default_share_access(p)});
        return save_share_list(entries, j.is_object() && j.value("confirm_home", false));
    }), kDefault, true, false});

    r.add({"POST", "/api/share", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"enabled":bool}: the Windows drives in Mac apps.
        const bool on = j.at("enabled").get<bool>();
        std::error_code rec;
        if (on) std::filesystem::remove(ctx.share_off_file, rec);
        else std::ofstream(ctx.share_off_file) << "off\n";
        ctx.share.set_enabled(on);
        if (ctx.remount_share) ctx.remount_share();
        resp = http_response(200, "OK", std::string("{\"ok\":true,\"enabled\":") + (on ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/system/storage", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Follow links: the runtime's disk may live on another drive than WSM itself.
        std::error_code ec;
        auto where = std::filesystem::canonical(std::filesystem::path(ctx.runtime.vm_dir()) / "disk.qcow2", ec);
        if (ec) where = std::filesystem::canonical(ctx.root, ec);
        const std::string kind = ec ? std::string() : drive_kind(where.string());
        const auto space = std::filesystem::space(where, ec);
        const bool spinning = kind == "hdd";
        const bool slow = spinning;   // a USB SSD is fine; a spinning disk is what hurts
        resp = wsm::http::json_response(200, {{"drive", mount_point_of(where, read_mounts())}, {"bus", kind.empty() ? "other" : kind},
                                              {"spinning", spinning}, {"slow", slow}, {"free_bytes", ec ? 0 : space.available}});
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/system", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        auto rep = wsm::core::probe_host_system(ctx.root);
        resp = http_response(200, "OK", wsm::core::host_report_to_json(rep));
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/versions", [&ctx](const HttpRequest& req, const json& j) {
        json versions = json::array();
        const std::string configured = load_wsmac_config(wsmac_config_path()).runtime_graphics;
        for (const auto& p : wsm::runtime::macos_profiles()) {
            // K5: reims-ctl's graphics for this version, the only GPU key.
            json v{{"slug", p.slug}, {"name", p.name}, {"supported", p.supported}, {"graphics", graphics_for(&p, configured)}};
            if (!p.supported) v["reason"] = "Not verified on a real VM yet.";
            versions.push_back(v);
        }
        // shortcut: reims-util's online installer list is not read yet ("online": false); add it once
        // B1 builds reims-util and V2 Step 1 records its output.
        return http_response(200, "OK", json{{"online", false}, {"versions", versions}}.dump());
    }, kDefault, false, false});

    r.add({"GET", "/api/vm/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        auto rt = ctx.runtime.status();
        int vcpus = 0;
        uint64_t ram_mb = 0;
        ctx.runtime.resources(vcpus, ram_mb);   // as reims-ctl will start it (TD-39: one reader)
        // Runtime state comes from the single runtime owner (reims-ctl); "ready" additionally
        // requires the guest link to be connected.
        const bool connected = ctx.guest_link.connected();
        std::string state = wsm::runtime::rt_state_name(rt.state);
        if (rt.state == wsm::runtime::RtState::Running && !connected) state = "waiting_for_guest";
        // Setup stopped with its VM up: the user looks at the setup screen (/api/setup/frame).
        if (rt.state == wsm::runtime::RtState::Running && ctx.provisioner.snapshot().state == ProvState::Failed) state = "setup_attention";
        // L-230: QEMU runs on while macOS shuts down, so a stop in progress is reported as one.
        if (ctx.jobs.running("vm-stop") || ctx.jobs.running("vm-terminate")) state = "stopping";
        const auto vm = ctx.runtime.current();
        const auto slug = instance_macos(vm);
        const auto* prof = macos_profile(slug);
        const json body{{"state", state}, {"working_set_mb", rt.working_set_mb},
                        {"vm_exists", std::filesystem::exists(vm.vm_toml())}, {"instance", rt.instance},
                        {"macos_name", wsm::runtime::instance_macos_name(vm)}, {"macos", slug},
                        {"macos_version", prof ? prof->major : 0}, {"pid", rt.pid},
                        {"ssh_port", runtime_ssh_port(ctx.root, rt.instance)}, {"qmp_reachable", rt.qmp_reachable},
                        {"guest_connected", connected}, {"vcpus", vcpus}, {"ram_mb", ram_mb},
                        // P3 W7: Mac windows on the desktop now, and whether a host display is connected (never connects).
                        {"open_windows", ctx.open_windows ? ctx.open_windows() : size_t{0}},
                        {"display", ctx.display_connected && ctx.display_connected()},
                        {"graphics", graphics_for(prof, load_wsmac_config(wsmac_config_path()).runtime_graphics)},
                        // P7: reims lost the GPU device (Xid 13); only a restart of macOS brings it back.
                        {"gpu_lost", rt.pid != 0 && ctx.runtime.gpu_lost()}};
        resp = wsm::http::json_response(200, body);
        return resp;
    }, kDefault, false, false});

    r.add({"POST", "/api/vm/start", [&ctx, move_wait, start = serial_job(ctx, fixed_kind("vm-start"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        ctx.guest_link.note_activity();
        std::string start_err;
        uint64_t ms = 0;
        if (ctx.runtime.ensure_running(start_err, &ms)) {
            resp = http_response(200, "OK", "{\"ok\":true,\"state\":\"" + std::string(wsm::runtime::rt_state_name(ctx.runtime.status().state)) + "\",\"ms\":" + std::to_string(ms) + "}");
        } else {
            resp = http_response(500, "Internal Server Error",
                                 "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
        }
        return resp;
    })](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;   // an unfinished storage move
        if (const auto why = ctx.runtime.start_block(); !why.empty())   // auto-update: a swap and restart are on their way
            return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
        return start(req, j);
    }, kDefault, true, false});

    r.add({"POST", "/api/vm/sleep", serial_job(ctx, fixed_kind("vm-sleep"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Pause: no CPU use, apps open again in seconds.
        std::string e; bool ok = ctx.runtime.pause(e);
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }), kDefault, true, false});

    r.add({"POST", "/api/vm/stop", serial_job(ctx, fixed_kind("vm-stop"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // A real OS shutdown first: macOS's normal "quit apps" shutdown waits forever on an
        // unsaved-document dialog nobody can see, and then the runtime gets powered off.
        run_guest_command(ctx, "sudo shutdown -h now", nullptr, 5000);
        std::string e; bool ok = ctx.runtime.shutdown(e);
        resp = http_response(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", ok ? "{\"ok\":true,\"state\":\"stopped\"}" : "{\"ok\":false,\"error\":\"" + json_escape_str(e) + "\"}");
        return resp;
    }), kDefault, true, false});

    r.add({"GET", "/api/forwards", [&ctx](const HttpRequest& req, const json& j) {
        return wsm::http::json_response(200, {{"ports", ctx.forwarded_ports ? ctx.forwarded_ports() : std::vector<uint16_t>{}}});
    }, kDefault, false, false});

    r.add({"POST", "/api/vm/keepalive", [&ctx](const HttpRequest& req, const json& j) {
        // A wsmac session is running: hold off the idle pause. Does not resume a paused runtime.
        ctx.cli_keepalive_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return http_response(200, "", "{\"ok\":true}");
    }, kDefault, false, false});

    // Hard stop for `wsmac --terminate` (like wsl --terminate): no guest shutdown first. Its own
    // kind; the serial lane answers 409 while another power operation runs (L-106).
    r.add({"POST", "/api/vm/terminate", serial_job(ctx, fixed_kind("vm-terminate"), [&ctx](const HttpRequest& req, const json& j) {
        std::string e; bool ok = ctx.runtime.shutdown(e);
        return http_response(ok ? 200 : 500, "", ok ? "{\"ok\":true,\"state\":\"stopped\"}" : "{\"ok\":false,\"error\":\"" + json_escape_str(e) + "\"}");
    }), kDefault, true, false});

    // .wsmacconfig from the Manager (P6 U3): the settable keys only, each value checked by the
    // same parser wsmacd and the CLI use (a trust boundary). interop.allow is shown, never written.
    const auto path_utf8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    r.add({"GET", "/api/settings/wsmacconfig", [&ctx, path_utf8](const HttpRequest& req, const json& j) {
        const auto path = wsmac_config_path();
        const auto cfg = load_wsmac_config(path);
        std::string ports;
        for (const auto p : cfg.network_exclude_ports) ports += (ports.empty() ? "" : ",") + std::to_string(p);
        json applies = json::object();
        for (const auto& k : kWsmacSettableKeys) applies[k.key] = k.now ? "now" : "next-start";
        json keyboard_map = json::object();   // KB-2: what each key sends now, for the Manager's key test
        json values{{"keyboard.preset", cfg.keyboard.mac_style ? "mac-style" : "pc-style"},
                    {"keyboard.translateShortcuts", cfg.keyboard.translate_shortcuts},
                    {"keyboard.captureSystemKeys", cfg.keyboard.capture_system_keys},
                    {"input.scrollDirection", cfg.scroll_natural ? "natural" : "traditional"},
                    {"update.check", cfg.update_check_daily ? "daily" : "off"},
                    {"update.channel", cfg.update_prerelease ? "prerelease" : "stable"},
                    {"experimental.textInput", cfg.experimental.text_input},
                    {"experimental.horizontalScroll", cfg.experimental.horizontal_scroll},
                    {"experimental.quietWatcher", cfg.experimental.quiet_watcher},
                    {"experimental.fractionalScale", cfg.experimental.fractional_scale},
                    {"experimental.dirtyWindowsOnly", cfg.experimental.dirty_windows_only}};
        for (int i = 0; i < 7; ++i) {
            values[std::string("keyboard.") + kKeyboardKeys[i]] = mac_key_name(cfg.keyboard.keys[i]);
            keyboard_map[kKeyboardKeys[i]] = mac_key_name(keyboard_target(cfg.keyboard, i));
        }
        values.update(json{{"automount.enabled", cfg.automount_enabled}, {"automount.allowHardLinks", cfg.automount_allow_hard_links},
                        {"interop.enabled", cfg.interop_enabled},
                        {"interop.appendHostPath", cfg.interop_append_host_path},
                        {"network.localhostForwarding", cfg.network_localhost_forwarding}, {"network.excludePorts", ports},
                        {"user.default", cfg.user_default}, {"user.passwordlessSudo", cfg.user_passwordless_sudo}, {"runtime.graphics", cfg.runtime_graphics}, {"proxy.mode", cfg.proxy_mode},
                        {"proxy.server", cfg.proxy_server}, {"proxy.bypass", cfg.proxy_bypass},
                        {"resources.maxDiskSize", cfg.max_disk_bytes % (1ull << 40) == 0
                                                      ? std::to_string(cfg.max_disk_bytes >> 40) + "T"
                                                      : std::to_string(cfg.max_disk_bytes >> 30) + "G"}});
        // N2: what the mode gives now (Automatic: the environment, then GNOME). Credentials never get here (host_proxy.cpp).
        const auto eff = effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, [&ctx] { return host_proxy_for(ctx); });
        std::string proxy_effective;
        if (!eff.http.empty()) proxy_effective += "http " + eff.http;
        if (!eff.https.empty()) proxy_effective += (proxy_effective.empty() ? "" : ", ") + std::string("https ") + eff.https;
        if (proxy_effective.empty()) proxy_effective = "No proxy";
        else for (const auto& b : eff.bypass) proxy_effective += (&b == &eff.bypass.front() ? "; skipped for " : ", ") + b;
        if (cfg.proxy_mode == "auto") for (const auto& w : eff.warnings) proxy_effective += ". " + w;   // a manual entry may hold credentials
        return wsm::http::json_response(200, json{
            {"path", path_utf8(path)},
            {"proxy_effective", proxy_effective},
            {"values", values},
            {"keyboard_map", keyboard_map},
            {"interop_allow", cfg.interop_allow},
            {"warnings", cfg.warnings},
            {"applies", applies}});
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/wsmacconfig", [&ctx, path_utf8](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        if (!j.contains("key") || !j["key"].is_string() || !j.contains("value")) return fail(400, "Send a key and a value.");
        const std::string key = j["key"].get<std::string>();
        const json& v = j["value"];
        const std::string value = v.is_boolean() ? (v.get<bool>() ? "true" : "false") : v.is_string() ? v.get<std::string>() : std::string("\x01");
        if (const auto why = wsmac_config_value_error(key, value); !why.empty()) return fail(400, key + ": " + why);
        const auto path = wsmac_config_path();
        const auto dot = key.find('.');
        // Read, change and write under conf_mutex(), as the ports routes do.
        bool capture_turned_on = false, keyboard = false;
        std::string refusal;
        WsmacConfig next;
        switch (update_conf_file(path, [&](std::string& text) {
            // L-603: the host desktop keeps Super+letter shortcuts unless Capture is on, so the switch to mac-style
            // turns it on in the same write. Only the switch: the user may turn it off again afterwards.
            if (key == "keyboard.preset" && value == "mac-style") {
                const auto before = parse_wsmac_config(text).keyboard;
                capture_turned_on = !before.mac_style && !before.capture_system_keys;
            }
            text = set_wsmac_config_value(text, key.substr(0, dot), key.substr(dot + 1), value);
            if (capture_turned_on) text = set_wsmac_config_value(text, "keyboard", "captureSystemKeys", "true");
            // KB-1: the whole [keyboard] must still leave a Command key; checked on the new text.
            keyboard = key.rfind("keyboard.", 0) == 0;
            next = keyboard ? parse_wsmac_config(text) : WsmacConfig{};
            if (keyboard && std::find(next.warnings.begin(), next.warnings.end(), kKeyboardNoCommand) != next.warnings.end()) {
                refusal = key + ": this change leaves no Command key. Set another key to command first.";
                return false;
            }
            return true;
        })) {
            case ConfResult::CannotRead: return fail(500, "Quince can't read " + path_utf8(path) + ".");
            case ConfResult::Refused: return fail(400, refusal);
            case ConfResult::CannotWrite: return fail(500, "Quince can't write " + path_utf8(path) + ".");
            case ConfResult::Saved: break;
        }
        if (keyboard && ctx.apply_keyboard) ctx.apply_keyboard(next.keyboard);   // at once, no macOS restart
        if (key == "input.scrollDirection" && ctx.apply_scroll) ctx.apply_scroll(value == "natural");   // WSMac B-6: at once
        if (key == "automount.allowHardLinks") ctx.share.set_allow_hard_links(value == "true");   // L-106: at once
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", find_settable_key(key)->now ? "now" : "next-start"},
                                                  {"capture_turned_on", capture_turned_on}});
    }, kDefault, true, false});

    // Settings > Developer "Open .wsmacconfig": only the user's own file, never a path from the
    // request. A missing file is created with a header so the editor has something to show.
    r.add({"POST", "/api/settings/wsmacconfig/open", [&ctx, path_utf8](const HttpRequest& req, const json& j) {
        const auto path = wsmac_config_path();
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            std::filesystem::create_directories(path.parent_path(), ec);
            std::ofstream out(path, std::ios::binary);
            out << "# Quince settings: [section] lines and key = value lines.\n"
                   "# A line starting with # or ; is a comment. See docs/settings.md for every key.\n";
            if (!out.flush()) return wsm::http::json_response(500, json{{"ok", false}, {"error", "Quince can't create " + path_utf8(path) + "."}});
        }
        if (!open_with_default(ctx, path)) return wsm::http::json_response(500, json{{"ok", false}, {"error", "Quince couldn't open " + path_utf8(path) + "."}});
        return wsm::http::json_response(200, json{{"ok", true}, {"path", path_utf8(path)}});
    }, kDefault, true, false});

    // File access for wsmac sessions (C0, L-314): WSMac only opens the Sharing pane in macOS and
    // reads the result; the user turns the switch on or off there.
    const auto guest_command = [&ctx](const std::string& command, std::string* out) { return run_guest_command(ctx, command, out); };
    r.add({"GET", "/api/settings/file-access", [&ctx, guest_command](const HttpRequest& req, const json& j) {
        std::vector<std::string> names;
        if (ctx.share.enabled())
            for (const auto& s : ctx.share.shares()) names.push_back(s.name);
        std::string out;
        const int rc = guest_command(file_access_probe_command(names), &out);
        return wsm::http::json_response(200, json{{"state", file_access_state(rc, out)}, {"steps", file_access_steps(true)}});
    }, 30s, false, false});

    r.add({"POST", "/api/settings/file-access/open", [&ctx, guest_command](const HttpRequest& req, const json& j) {
        // {"enable": false} only changes the steps shown ("turn off"); the pane is the same.
        const bool enable = !j.is_object() || !j.contains("enable") || !j["enable"].is_boolean() || j["enable"].get<bool>();
        std::string out;
        const int rc = guest_command(file_access_open_command(), &out);
        if (rc == -1) return wsm::http::json_response(409, json{{"ok", false}, {"error", "Start macOS first."}});
        if (rc != 0) return wsm::http::json_response(500, json{{"ok", false}, {"error", "macOS didn't open System Settings."}});
        return wsm::http::json_response(200, json{{"ok", true}, {"steps", file_access_steps(enable)}});
    }, 30s, false, false});

    r.add({"GET", "/api/settings/auto-start", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"enabled\":") + (auto_start_enabled(ctx) ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    // Every settings switch takes exactly a JSON bool (Settings map); anything else is 400.
    const auto bool_body = [](const json& j) -> std::optional<bool> {
        if (!j.is_object() || !j.contains("enabled") || !j["enabled"].is_boolean()) return std::nullopt;
        return j["enabled"].get<bool>();
    };
    const auto need_bool = [] { return wsm::http::json_response(400, json{{"ok", false}, {"error", "enabled must be true or false."}}); };
    r.add({"POST", "/api/settings/auto-start", [&ctx, bool_body, need_bool](const HttpRequest& req, const json& j) {
        const auto enabled = bool_body(j);
        if (!enabled) return need_bool();
        // The unit's enabled state is the setting (no marker file).
        if (!configure_startup(ctx, *enabled))
            return wsm::http::json_response(500, json{{"ok", false}, {"error", "systemctl --user couldn't change quinced.service."}});
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", "now"}});
    }, kDefault, true, false});

    r.add({"GET", "/api/settings/idle-shutdown", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"enabled\":") +
                             (std::filesystem::exists(std::filesystem::path(ctx.root) / "runtime/config/idle-shutdown") ? "true" : "false") +
                             ",\"host_mib\":" + std::to_string(wsm::core::host_total_ram_bytes() >> 20) + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/idle-shutdown", [&ctx, bool_body, need_bool](const HttpRequest& req, const json& j) {
        const auto on = bool_body(j);
        if (!on) return need_bool();
        std::error_code iec;
        const auto marker = std::filesystem::path(ctx.root) / "runtime/config/idle-shutdown";
        if (*on) {
            std::filesystem::create_directories(marker.parent_path(), iec);
            if (!(std::ofstream(marker) << "on\n")) return wsm::http::json_response(500, json{{"ok", false}, {"error", "Quince couldn't save the setting."}});
        } else if (!std::filesystem::remove(marker, iec) && iec) {
            return wsm::http::json_response(500, json{{"ok", false}, {"error", "Quince couldn't save the setting."}});
        }
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", "now"}});
    }, kDefault, true, false});

    // Settings map: memory 4096 <= m <= host - 4096 MiB (Linux keeps 4 GB), cpus 2 <= c <= min(16, host).
    const auto host_mib_now = [] { return static_cast<long long>(wsm::core::host_total_ram_bytes() >> 20); };
    const auto max_cpus_now = [] { return std::max(2, std::min(static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN)), 16)); };
    r.add({"GET", "/api/settings/resources", [&ctx, host_mib_now, max_cpus_now](const HttpRequest& req, const json& j) {
        int cpus = 4; uint64_t mib = 5120;
        ctx.runtime.resources(cpus, mib);
        const long long host_mib = host_mib_now();
        return wsm::http::json_response(200, json{{"cpus", cpus}, {"memory_mib", mib}, {"host_cpus", sysconf(_SC_NPROCESSORS_ONLN)},
                                                  {"host_mib", host_mib}, {"max_cpus", max_cpus_now()},
                                                  // Same cap as POST: below 8 GB of host memory it is under 4096, so no size is offered.
                                                  {"max_mib", std::max(0LL, host_mib - 4096) / 1024 * 1024},
                                                  {"host_commit_free_mib", wsm::core::host_avail_ram_bytes() >> 20},
                                                  {"running", ctx.runtime.status().pid != 0}});
    }, kDefault, true, false});

    // Checked before the job starts, so a bad body is a 400 at once (never a job that fails).
    r.add({"POST", "/api/settings/resources", [host_mib_now, max_cpus_now, move_wait, job = serial_job(ctx, fixed_kind("resources"), [&ctx](const HttpRequest& req, const json& j) {
        // R1: saved for the next start, or applied now by a restart the user agreed to.
        int old_cpus = 0;
        uint64_t old_mib = 0;
        ctx.runtime.resources(old_cpus, old_mib);
        const int new_cpus = j.at("cpus").get<int>();
        const uint64_t new_mib = j.at("memory_mib").get<uint64_t>() / 256 * 256;
        wsm::runtime::RestartSteps s;
        s.running = [&ctx] { return ctx.runtime.status().pid != 0; };
        s.stop = [&ctx](std::string& e) { return ctx.runtime.shutdown(e); };
        s.apply = [&ctx, new_cpus, new_mib](std::string& e) { return ctx.runtime.set_resources(new_cpus, new_mib, e); };
        s.undo = [&ctx, old_cpus, old_mib](std::string& e) { return ctx.runtime.set_resources(old_cpus, old_mib, e); };
        s.start = [&ctx](std::string& e) { return ctx.runtime.ensure_running(e); };
        const json out = wsm::runtime::apply_change(s, j.value("restart", false));
        return wsm::http::json_response(out.at("ok") == true ? 200 : 400, out);
    })](const HttpRequest& req, const json& j) {
        const auto bad = [](const std::string& why) { return wsm::http::json_response(400, json{{"ok", false}, {"error", why}}); };
        if (!j.is_object() || !j.contains("cpus") || !j["cpus"].is_number_integer() || !j.contains("memory_mib") || !j["memory_mib"].is_number_integer())
            return bad("Send cpus and memory_mib as whole numbers.");
        if (j.contains("restart") && !j["restart"].is_boolean()) return bad("restart must be true or false.");
        const long long cpus = j["cpus"].get<long long>(), mib = j["memory_mib"].get<long long>(), cap = host_mib_now() - 4096;
        const int max_cpus = max_cpus_now();
        if (cpus < 2 || cpus > max_cpus) return bad("Choose between 2 and " + std::to_string(max_cpus) + " CPU cores.");
        if (mib < 4096) return bad("Memory must be at least 4 GB: macOS needs it.");
        if (mib > cap) return bad(cap < 4096 ? "This computer has too little memory for macOS: it needs 8 GB or more."
                                             : "Memory can be at most " + std::to_string(cap / 1024) + " GB: Linux keeps 4 GB.");
        if (auto w = move_wait()) return *w;
        return job(req, j);
    }, kDefault, true, false});

    // P3 R3 (TD-52): the selected instance's GPU. "auto" or reims-ctl's number (from 1); applied
    // at the next start, like the resources. A refused GPU at start falls back on its own.
    const auto gpu_list = [&ctx] {
        std::string out;
        return ctx.runtime.reims_command("gpus", &out) == 0 ? wsm::runtime::parse_reims_gpus(out) : std::vector<wsm::runtime::GpuInfo>{};
    };
    r.add({"GET", "/api/settings/gpu", [&ctx, gpu_list](const HttpRequest& req, const json& j) {
        const auto gpus = gpu_list();
        json list = json::array();
        for (const auto& g : gpus) list.push_back({{"index", g.index}, {"name", g.name}});
        const auto sel = wsm::runtime::selected_gpu(gpus, wsm::runtime::read_vm_toml(ctx.runtime.current().vm_toml()).value_or(wsm::runtime::VmToml{}).gpu);
        return wsm::http::json_response(200, json{{"gpus", list}, {"selected", sel ? json(*sel) : json("auto")}});
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/gpu", [&ctx, gpu_list, move_wait](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        if (auto w = move_wait()) return *w;
        const auto vm = ctx.runtime.current();
        std::string choice;
        if (j.contains("gpu") && j["gpu"].is_string() && j["gpu"] == "auto") choice = "auto";
        else if (j.contains("gpu") && j["gpu"].is_number_integer()) {
            const auto n = j["gpu"].get<long long>();
            for (const auto& g : gpu_list())
                if (g.index == n) choice = std::to_string(n);
        }
        if (choice.empty()) return fail(400, "Choose \"auto\" or a GPU from the list.");
        if (wsm::runtime::running_instance(ctx.root) == vm.name) return fail(409, "Stop " + vm.name + " first: the GPU applies at the next start.");
        if (std::filesystem::exists(vm.setup_running())) return fail(409, "macOS is still being set up.");
        if (ctx.runtime.reims_command(wsm::runtime::set_gpu_args(vm, choice)) != 0) return fail(500, "Quince couldn't save the GPU choice.");
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", "next-start"}});
    }, kDefault, true, false});

    // P3 N3: Settings > SSH. The switch is only access from this computer (P2's Include block);
    // Remote Login in macOS stays on because Quince itself runs over SSH. Paths and fingerprints
    // only: no key material is ever read into an answer.
    const auto ssh_paths = [&ctx](std::ostream& err) {
        const auto env = [](const char* n) { const char* v = std::getenv(n); return std::string(v ? v : ""); };
        return wsmac::integrate_paths(env("HOME"), env("XDG_CONFIG_HOME"), env("XDG_DATA_HOME"), ctx.root,
                                      wsm::core::stable_tool_path(wsm::product::kUserCliExe), err);   // C2 (P8): never the AppImage mount
    };
    // "SHA256:..." of the first key in a .pub or known_hosts file ("" when there is none).
    const auto fingerprint = [](const std::filesystem::path& f) -> std::string {
        std::string out;
        std::error_code ec;
        if (!std::filesystem::exists(f, ec) || run_capture({wsm::runtime::system_tool("ssh-keygen"), "-lf", f.string()}, &out) != 0) return {};
        std::istringstream line(out.substr(0, out.find('\n')));
        std::string bits, fp;
        line >> bits >> fp;
        return fp.rfind("SHA256:", 0) == 0 ? fp : std::string{};
    };
    r.add({"GET", "/api/settings/ssh", [&ctx, ssh_paths, fingerprint](const HttpRequest& req, const json& j) {
        std::ostringstream err;
        const auto p = ssh_paths(err);
        const std::string key = wsm::runtime::ssh_private_key_path(ctx.root);
        return wsm::http::json_response(200, json{{"enabled", p && wsmac::integrated(*p)}, {"port", runtime_ssh_port(ctx.root, ctx.runtime.current().name)},
                                                  {"key", key}, {"key_fingerprint", key.empty() ? "" : fingerprint(key + ".pub")},
                                                  {"host_key_fingerprint", fingerprint(wsm::runtime::guest_known_hosts(ctx.root))},
                                                  {"command", std::string("ssh ") + wsm::product::kGuestHostKeyAlias}});
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/ssh", [&ctx, ssh_paths, move_wait](const HttpRequest& req, const json& j) {
        const auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        if (!j.is_object() || j.size() != 1) return fail(400, "Send enabled (true or false) or port (a whole number).");
        if (j.contains("enabled")) {
            if (!j["enabled"].is_boolean()) return fail(400, "enabled must be true or false.");
            std::ostringstream err;
            const auto p = ssh_paths(err);
            if (p && p->exe.empty() && j["enabled"].get<bool>()) {
                const char* image = std::getenv("APPIMAGE");
                return fail(409, std::string("Run `") + (image ? image : "Quince.AppImage") + " install` first: the ssh entry needs a path that lasts.");
            }
            const bool ok = p && (j["enabled"].get<bool>() ? wsmac::integrate(*p, err) : wsmac::integrate_remove(*p, err));
            if (!ok) {
                std::string why = err.str();
                while (!why.empty() && why.back() == '\n') why.pop_back();
                return fail(500, why.empty() ? "Quince couldn't change ~/.ssh/config." : why);
            }
            return wsm::http::json_response(200, json{{"ok", true}, {"applies", "now"}});
        }
        if (!j.contains("port") || !j["port"].is_number_integer()) return fail(400, "port must be a whole number.");
        if (auto w = move_wait()) return *w;   // I1: vm.toml must not change under a storage move
        // Settings map: 1024..65535, not Quince's own ports or a ports.rules host port, free on 127.0.0.1 and ::1.
        const long long port = j["port"].get<long long>();
        const auto vm = ctx.runtime.current();
        if (port < 1024 || port > 65535) return fail(400, "Choose a port between 1024 and 65535.");
        if (port == wsm::core::api_port() || port == wsm::core::webdav_port()) return fail(400, "Port " + std::to_string(port) + " is one of Quince's own ports.");
        for (const int rule : tcp_rule_ports())
            if (rule == port) return fail(400, "Port " + std::to_string(port) + " is a host port in your port rules.");
        if (wsm::runtime::running_instance(ctx.root) == vm.name) return fail(409, "Stop " + vm.name + " first: the port applies at the next start.");
        for (const int other : other_instances_ssh_ports(ctx.root, vm))
            if (other == port) return fail(400, "Port " + std::to_string(port) + " is the SSH port of another macOS instance.");
        if (port != runtime_ssh_port(ctx.root, vm.name) && !tcp_port_free(static_cast<int>(port)))
            return fail(400, "Port " + std::to_string(port) + " is already in use on this computer.");
        if (std::filesystem::exists(vm.setup_running())) return fail(409, "macOS is still being set up.");
        if (ctx.runtime.reims_command(wsm::runtime::set_ssh_port_args(vm, static_cast<int>(port))) != 0) return fail(500, "Quince couldn't save the SSH port.");
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", "next-start"}});
    }, kDefault, true, false});

    r.add({"GET", "/api/setup/frame", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // L-318: the selected instance's QMP socket (the one being set up), not the default's.
        wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
        const auto ppm = std::filesystem::path(ctx.root) / "cache/tmp/wsm_setup_frame.ppm";
        const std::string ppm_path = ppm.string();
        // C2: QEMU writes into an existing file and keeps its mode, so the guest's screen stays 0600.
        wsm::core::ensure_private_dir(ppm.parent_path());
        if (const int fd = wsm::core::secret_detail::open_retry(ppm_path.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600); fd >= 0) {
            const bool narrowed = fchmod(fd, 0600) == 0;
            ::close(fd);
            if (!narrowed) return wsm::http::json_response(503, {{"error", "The setup screen file couldn't be made private."}});
        } else {
            return wsm::http::json_response(503, {{"error", "The setup screen file couldn't be opened."}});
        }
        std::string qerr;
        std::vector<uint8_t> bmp;
        if (qmp.capture_screendump_ppm(ppm_path, qerr) && wsm::core::ppm_file_to_bmp_bytes(ppm_path, bmp)) {
            std::string body(reinterpret_cast<const char*>(bmp.data()), bmp.size());
            resp = http_response(200, "OK", body, "image/bmp");
        } else {
            resp = http_response(503, "Service Unavailable", "{\"error\":\"" + json_escape_str(qerr) + "\"}");
        }
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/setup/click", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const int x = j.at("x").get<int>(), y = j.at("y").get<int>();
        wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
        bool ok = qmp.send_mouse_click(x, y, "left");
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/setup/key", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const auto qcode = qcode_field(j);
        if (!qcode) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid key.\"}");
        wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
        bool ok = qmp.send_key_qcode(*qcode);
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/setup/telemetry", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        uint64_t disk_bytes = 0;
        std::error_code ec;
        auto disk_p = std::filesystem::path(ctx.runtime.vm_dir()) / "disk.qcow2";
        if (std::filesystem::exists(disk_p, ec)) disk_bytes = std::filesystem::file_size(disk_p, ec);
        bool has_template = std::filesystem::exists(std::filesystem::path(ctx.root) / "runtime/templates/macos-base.qcow2", ec);
        std::ostringstream oss;
        oss << "{\"disk_mb\":" << (disk_bytes / (1024ULL * 1024ULL))
            << ",\"host_free_ram_mb\":" << (wsm::core::host_avail_ram_bytes() / (1024ULL * 1024ULL))
            << ",\"has_template\":" << (has_template ? "true" : "false") << "}";
        resp = http_response(200, "OK", oss.str());
        return resp;
    }, kDefault, true, false});

    // UI-1: the Manager's theme ("system" follows GNOME's light/dark) and accent ("system" is GNOME's accent-color, or
    // #rrggbb), as lines in runtime/config/theme. Per-user UI state, so not a quince.conf key. The colour style is one of
    // five names (styles.css data-style; orchard is the default); any other value, such as an old "fluent", reads as orchard.
    const auto theme_file = std::filesystem::path(ctx.root) / "runtime/config/theme";
    const auto lower = [](std::string v) {
        for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return v;
    };
    const auto valid_style = [lower](const std::string& s) {
        const auto v = lower(s);
        return v == "orchard" || v == "pear" || v == "graphite" || v == "evergreen" || v == "high-contrast";
    };
    const auto read_theme = [theme_file, valid_style, lower] {
        json t{{"theme", "system"}, {"accent", "system"}, {"style", "orchard"}};
        std::ifstream in(theme_file);
        for (std::string line; std::getline(in, line);) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const auto k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "theme" || k == "accent") t[k] = v;
            if (k == "style" && valid_style(v)) t[k] = lower(v);   // a hand-edited "Pear" reads as "pear"
        }
        return t;
    };
    r.add({"GET", "/api/settings/theme", [&ctx, read_theme](const HttpRequest& req, const json& j) {
        json t = read_theme();
        t["accent_system"] = t["accent"] == "system" ? gnome_accent(ctx) : std::string("#3584e4");   // GNOME is asked only when it is used
        return wsm::http::json_response(200, t);
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/theme", [&ctx, read_theme, theme_file, valid_style](const HttpRequest& req, const json& j) {
        json t = read_theme();
        const auto valid_accent = [](const std::string& v) {
            return v == "system" || (v.size() == 7 && v[0] == '#' && v.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos);
        };
        const auto take = [&](const char* key, const auto& ok) {
            const auto f = j.find(key);
            if (f == j.end()) return true;
            if (!f->is_string() || !ok(f->get<std::string>())) return false;
            std::string v = f->get<std::string>();
            for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            t[key] = v;
            return true;
        };
        const bool ok = take("theme", [](const std::string& v) { return v == "system" || v == "light" || v == "dark"; }) &&
                        take("accent", valid_accent) && take("style", valid_style);
        if (!ok) return wsm::http::json_response(400, json{{"ok", false}, {"error", "Choose a theme (system, light, dark), an accent (system or #rrggbb), a style (orchard, pear, graphite, evergreen, high-contrast)."}});
        std::error_code ec;
        std::filesystem::create_directories(theme_file.parent_path(), ec);
        if (!wsm::core::write_secret_file(theme_file, "theme=" + t["theme"].get<std::string>() + "\naccent=" + t["accent"].get<std::string>() +
                                                      "\nstyle=" + t["style"].get<std::string>() + "\n"))
            return wsm::http::json_response(500, json{{"ok", false}, {"error", "Couldn't save the theme."}});
        return wsm::http::json_response(200, json{{"ok", true}});
    }, kDefault, true, false});

    r.add({"GET", "/api/apps", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::lock_guard<std::mutex> lock(ctx.apps_mu);
        resp = http_response(200, "OK", ctx.apps.to_json());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/remove", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string app_id = j.at("id").get<std::string>();
        wsm::runtime::AppBundleInfo gone;
        if (find_app(ctx, app_id, gone)) {
            if (ctx.on_app_removed) ctx.on_app_removed(gone);   // P3: the app's launchers
            // Remove the app from the runtime too (only bundles WSM installed in /Applications).
            // Apps that ship with macOS (Safari, …) are only taken off the library.
            if (gone.id.rfind("com.apple.", 0) != 0 &&
                gone.bundle_path.rfind("/Applications/", 0) == 0 && gone.bundle_path.find("..") == std::string::npos &&
                gone.bundle_path.size() > 18 && gone.bundle_path.find('\'') == std::string::npos) {
                std::string b = gone.bundle_path;
                std::thread([&ctx, b] {
                    run_guest_command(ctx, "pkill -f '" + b + "/Contents/MacOS/'; sudo rm -rf '" + b + "'", nullptr, 60000);
                }).detach();
            }
            std::error_code rec;
            if (const auto png = wsm::runtime::app_icon_file(ctx.root, gone.id, ".png"); !png.empty()) std::filesystem::remove(png, rec);
        }
        bool removed;
        {
            // apps_mu also guards hidden-apps.txt: the app sync rewrites it under the same lock.
            std::lock_guard<std::mutex> lock(ctx.apps_mu);
            removed = ctx.apps.remove_app(app_id);
            // Taken off on purpose: the app sync mustn't bring it back (Apple's apps stay in macOS;
            // others until their removal there has finished).
            if (removed) {
                const auto file = std::filesystem::path(ctx.root) / "runtime/config/hidden-apps.txt";
                std::string text;
                {
                    std::ifstream in(file);
                    for (std::string l; std::getline(in, l);) if (!l.empty() && l != app_id) text += l + "\n";
                }
                wsm::core::write_secret_file(file, text + app_id + "\n");
            }
        }
        resp = http_response(200, "OK", std::string("{\"ok\":") + (removed ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    // P3 M3: Pin to dash. Adds or removes quince.<id>.desktop in GNOME Shell's favorite-apps; nothing else in the list changes.
    r.add({"POST", "/api/apps/pin", [&ctx](const HttpRequest& req, const json& j) {
        const auto id = j.find("id"), pinned = j.find("pinned");
        if (id == j.end() || !id->is_string() || pinned == j.end() || !pinned->is_boolean())
            return wsm::http::json_response(400, {{"ok", false}, {"error", "id and pinned are required."}});
        AppBundleInfo app;
        if (!wsm::runtime::valid_desktop_bundle_id(id->get<std::string>()) || !find_app(ctx, id->get<std::string>(), app))
            return wsm::http::json_response(404, {{"ok", false}, {"error", "That app isn't in the library."}});
        const std::string entry = std::string(wsm::product::kAppIdPrefix) + app.id + ".desktop";
        static std::mutex dash_mu;   // get then set is one change: two quick pins must not lose one
        std::lock_guard<std::mutex> dash_lock(dash_mu);
        std::string cur;
        if (run_gsettings(ctx, {"get", "org.gnome.shell", "favorite-apps"}, &cur) != 0)
            return wsm::http::json_response(500, {{"ok", false}, {"error", dash_error()}});
        std::vector<std::string> favs;   // the quoted names of the GVariant list "['a.desktop', 'b.desktop']"
        for (size_t at = 0; (at = cur.find('\'', at)) != std::string::npos;) {
            const size_t end = cur.find('\'', at + 1);
            if (end == std::string::npos) break;
            favs.push_back(cur.substr(at + 1, end - at - 1));
            at = end + 1;
        }
        const auto have = std::find(favs.begin(), favs.end(), entry);
        if (pinned->get<bool>() == (have != favs.end())) return wsm::http::json_response(200, {{"ok", true}});   // nothing to change
        if (pinned->get<bool>()) favs.push_back(entry); else favs.erase(have);
        std::string value = "[";
        for (size_t i = 0; i < favs.size(); ++i) value += (i ? ", '" : "'") + favs[i] + "'";
        value += "]";
        if (run_gsettings(ctx, {"set", "org.gnome.shell", "favorite-apps", value}, nullptr) != 0)
            return wsm::http::json_response(500, {{"ok", false}, {"error", dash_error()}});
        return wsm::http::json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/install", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string file = j.at("path").get<std::string>();
        const auto chosen = j.find("chosen_by_user");
        if (chosen != j.end() && !chosen->is_boolean())
            return wsm::http::json_response(400, {{"ok", false}, {"error", "chosen_by_user must be true or false."}});
        // The source is untrusted input (A6): checked against the shares and the protected paths.
        auto protect = ctx.share.protected_paths();
        const auto own = share_protected_paths(ctx.root, wsm::core::exe_dir(), wsm::core::asset_dir());
        protect.insert(protect.end(), own.begin(), own.end());
        const auto checked = check_install_source(file, chosen != j.end() && chosen->get<bool>(),
                                                  effective_shares(load_shares(std::filesystem::path(ctx.root))), protect);
        if (const auto* why = std::get_if<std::string>(&checked)) return wsm::http::json_response(400, {{"ok", false}, {"error", *why}});
        const auto flag = [&j](const char* key, bool absent) {
            return j.contains(key) && j[key].is_boolean() ? j[key].get<bool>() : absent;
        };
        // accept_license absent = true: the Manager's drop-in accepts Xcode's licence silently,
        // intended behaviour per the owner (Q-P4-2, 2026-12-08). wsmac --xcode-install always sends it.
        uint64_t job = ctx.installer.start(std::get<InstallSource>(checked), flag("open_after", true), flag("accept_license", true), flag("ios_platform", false));
        resp = http_response(job ? 200 : 409, job ? "OK" : "Conflict",
                             job ? "{\"ok\":true,\"job\":" + std::to_string(job) + "}"
                                 : std::string("{\"ok\":false,\"error\":\"Another app is being installed. Try again when it finishes.\"}"));
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/add-builtin", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"path"}: an app that ships with macOS, e.g. /Applications/Safari.app.
        std::string app = j.at("path").get<std::string>();
        while (!app.empty() && (app.back() == '\r' || app.back() == '\n' || app.back() == ' ')) app.pop_back();
        // start_builtin also answers 0 for a bad path: check it first, so 409 only means busy.
        if (!is_guest_app_path(app)) return wsm::http::json_response(400, {{"ok", false}, {"error", "Choose an app in /Applications or /System/Applications."}});
        uint64_t job = ctx.installer.start_builtin(app, true, true);
        resp = http_response(job ? 200 : 409, job ? "OK" : "Conflict",
                             job ? "{\"ok\":true,\"job\":" + std::to_string(job) + "}"
                                 : std::string("{\"ok\":false,\"error\":\"Quince is busy adding another app. Try again when it finishes.\"}"));
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/apps/install/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.installer.status_json());
        return resp;
    }, kDefault, false, false});

    const auto refuse = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
    r.add({"POST", "/api/jobs/cancel", [&ctx, refuse](const HttpRequest& req, const json& j) {
        if (!j.contains("id") || !j["id"].is_number_unsigned() || j["id"].get<uint64_t>() == 0) return refuse(400, "Invalid job id.");
        switch (ctx.jobs.cancel(j["id"].get<uint64_t>())) {
            case wsm::runtime::JobRunner::Cancel::Ok: return wsm::http::json_response(200, json{{"ok", true}});
            case wsm::runtime::JobRunner::Cancel::Unknown: return refuse(404, "Unknown job.");
            case wsm::runtime::JobRunner::Cancel::NotCancellable: break;
        }
        return refuse(409, "This job can't be cancelled now.");
    }, kDefault, false, false});


    // P5 Q1 (L-12): quit WSMac from the command line, as the tray's Quit does (the guest shuts
    // down first). Token and Host checks as every route; the reply goes out before the exit.
    r.add({"POST", "/api/quit", [&ctx](const HttpRequest& req, const json& j) {
        if (!ctx.request_quit) return wsm::http::json_response(501, json{{"ok", false}, {"error", "Quit is not available."}});
        ctx.request_quit();
        return wsm::http::json_response(202, json{{"ok", true}});
    }, kDefault, false, false});

    r.add({"GET", "/api/jobs", [&ctx](const HttpRequest& req, const json& j) {
        const auto id_text = wsm::http::query_param(req.query, "id");
        uint64_t id = 0;
        bool valid = id_text && !id_text->empty() && id_text->size() <= 19;
        for (char c : id_text.value_or("")) valid = valid && c >= '0' && c <= '9';
        if (valid) id = std::stoull(*id_text);
        if (!valid || id == 0) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid job id.\"}");
        const auto status = ctx.jobs.status(id);
        if (!status) return http_response(404, "Not Found", "{\"ok\":false,\"error\":\"Unknown job.\"}");
        return wsm::http::json_response(200, *status);
    }, kDefault, false, false});

    register_storage_routes(r, ctx, [&ctx](const std::string& command, std::string* out) { return run_guest_command(ctx, command, out); });
    register_instance_routes(r, ctx);
}

} // namespace wsm::runtime
