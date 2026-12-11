// quinced's interop route group (P2, I25): guest interop, Git credentials, the developer tools
// and the keychain. Moved verbatim from wsmd_routes.cpp by P1 A5a; not built until P2.
// P2 brings back in WsmdContext: interop_token (P2 D1), guest_script (beta.1: the devtools and
// keychain scripts; P2 wires it to run_guest_script) and git_credential (beta.1). The handlers
// still name Windows and the retired streamer; P2's interop, devtools, keychain and git_credential
// tasks port them. read_runtime_password (E2) and asset_dir() (K1) keep their names.
// It uses core helpers of wsmd_routes.cpp (busy_response, read_file_text), which P2 shares.
#include "wsm/wsmd_routes.hpp"
#include "wsm/devtools.hpp"
#include "wsm/git_credential.hpp"
#include "wsm/interop.hpp"
#include "wsm/keychain.hpp"
#include "wsm/runtime_password.hpp"

namespace wsm::runtime {

void register_interop_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    // The only route the guest may call (Host 10.0.2.2, guest token only): start an allowlisted
    // Windows app with plain flags and shared-drive paths. Never a shell, never a .cmd or .bat.
    // Without a guest token the route is left out: an empty token would make it an API-token route.
    if (!ctx.interop_token.empty()) {
    wsm::http::Route interop{"POST", "/api/interop/exec", [&ctx](const HttpRequest& req, const json& j) {
        const auto cfg = load_wsmac_config(wsmac_config_path());
        if (!cfg.interop_enabled) return wsm::http::json_response(403, {{"ok", false}, {"error", "Interop is turned off."}});
        const auto body = decode_interop_body(j);
        if (!body) return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid request body."}});
        std::vector<InteropRule> rules;
        for (auto& rule : default_interop_rules())
            if (std::find(cfg.interop_allow.begin(), cfg.interop_allow.end(), rule.name) != cfg.interop_allow.end())
                rules.push_back(std::move(rule));
        const auto plan = plan_interop(body->second, body->first, rules, ctx.share.enabled() ? ctx.share.shares() : std::vector<Share>{},
                                       [](const std::wstring& p) {
                                           const DWORD a = GetFileAttributesW(p.c_str());
                                           return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
                                       });
        if (const auto* err = std::get_if<std::string>(&plan))
            return wsm::http::json_response(400, {{"ok", false}, {"error", *err}});
        const auto& p = std::get<InteropPlan>(plan);
        // Never the guest's folder as the working folder (H4): the program's own folder.
        const std::wstring work_dir = std::filesystem::path(p.exe).parent_path().wstring();
        if (p.open_folder) {
            // No path string reaches explorer.exe's parser (H2): the shell opens the folder that is
            // held open, by the final path Windows resolved for that handle.
            auto folder = hold_folder(p.args.at(0));
            if (const auto* err = std::get_if<std::string>(&folder))
                return wsm::http::json_response(400, {{"ok", false}, {"error", *err}});
            const auto& f = std::get<HeldFolder>(folder);
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            sei.lpVerb = L"explore";
            sei.lpFile = f.path.c_str();
            sei.lpDirectory = work_dir.c_str();
            sei.nShow = SW_SHOWNORMAL;
            const BOOL shown = ShellExecuteExW(&sei);
            if (SUCCEEDED(com)) CoUninitialize();
            CloseHandle(f.handle);
            if (!shown) return wsm::http::json_response(500, {{"ok", false}, {"error", "Windows could not open the folder."}});
            return wsm::http::json_response(200, {{"ok", true}});
        }
        std::vector<std::wstring> argv = {p.exe};
        argv.insert(argv.end(), p.args.begin(), p.args.end());
        std::wstring line = windows_command_line(argv);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        // Held from the signature check until the process exists, so the file cannot be swapped (H1).
        HANDLE held = nullptr;
        if (p.microsoft_signed && !(held = lock_microsoft_signed(p.exe)))
            return wsm::http::json_response(500, {{"ok", false}, {"error", "The program is not signed by Microsoft."}});
        // shortcut: GUI tools only; add stdio proxying when a console Windows tool is allowlisted.
        // Not in the wsmacd job, so the app survives Quit.
        const BOOL started = CreateProcessW(p.exe.c_str(), line.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                                            nullptr, work_dir.c_str(), &si, &pi);
        if (held) CloseHandle(held);
        if (!started)
            return wsm::http::json_response(500, {{"ok", false}, {"error", "Windows could not start the program."}});
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return wsm::http::json_response(200, {{"ok", true}, {"pid", pi.dwProcessId}});
    }, kDefault, false, false};
    interop.guest_reachable = true;   // H5: reachable from guest connections (peer_is_guest)
    interop.guest_token = ctx.interop_token;
    r.add(std::move(interop));

    // P4 E3: the guest's git-credential-wsmac asks the host's Git (and so Git Credential Manager)
    // for an https credential. Off unless [interop] gitCredentials=true; read per request, so
    // turning it off stops the next request. The credential is only in git's stdin and stdout and
    // in this exchange; the log gets op, host and exit code.
    // Security review L1: one git call at a time, so a guest cannot hold every connection or open
    // many Git Credential Manager windows; another request meanwhile gets 429 at once.
    auto git_cred_busy = std::make_shared<std::mutex>();
    wsm::http::Route git_cred{"POST", "/api/interop/git-credential", [&ctx, git_cred_busy](const HttpRequest& req, const json& j) {
        const auto cfg = load_wsmac_config(wsmac_config_path());
        if (!cfg.interop_enabled || !cfg.interop_git_credentials)
            return wsm::http::json_response(403, {{"ok", false},
                {"error", "Git credential sharing is off. Set [interop] gitCredentials=true in .wsmacconfig."}});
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
            wsm::runtime::append_log(ctx.root + "\\logs\\runtime.log",
                                     "git credential " + op + " " + cred_host + " refused: not in gitCredentialHosts\n");
            return wsm::http::json_response(403, {{"ok", false},
                {"error", cred_host + " is not in [interop] gitCredentialHosts in .wsmacconfig."}});
        }
        std::unique_lock<std::mutex> one_at_a_time(*git_cred_busy, std::try_to_lock);
        if (!one_at_a_time.owns_lock())
            return wsm::http::json_response(429, {{"ok", false}, {"error", "Another Git credential request is running. Try again."}});
        std::string output;
        const int rc = ctx.git_credential
            ? ctx.git_credential(wsm::runtime::git_credential_verb(op), clean, output)
            : [&] {
                  const auto git = wsm::runtime::git_for_windows_exe();
                  // 120 s: Git Credential Manager may wait for the user in its own window.
                  return git.empty() ? -2 : wsm::runtime::run_git_credential(git, wsm::runtime::git_credential_verb(op), clean, output, 120000,
                                                                                   std::filesystem::path(ctx.root) / "cache" / "tmp");
              }();
        wsm::runtime::append_log(ctx.root + "\\logs\\runtime.log", "git credential " + op + " " + cred_host + " -> " +
                                 std::to_string(rc) + "\n");
        if (rc == -2) return wsm::http::json_response(404, {{"ok", false}, {"error", "Git for Windows is not installed."}});
        if (rc != 0)
            return wsm::http::json_response(502, {{"ok", false}, {"error", "Git for Windows gave no credential (exit " + std::to_string(rc) + ")."}});
        return wsm::http::json_response(200, {{"ok", true}, {"output", wsm::runtime::base64_encode(wsm::runtime::git_credential_output(output))}});
    }, std::chrono::milliseconds(130000), false, false};
    git_cred.guest_reachable = true;
    git_cred.guest_token = ctx.interop_token;
    r.add(std::move(git_cred));
    }

    // P4 M4.1: the Command Line Tools and Homebrew. Installing them accepts Apple's licence, so the
    // request must say so; only wsmac --devtools --accept-license sends it.
    r.add({"POST", "/api/devtools/install", [&ctx](const HttpRequest& req, const json& j) {
        if (!j.is_object() || !j.contains("accept_license") || !j["accept_license"].is_boolean() || !j["accept_license"].get<bool>())
            return wsm::http::json_response(400, json{{"ok", false}, {"error",
                "Installing the developer tools accepts Apple's Command Line Tools licence. Run again with --accept-license."}});
        if (ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start_controlled("devtools", [&ctx](wsm::runtime::JobControl& c) -> json {
            const auto raw = read_file_text(ctx.root + "\\src\\wsm-guest\\agent\\wsmac-devtools.sh");
            std::string script;   // without CR: a CRLF checkout must not reach sh
            std::copy_if(raw.begin(), raw.end(), std::back_inserter(script), [](char ch) { return ch != '\r'; });
            if (script.empty()) return {{"ok", false}, {"error", "wsmac-devtools.sh is missing from this WSMac install."}};
            const auto cfg = load_wsmac_config(wsmac_config_path());
            std::string in;
            try {
                in = devtools_stdin(script, kBrewPin, proxy_env(effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, read_host_proxy)), true);
            } catch (const std::invalid_argument& e) {
                return {{"ok", false}, {"error", std::string("The proxy setting can't be sent to macOS: ") + e.what()}};
            }
            std::vector<std::string> lines;
            const auto on_line = [&](const std::string& l) {
                keep_devtools_line(lines, l);
                if (l.rfind("STAGE ", 0) == 0) c.progress(0, l.substr(6));
            };
            constexpr DWORD kHour = 60 * 60 * 1000;   // the CLT download is about 1 GB, Homebrew about 150 MB
            int rc = -1;
            if (ctx.guest_script) rc = ctx.guest_script(in, kHour, on_line);
            else if (ctx.streamer.watching()) rc = run_guest_script(guest_ssh_for_root(ctx.root), in, kHour, on_line);
            if (rc == -1) return {{"ok", false}, {"error", "Start macOS first."}};
            const auto r = devtools_result(rc, lines);
            if (!r.ok) return {{"ok", false}, {"error", r.error}};
            std::error_code ec;
            const auto dir = ctx.runtime.current().config_dir();
            std::filesystem::create_directories(dir, ec);
            std::ofstream(dir / "devtools", std::ios::binary | std::ios::trunc) << r.line << "\n";
            return {{"ok", true}, {"clt", r.clt}, {"brew", r.brew}};
        }, true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

    // P4 K1: an identity or profile into the guest's login keychain, and a keychain unlock for
    // codesign over ssh. Passwords travel on ssh's stdin only (D-9); the keychain password is the
    // runtime password, which never leaves the host otherwise.
    const auto keychain_job = [&ctx](std::function<std::string(const std::string& script, const std::string& kc_password)> make_stdin) {
        return [&ctx, make_stdin]() -> json {
            const auto raw = read_file_text(ctx.root + "\\src\\wsm-guest\\agent\\wsmac-keychain.sh");
            std::string script;   // without CR: a CRLF checkout must not reach sh
            std::copy_if(raw.begin(), raw.end(), std::back_inserter(script), [](char ch) { return ch != '\r'; });
            if (script.empty()) return {{"ok", false}, {"error", "wsmac-keychain.sh is missing from this WSMac install."}};
            std::string kc, why;
            if (!read_runtime_password(ctx.root, kc, why)) return {{"ok", false}, {"error", "The macOS account password is not available: " + why}};
            std::string in;
            try { in = make_stdin(script, kc); } catch (const std::invalid_argument& e) { return {{"ok", false}, {"error", e.what()}}; }
            std::string result, error;
            const auto on_line = [&](const std::string& l) {
                if (l.rfind("KEYCHAIN ", 0) == 0) result = l.substr(9);
                if (l.rfind("ERROR ", 0) == 0) error = l.substr(6);
            };
            int rc = -1;
            if (ctx.guest_script) rc = ctx.guest_script(in, 120000, on_line);
            else if (ctx.streamer.watching()) rc = run_guest_script(guest_ssh_for_root(ctx.root), in, 120000, on_line);
            if (rc == -1) return {{"ok", false}, {"error", "Start macOS first."}};
            if (rc != 0 || result.empty()) return {{"ok", false}, {"error", error.empty() ? "The keychain step failed (exit " + std::to_string(rc) + ")." : error}};
            return {{"ok", true}, {"result", result}};
        };
    };
    r.add({"POST", "/api/keychain/import", [&ctx, keychain_job](const HttpRequest& req, const json& j) {
        const auto f = j.find("file");
        const auto p = f != j.end() && f->is_string() ? std::filesystem::u8path(f->get<std::string>()) : std::filesystem::path();
        const auto kind = keychain_item_kind(p);
        if (!kind || !p.is_absolute())
            return wsm::http::json_response(400, json{{"ok", false}, {"error", "Give the full path of a .p12, .pfx, .mobileprovision or .provisionprofile file."}});
        std::error_code ec;
        const auto size = std::filesystem::file_size(p, ec);
        if (ec || !std::filesystem::is_regular_file(p, ec))
            return wsm::http::json_response(400, json{{"ok", false}, {"error", "That file couldn't be found."}});
        if (size > kKeychainFileMax) return wsm::http::json_response(400, json{{"ok", false}, {"error", "The file is larger than 1 MiB."}});
        const auto pw = j.find("password");
        const std::string password = pw != j.end() && pw->is_string() ? pw->get<std::string>() : std::string();
        if (ctx.provisioner.busy()) return busy_response();
        std::string bytes;
        {
            std::ifstream in(p, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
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
