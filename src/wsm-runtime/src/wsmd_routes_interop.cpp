// quinced's interop route group (P2, I25): guest interop, Git credentials, the developer tools
// and the keychain. Moved from wsmd_routes.cpp by P1 A5a; built since P2 D1 (R1), which ported the
// exec route to Linux and made the three beta.1 handlers compile (X1-X3 own their behaviour).
#include "wsm/wsmd_routes.hpp"
#include "wsmd_routes_internal.hpp"
#include "wsm/devtools.hpp"
#include "wsm/git_credential.hpp"
#include "wsm/guest_setup.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/host_proxy.hpp"
#include "wsm/interop.hpp"
#include "wsm/keychain.hpp"
#include "wsm/log_file.hpp"
#include "wsm/paths.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/wsmac_config.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>

// Every handler has the router's (request, body) signature; many use neither.
#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace wsm::runtime {

using wsm::http::HttpRequest;
using json = nlohmann::json;
using namespace routes_internal;   // kDefault, busy_response, read_file_text

namespace {

// ctx.guest_script, else run_guest_script over the guest's ssh while the guest link is connected; -1 when not.
int run_script(WsmdContext& ctx, const std::string& in, uint32_t timeout_ms, const std::function<void(const std::string&)>& on_line) {
    BusyGuard busy(ctx.guest_busy);   // P2-JOBS
    if (ctx.guest_script) return ctx.guest_script(in, timeout_ms, on_line);
    if (!ctx.guest_link.connected()) return -1;
    return run_guest_script(guest_ssh_for_root(ctx.root), in, timeout_ms, on_line);
}

std::string agent_script(const char* name) {
    return read_file_text((wsm::core::asset_dir() / "guest" / "agent" / name).string());
}

} // namespace

void register_interop_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    const std::filesystem::path runtime_log = std::filesystem::path(ctx.root) / "logs" / "runtime.log";
    // The only routes the guest may call (Host 10.0.2.2, interop token only, compared in constant
    // time by the router): start an allowlisted Linux program with plain flags and share paths.
    // Never a shell. Without a guest token the routes are left out: an empty token would make them
    // API-token routes.
    if (!ctx.interop_token.empty()) {
    // At most 5 launches per 10 s, whatever the guest sends.
    struct Launches { std::mutex m; std::deque<std::chrono::steady_clock::time_point> at; };
    auto launches = std::make_shared<Launches>();
    wsm::http::Route interop{"POST", "/api/interop/exec", [&ctx, launches](const HttpRequest& req, const json& j) {
        const auto cfg = load_wsmac_config(wsmac_config_path());
        if (!cfg.interop_enabled) return wsm::http::json_response(403, {{"ok", false}, {"error", "Interop is turned off."}});
        const auto body = decode_interop_body(j);
        if (!body) return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid request body."}});
        std::vector<InteropRule> rules;
        for (auto& rule : default_interop_rules())
            if (std::find(cfg.interop_allow.begin(), cfg.interop_allow.end(), rule.name) != cfg.interop_allow.end())
                rules.push_back(std::move(rule));
        const auto shares = ctx.share.enabled() ? ctx.share.shares() : std::vector<Share>{};
        const auto plan = plan_interop(body->second, body->first, rules, shares, interop_detail::realpath_of,
                                       [](const std::string& p) {
                                           struct stat st{};
                                           return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
                                       });
        if (const auto* err = std::get_if<std::string>(&plan))
            return wsm::http::json_response(400, {{"ok", false}, {"error", *err}});
        {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(launches->m);
            while (!launches->at.empty() && now - launches->at.front() >= std::chrono::seconds(10)) launches->at.pop_front();
            if (launches->at.size() >= 5) return wsm::http::json_response(429, {{"ok", false}, {"error", "too many launches"}});
            launches->at.push_back(now);
        }
        const auto& p = std::get<InteropPlan>(plan);
        const std::string err = ctx.interop_launch ? ctx.interop_launch(p) : launch_interop(p, shares);
        if (!err.empty()) return wsm::http::json_response(500, {{"ok", false}, {"error", err}});
        return wsm::http::json_response(200, {{"ok", true}});
    }, std::chrono::milliseconds(14000), false, false};   // F-19: gdbus 5 s + systemd-run 5 s, under the shim's 15 s
    interop.guest_reachable = true;   // H5: reachable from guest connections (peer_is_guest)
    interop.guest_token = ctx.interop_token;
    r.add(std::move(interop));
    // P4 E3: the guest's git-credential-wsmac asks the host's git (and so its credential helpers)
    // for an https credential. Off unless [interop] gitCredentials=true; read per request, so
    // turning it off stops the next request. The credential is only in git's stdin and stdout and
    // in this exchange; the log gets op, host and exit code.
    // Security review L1: one git call at a time, so a guest cannot hold every connection or open
    // many Git Credential Manager windows; another request meanwhile gets 429 at once.
    auto git_cred_busy = std::make_shared<std::mutex>();
    wsm::http::Route git_cred{"POST", "/api/interop/git-credential", [&ctx, git_cred_busy, runtime_log](const HttpRequest& req, const json& j) {
        const auto cfg = load_wsmac_config(wsmac_config_path());
        if (!cfg.interop_enabled || !cfg.interop_git_credentials)
            return wsm::http::json_response(403, {{"ok", false},
                {"error", "Git credential sharing is off. Set [interop] gitCredentials=true in quince.conf."}});
        const std::string op = j.contains("op") && j["op"].is_string() ? j["op"].get<std::string>() : std::string();
        const auto text = j.contains("input") ? decode_interop_base64(j["input"]) : std::nullopt;
        if (!wsm::runtime::git_credential_verb(op) || !text)
            return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid request body."}});
        const auto input = wsm::runtime::git_credential_input(op, *text);
        if (input.index() == 1) return wsm::http::json_response(400, {{"ok", false}, {"error", std::get<1>(input)}});
        const std::string& clean = std::get<0>(input);
        // Security review M1: only hosts the user listed, for get, store and erase alike (a listed
        // host's rotated or revoked token reaches the host's store; no other host's is read or changed).
        const std::string cred_host = wsm::runtime::git_credential_host(clean);
        if (!wsm::runtime::git_credential_host_allowed(cred_host, cfg.interop_git_credential_hosts)) {
            wsm::runtime::append_log(runtime_log,
                                     "git credential " + op + " " + cred_host + " refused: not in gitCredentialHosts\n");
            return wsm::http::json_response(403, {{"ok", false},
                {"error", cred_host + " is not in [interop] gitCredentialHosts in quince.conf."}});
        }
        std::unique_lock<std::mutex> one_at_a_time(*git_cred_busy, std::try_to_lock);
        if (!one_at_a_time.owns_lock())
            return wsm::http::json_response(429, {{"ok", false}, {"error", "Another Git credential request is running. Try again."}});
        std::string output;
        const int rc = ctx.git_credential
            ? ctx.git_credential(wsm::runtime::git_credential_verb(op), clean, output)
            : [&] {
                  const auto git = wsm::runtime::host_git_exe(ctx.share.shares());
                  // 120 s: a credential helper may wait for the user in its own window.
                  return git.empty() ? -2 : wsm::runtime::run_git_credential(git, wsm::runtime::git_credential_verb(op), clean, output, 120000,
                                                                                   std::filesystem::path(ctx.root) / "cache" / "tmp");
              }();
        wsm::runtime::append_log(runtime_log, "git credential " + op + " " + cred_host + " -> " +
                                 std::to_string(rc) + "\n");
        if (rc == -2) return wsm::http::json_response(404, {{"ok", false}, {"error", "git is not installed on this computer."}});
        if (rc != 0)
            return wsm::http::json_response(502, {{"ok", false}, {"error", "git gave no credential (exit " + std::to_string(rc) + ")."}});
        return wsm::http::json_response(200, {{"ok", true}, {"output", wsm::runtime::base64_encode(wsm::runtime::git_credential_output(output))}});
    }, std::chrono::milliseconds(130000), false, false};
    git_cred.guest_reachable = true;
    git_cred.guest_token = ctx.interop_token;
    r.add(std::move(git_cred));
    }

    // P4 M4.1: the Command Line Tools and MacPorts (L-405). Installing them accepts Apple's licence, so the
    // request must say so; only quince --devtools --accept-license sends it.
    r.add({"POST", "/api/devtools/install", [&ctx](const HttpRequest& req, const json& j) {
        if (!j.is_object() || !j.contains("accept_license") || !j["accept_license"].is_boolean() || !j["accept_license"].get<bool>())
            return wsm::http::json_response(400, json{{"ok", false}, {"error",
                "Installing the developer tools accepts Apple's Command Line Tools licence. Run again with --accept-license."}});
        if (ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start_controlled("devtools", [&ctx](wsm::runtime::JobControl& c) -> json {
            const auto raw = agent_script("wsmac-devtools.sh");
            std::string script;   // without CR: a CRLF checkout must not reach sh
            std::copy_if(raw.begin(), raw.end(), std::back_inserter(script), [](char ch) { return ch != '\r'; });
            if (script.empty()) return {{"ok", false}, {"error", "wsmac-devtools.sh is missing from this Quince install."}};
            const auto cfg = load_wsmac_config(wsmac_config_path());
            std::string in;
            try {
                in = devtools_stdin(script, kPortPin, proxy_env(effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, [&] { return host_proxy_for(ctx); })), true);
            } catch (const std::invalid_argument& e) {
                return {{"ok", false}, {"error", std::string("The proxy setting can't be sent to macOS: ") + e.what()}};
            }
            std::vector<std::string> lines;
            const auto on_line = [&](const std::string& l) {
                keep_devtools_line(lines, l);
                if (l.rfind("STAGE ", 0) == 0) c.progress(0, l.substr(6));
            };
            const int rc = run_script(ctx, in, kDevtoolsTimeoutMs, on_line);
            if (rc == -1) return {{"ok", false}, {"error", "Start macOS first."}};
            if (rc == kGuestScriptTimedOut)   // L-405: ssh is cut, but softwareupdate in macOS goes on
                return {{"ok", false}, {"error", "The developer tools install took longer than 3 hours, so Quince stopped waiting. "
                                                 "softwareupdate may still be running in macOS: run quince --devtools --accept-license again later."}};
            const auto r = devtools_result(rc, lines);
            if (!r.ok) return {{"ok", false}, {"error", r.error}};
            if (!wsm::core::write_secret_file(ctx.runtime.current().config_dir() / "devtools", r.line + "\n"))
                return {{"ok", false}, {"error", "The developer tools are installed, but Quince could not record it."}};
            return {{"ok", true}, {"clt", r.clt}, {"port", r.port}};
        }, true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

    // P4 K1: an identity or profile into the guest's login keychain, and a keychain unlock for
    // codesign over ssh. Passwords travel on ssh's stdin only (D-9); the keychain password is the
    // runtime password, which never leaves the host otherwise.
    const auto keychain_job = [&ctx](std::function<std::string(const std::string& script, const std::string& kc_password)> make_stdin) {
        return [&ctx, make_stdin]() -> json {
            const auto raw = agent_script("wsmac-keychain.sh");
            std::string script;   // without CR: a CRLF checkout must not reach sh
            std::copy_if(raw.begin(), raw.end(), std::back_inserter(script), [](char ch) { return ch != '\r'; });
            if (script.empty()) return {{"ok", false}, {"error", "wsmac-keychain.sh is missing from this Quince install."}};
            std::string kc, why;
            if (!read_runtime_password(ctx.root, kc, why)) return {{"ok", false}, {"error", "The macOS account password is not available: " + why}};
            std::string in;
            try { in = make_stdin(script, kc); } catch (const std::invalid_argument& e) { return {{"ok", false}, {"error", e.what()}}; }
            std::string result, error;
            const auto on_line = [&](const std::string& l) {
                if (l.rfind("KEYCHAIN ", 0) == 0) result = l.substr(9);
                if (l.rfind("ERROR ", 0) == 0) error = l.substr(6);
            };
            const int rc = run_script(ctx, in, 120000, on_line);
            if (rc == -1) return {{"ok", false}, {"error", "Start macOS first."}};
            if (rc != 0 || result.empty()) return {{"ok", false}, {"error", error.empty() ? "The keychain step failed (exit " + std::to_string(rc) + ")." : error}};
            return {{"ok", true}, {"result", result}};
        };
    };
    r.add({"POST", "/api/keychain/import", [&ctx, keychain_job](const HttpRequest& req, const json& j) {
        const auto f = j.find("file");
        const auto p = f != j.end() && f->is_string() ? std::filesystem::path(f->get<std::string>()) : std::filesystem::path();
        const auto kind = keychain_item_kind(p);
        if (!kind || !p.is_absolute())
            return wsm::http::json_response(400, json{{"ok", false}, {"error", "Give the full path of a .p12, .pfx, .mobileprovision or .provisionprofile file."}});
        if (ctx.provisioner.busy()) return busy_response();   // before any file is opened or read
        // P2 X1: checked and read through one fd (no check-then-open race); a symlink is refused.
        const int fd = ::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        // ELOOP: the file itself is a link (O_NOFOLLOW), or a folder link in the path loops.
        if (fd < 0 && errno == ELOOP)
            return wsm::http::json_response(400, json{{"ok", false}, {"error", p.string() + " is a link, or its path loops through links; give the file itself."}});
        struct stat st {};
        if (fd < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            if (fd >= 0) ::close(fd);
            return wsm::http::json_response(400, json{{"ok", false}, {"error", "That file couldn't be found."}});
        }
        std::string bytes;
        bool too_big = static_cast<uint64_t>(st.st_size) > kKeychainFileMax, read_failed = false;
        while (!too_big) {
            char buf[65536];
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) { read_failed = true; break; }
            if (n == 0) break;
            bytes.append(buf, static_cast<size_t>(n));
            too_big = bytes.size() > kKeychainFileMax;   // it grew after fstat
        }
        ::close(fd);
        if (too_big) return wsm::http::json_response(400, json{{"ok", false}, {"error", "The file is larger than 1 MiB."}});
        if (read_failed) return wsm::http::json_response(400, json{{"ok", false}, {"error", "That file couldn't be read."}});
        const auto pw = j.find("password");
        const std::string password = pw != j.end() && pw->is_string() ? pw->get<std::string>() : std::string();
        const uint64_t id = ctx.jobs.start("keychain", keychain_job([kind, bytes, password](const std::string& script, const std::string& kc) {
            return keychain_stdin(script, *kind, bytes, password, kc);
        }), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});
    r.add({"POST", "/api/keychain/unlock", [&ctx, keychain_job](const HttpRequest& req, const json& j) {
        if (ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start("keychain", keychain_job([](const std::string& script, const std::string& kc) {
            return keychain_unlock_stdin(script, kc);
        }), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});
}

} // namespace wsm::runtime
