// The interop (P2) route group (wsmd_routes_interop.cpp) on the real ApiRouter, with the core
// routes beside it, on objects constructed on a temp root and never started. Moved from
// wsmac_wsmd_routes_tests.cpp by P1 A5a; built since P2 D1 (F-10: D1 owns the fixture and the exec
// and git-credential checks; X1/X2 own the keychain and devtools checks). Nothing is launched: a fake
// ctx.interop_launch records the plan, and a fake ctx.git_credential stands in for git.
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/devtools.hpp"
#include "wsm/guest_setup.hpp"
#include "wsm/interop.hpp"
#include "wsm/interop_token.hpp"
#include "wsm/keychain.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/wsmd_routes.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace wsm::runtime {
struct ProvisionerTestAccess {   // a running setup, without one
    static void set_busy(Provisioner& p, bool busy) { p.running_ = busy; }
};
} // namespace wsm::runtime

using Headers = std::map<std::string, std::string>;
using wsm::http::HttpRequest;
using namespace std::chrono_literals;

static HttpRequest req(std::string method, std::string target, Headers headers, std::string body = {}) {
    HttpRequest r;
    r.method = std::move(method);
    const auto q = target.find('?');
    r.path = target.substr(0, q);
    if (q != std::string::npos) r.query = target.substr(q + 1);
    r.headers = std::move(headers);
    r.body = std::move(body);
    return r;
}

static Headers with(Headers a, const Headers& b) {
    for (const auto& [k, v] : b) a[k] = v;
    return a;
}

static std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

static std::string b64(const std::string& s) { return wsm::runtime::base64_encode(s); }

static int run(const std::filesystem::path& base) {
    namespace fs = std::filesystem;
    const fs::path root_path = base / "root";
    const std::string root = root_path.string();
    const fs::path home = base / "home";
    fs::create_directories(home);
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);
    setenv(wsm::product::kRootEnvVar, root.c_str(), 1);
    fs::create_directories(root_path / "logs");
    const fs::path conf = wsm::runtime::wsmac_config_path();
    fs::create_directories(conf.parent_path());
    const auto config = [&](const std::string& text) { std::ofstream(conf, std::ios::trunc) << text; };
    const fs::path share_root = fs::canonical(base) / "share";
    fs::create_directories(share_root / "proj");
    const std::string ui_dir = (base / "ui").string();

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::runtime::AppRegistry apps((root_path / "runtime/config/apps.json").string());
    std::mutex apps_mu;
    // A never-started guest link: guest_connected stays false.
    wsm::runtime::GuestLink link([] { return std::optional<wsm::runtime::GuestSsh>(); },
                                 [](const wsm::runtime::GuestSsh&) { return 1; });
    wsm::runtime::AppInstaller installer(root, runtime, link, [] { return std::optional<wsm::runtime::GuestSsh>(); }, apps, apps_mu);
    wsm::runtime::WebDavServer share(wsm::core::webdav_port(), std::string(32, 'a'));
    share.set_policy([&] { return std::vector<wsm::runtime::Share>{{"Quince-share", share_root, wsm::runtime::DriveAccess::ReadWrite}}; });
    const std::string share_off_file = root + "/runtime/config/share-off";
    std::atomic<int64_t> cli_keepalive_ms{0};
    wsm::runtime::JobRunner jobs;
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, share, link, share_off_file, cli_keepalive_ms, jobs,
                                  apps, apps_mu, installer};
    // The guest token as quinced reads it: a 0600 file under the root (P1's load_or_create_interop_token).
    ctx.interop_token = wsm::runtime::load_or_create_interop_token(root);
    struct stat token_st{};
    CHECK(ctx.interop_token.size() == 32 && ::stat((root_path / "runtime/config/interop-token").c_str(), &token_st) == 0 &&
          (token_st.st_mode & 0777) == 0600);
    const std::string interop_token = ctx.interop_token;
    std::vector<std::vector<std::string>> launched;
    ctx.interop_launch = [&](const wsm::runtime::InteropPlan& p) {
        std::vector<std::string> cmd = {p.rule->exe};
        cmd.insert(cmd.end(), p.args.begin(), p.args.end());
        launched.push_back(cmd);
        return std::string();
    };

    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::core::api_port());
    wsm::runtime::register_wsmd_routes(router, ctx);
    wsm::runtime::register_interop_routes(router, ctx);
    // Stand-in for peer_is_guest (H5, M-06): a request to 10.0.2.2 counts as the guest's here.
    router.set_guest_detector([](const wsm::http::HttpRequest& q) { return q.header("host").rfind("10.0.2.2:", 0) == 0; });
    const Headers H = {{"host", host}, {"authorization", "Bearer " + token}};
    const Headers json_ct = {{"content-type", "application/json"}};

    {   // P2 D1: guest interop. Only the interop token, also from 10.0.2.2.
        const std::string ghost = "10.0.2.2:" + std::to_string(wsm::product::kApiPort);
        const Headers G = {{"host", ghost}, {"authorization", "Bearer " + interop_token}, {"content-type", "application/json"}};
        const Headers L = with(G, {{"host", host}});   // the same token from the host's loopback
        const auto exec_body = [](const std::string& cwd, const std::vector<std::string>& argv) {
            nlohmann::json a = nlohmann::json::array();
            for (const auto& s : argv) a.push_back(b64(s));
            return nlohmann::json{{"cwd", b64(cwd)}, {"argv", a}}.dump();
        };
        const std::string show = exec_body("/Volumes/Quince-share", {"xdg-open", "."});
        const std::string cmd = exec_body("/tmp", {"sh", "-c", "calc"});
        const auto exec = [&](const Headers& h, const std::string& body) { return router.dispatch(req("POST", "/api/interop/exec", h, body)); };
        CHECK(exec(with(G, {{"authorization", ""}}), show).status == 401);                   // no token
        CHECK(exec(Headers{{"host", ghost}, {"content-type", "application/json"}}, show).status == 401);
        CHECK(exec(with(G, {{"authorization", "Bearer " + token}}), show).status == 401);   // the API token
        CHECK(launched.empty());
        auto rejected = exec(G, cmd);
        CHECK(rejected.status == 400 && nlohmann::json::parse(rejected.body)["error"].get<std::string>().find("not an allowed") != std::string::npos);
        CHECK(exec(G, R"({"cwd":"!","argv":[]})").status == 400);
        CHECK(exec(G, exec_body("/Volumes/Quince-share", {"xdg-open", "/etc"})).status == 400);
        CHECK(launched.empty());
        auto shown = exec(G, show);   // Host 10.0.2.2 is accepted on this route
        CHECK(shown.status == 200 && nlohmann::json::parse(shown.body)["ok"] == true);
        CHECK(launched.size() == 1 && launched[0] == (std::vector<std::string>{"/usr/bin/xdg-open", share_root.string()}));
        CHECK(exec(L, exec_body("/Volumes/Quince-share/proj", {"xdg-open", "."})).status == 200);   // 2 launches
        CHECK(launched.back()[1] == (share_root / "proj").string());
        // A token one character off, and P1's peer and Origin rules.
        std::string off = interop_token;
        off.back() = off.back() == '0' ? '1' : '0';
        CHECK(exec(with(G, {{"authorization", "Bearer " + off}}), show).status == 401);
        CHECK(exec(with(G, {{"origin", "http://" + ghost}}), show).status == 403);
        CHECK(exec(with(G, {{"host", "evil.example:17521"}}), show).status == 403);
        // The interop token is no API token; and the guest reaches no other route.
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(H, {{"authorization", "Bearer " + interop_token}}))).status == 401);
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(H, {{"host", ghost}}))).status == 403);
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(G, {{"content-type", ""}}))).status == 403);
        // At most 5 launches per 10 s: three more, then 429. A refused plan does not count.
        for (int i = 0; i < 3; ++i) CHECK(exec(G, show).status == 200);
        CHECK(exec(G, cmd).status == 400);
        auto limited = exec(G, show);
        CHECK(limited.status == 429 && nlohmann::json::parse(limited.body) == nlohmann::json({{"ok", false}, {"error", "too many launches"}}));
        CHECK(launched.size() == 5);
        config("[interop]\nenabled = false\n");
        CHECK(exec(G, show).status == 403);
        config("");
        // A launch that fails is the reply's error.
        ctx.interop_launch = [](const wsm::runtime::InteropPlan&) { return std::string("no graphical session"); };
    }
    {   // Without an interop token the guest routes are left out: never API-token routes.
        wsm::http::ApiRouter bare(token, wsm::core::api_port());
        const std::string saved = ctx.interop_token;
        ctx.interop_token.clear();
        wsm::runtime::register_interop_routes(bare, ctx);
        ctx.interop_token = saved;
        CHECK(bare.dispatch(req("POST", "/api/interop/exec", with(H, json_ct), "{}")).status == 404);
        CHECK(bare.dispatch(req("POST", "/api/interop/git-credential", with(H, json_ct), "{}")).status == 404);
    }
    {   // The launch error reaches the guest (a new router: a fresh rate limit).
        wsm::http::ApiRouter fresh(token, wsm::core::api_port());
        wsm::runtime::register_interop_routes(fresh, ctx);
        const std::string body = nlohmann::json{{"cwd", b64("/Volumes/Quince-share")}, {"argv", {b64("xdg-open"), b64(".")}}}.dump();
        auto failed = fresh.dispatch(req("POST", "/api/interop/exec", {{"host", host}, {"authorization", "Bearer " + interop_token},
                                                                      {"content-type", "application/json"}}, body));
        CHECK(failed.status == 500 && nlohmann::json::parse(failed.body)["error"] == "no graphical session");
    }
    const std::string ghost = "10.0.2.2:" + std::to_string(wsm::product::kApiPort);
    const Headers G = {{"host", ghost}, {"authorization", "Bearer " + interop_token}, {"content-type", "application/json"}};
    {
        // P4 E3: Git credential sharing. A fake runner stands in for the host git; no real git,
        // no real credential. -2 = no trusted git.
        int git_rc = -2;
        std::string git_verb, git_input;
        std::atomic<bool> git_hold{false}, git_entered{false};
        ctx.git_credential = [&](const char* verb, const std::string& input, std::string& output) {
            // L1: the first call while git_hold stands in for git waiting on a credential helper window.
            if (git_hold && !git_entered.exchange(true))
                while (git_hold) std::this_thread::sleep_for(5ms);
            git_verb = verb;
            git_input = input;
            output = "protocol=https\nhost=github.com\nusername=fake\npassword=fake-pass\n";
            return git_rc;
        };
        const std::string get = R"({"op":"get","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCg=="})";   // protocol=https host=github.com
        config("");   // the default: off
        auto off = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(off.status == 403 && nlohmann::json::parse(off.body)["error"] ==
              "Git credential sharing is off. Set [interop] gitCredentials=true in quince.conf.");
        config("[interop]\nenabled = false\ngitCredentials = true\n");
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 403);
        // Security review M1: on, but no host listed: nothing is shared, and git never runs.
        config("[interop]\ngitCredentials = true\n");
        auto unlisted = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(unlisted.status == 403 && nlohmann::json::parse(unlisted.body)["error"] ==
              "github.com is not in [interop] gitCredentialHosts in quince.conf.");
        config("[interop]\ngitCredentials = true\ngitCredentialHosts = gitlab.com\n");
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 403);
        const std::string store = R"({"op":"store","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCnVzZXJuYW1lPXUKcGFzc3dvcmQ9cAo="})";
        const std::string erase = R"({"op":"erase","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCnVzZXJuYW1lPXUKcGFzc3dvcmQ9cAo="})";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, store)).status == 403);   // github.com, u, p
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, erase)).status == 403);
        CHECK(git_verb.empty());
        config("[interop]\ngitCredentials = true\ngitCredentialHosts = gitlab.com, GitHub.com\n");
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", with(G, {{"authorization", "Bearer " + token}}), get)).status == 401);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", with(G, {{"origin", "http://" + ghost}}), get)).status == 403);
        CHECK(git_verb.empty());   // nothing ran yet
        auto missing = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(missing.status == 404 && nlohmann::json::parse(missing.body)["error"] == "git is not installed on this computer.");
        git_rc = 0;
        auto got = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(got.status == 200 && git_verb == "fill" && git_input == "protocol=https\nhost=github.com\n");
        const auto reply = nlohmann::json::parse(got.body);
        CHECK(reply["ok"] == true && wsm::runtime::decode_interop_base64(reply["output"]) ==
              std::optional<std::string>("username=fake\npassword=fake-pass\n"));   // M1: the credential fields only
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, store)).status == 200 && git_verb == "approve");
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, erase)).status == 200 && git_verb == "reject");
        {   // Security review L1: one git call at a time; another request meanwhile gets 429 at once.
            git_hold = true;
            int first = 0;
            std::thread waiting([&] { first = router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status; });
            while (!git_entered) std::this_thread::sleep_for(5ms);
            auto busy = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
            git_hold = false;
            waiting.join();
            CHECK(busy.status == 429 && first == 200);
            CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 200);   // free again
        }
        git_verb.clear();
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, R"({"op":"fill","input":""})")).status == 400);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, R"({"op":"get","input":"!"})")).status == 400);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G,   // protocol=http host=github.com
              R"({"op":"get","input":"cHJvdG9jb2w9aHR0cApob3N0PWdpdGh1Yi5jb20K"})")).status == 400);
        CHECK(git_verb.empty());   // refused input never reaches git
        git_rc = 128;   // git found no credential
        auto none = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(none.status == 502 && none.body.find("fake-pass") == std::string::npos);
        // The log line has the op, the host and the exit code; never the credential.
        std::ifstream log_in(root_path / "logs" / "runtime.log", std::ios::binary);
        const std::string log((std::istreambuf_iterator<char>(log_in)), std::istreambuf_iterator<char>());
        CHECK(log.find("git credential get github.com -> 0") != std::string::npos);
        CHECK(log.find("git credential get github.com refused: not in gitCredentialHosts") != std::string::npos);
        CHECK(log.find("fake") == std::string::npos);
        config("");
    }
    // The beta.1 checks wrote a stand-in script under the root; the handlers now read the staged
    // asset_dir()/guest/agent copy (R1), so the checks compare against that, CR removed.
    const auto ends_with_agent = [](const std::string& seen, const char* name) {
        std::string script;
        for (char c : slurp(wsm::core::asset_dir() / "guest" / "agent" / name)) if (c != '\r') script += c;
        return !script.empty() && seen.size() >= script.size() && seen.compare(seen.size() - script.size(), script.size(), script) == 0;
    };
    {   // P4 D2: the developer tools route needs the licence consent; the job feeds the script.
        const auto wait_job = [&](const wsm::http::HttpResponse& started) {
            nlohmann::json t;
            const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
            for (int i = 0; i < 100; ++i) {
                t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (t.at("state") != "running") break;
                std::this_thread::sleep_for(50ms);
            }
            return t;
        };
        const auto install = [&](const char* body) { return router.dispatch(req("POST", "/api/devtools/install", with(H, json_ct), body)); };
        const auto no = install("{}");
        CHECK(no.status == 400 && no.body.find("Run again with --accept-license.") != std::string::npos);
        CHECK(install(R"({"accept_license":false})").status == 400);
        CHECK(install(R"({"accept_license":"yes"})").status == 400);
        auto off = wait_job(install(R"({"accept_license":true})"));   // the guest is not connected here
        CHECK(off.at("kind") == "devtools" && off.at("result").at("error") == "Start macOS first.");
        std::string seen;
        uint32_t timeout_ms = 0;
        ctx.guest_script = [&](const std::string& in, uint32_t ms, const std::function<void(const std::string&)>& on_line) {
            timeout_ms = ms;
            seen = in;
            on_line("STAGE Installing MacPorts.");
            on_line("DEVTOOLS clt=26.1.0 port=2.12.7");
            return 0;
        };
        auto done = wait_job(install(R"({"accept_license":true})"));
        CHECK(done.at("result") == nlohmann::json({{"ok", true}, {"clt", "26.1.0"}, {"port", "2.12.7"}}));
        CHECK(seen.rfind("WSMAC_ACCEPT_LICENSE='yes'\n", 0) == 0 && seen.find("WSMAC_PORT_TEAM_ID='QTA3A3B7F3'\n") != std::string::npos);
        CHECK(seen.find("WSMAC_PORT_PKG_URL_26='https://github.com/macports/macports-base/releases/download/v2.12.7/MacPorts-2.12.7-26-Tahoe.pkg'\n") !=
              std::string::npos);
        CHECK(ends_with_agent(seen, "wsmac-devtools.sh"));
        std::ifstream marker(runtime.current().config_dir() / "devtools");
        std::string line;
        CHECK(std::getline(marker, line) && line == "DEVTOOLS clt=26.1.0 port=2.12.7");
        struct stat mst{};
        CHECK(::stat((runtime.current().config_dir() / "devtools").c_str(), &mst) == 0 && (mst.st_mode & 0777) == 0600);
        // L-405: the CLT install alone took 69 min on a SATA HDD; the job allows 3 hours.
        CHECK(timeout_ms == wsm::runtime::kDevtoolsTimeoutMs && wsm::runtime::kDevtoolsTimeoutMs == 3u * 60 * 60 * 1000);
        {   // The marker cannot be written (a folder in its place): the install is not reported as recorded.
            const auto marker_path = runtime.current().config_dir() / "devtools";
            std::filesystem::remove(marker_path);
            std::filesystem::create_directories(marker_path / "x");
            auto unrecorded = wait_job(install(R"({"accept_license":true})"));
            CHECK(unrecorded.at("result").at("ok") == false &&
                  unrecorded.at("result").at("error") == "The developer tools are installed, but Quince could not record it.");
            std::filesystem::remove_all(marker_path);
        }
        ctx.guest_script = [&](const std::string&, uint32_t, const std::function<void(const std::string&)>& on_line) {
            on_line("ERROR MacPorts' installer has the wrong SHA-256 (00).");
            return 4;
        };
        auto bad = wait_job(install(R"({"accept_license":true})"));
        CHECK(bad.at("result").at("ok") == false && bad.at("result").at("error") == "MacPorts' installer has the wrong SHA-256 (00).");
        ctx.guest_script = [&](const std::string&, uint32_t, const std::function<void(const std::string&)>& on_line) {
            on_line("STAGE Installing Command Line Tools for Xcode-16.2.");
            return wsm::runtime::kGuestScriptTimedOut;
        };
        auto late = wait_job(install(R"({"accept_license":true})"));   // L-405: the limit cut ssh
        const std::string late_error = late.at("result").at("error");
        CHECK(late.at("result").at("ok") == false && late_error.find("3 hours") != std::string::npos &&
              late_error.find("softwareupdate may still be running") != std::string::npos &&
              late_error.find("quince --devtools --accept-license again later") != std::string::npos);
        ctx.guest_script = nullptr;
    }
    const auto wait_for = [&](const wsm::http::HttpResponse& started) {
        nlohmann::json t;
        const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
        for (int i = 0; i < 200; ++i) {
            t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            std::this_thread::sleep_for(50ms);
        }
        return t;
    };
    {   // P4 K1: file checks answer at once; the job sends both passwords on the guest's stdin only.
        const auto import = [&](const std::string& body) { return router.dispatch(req("POST", "/api/keychain/import", with(H, json_ct), body)); };
        CHECK(import("{}").status == 400);
        CHECK(import(R"({"file":"C:\\x\\cert.cer"})").status == 400);
        CHECK(import(nlohmann::json{{"file", (root_path / "a.cer").string()}}.dump()).status == 400);
        CHECK(import(R"({"file":"relative.p12"})").status == 400);
        const fs::path p12 = root_path / "test.p12";
        CHECK(import(nlohmann::json{{"file", p12.string()}}.dump()).status == 400);   // missing
        std::ofstream(p12, std::ios::binary) << std::string(1024 * 1024 + 1, 'x');
        CHECK(import(nlohmann::json{{"file", p12.string()}}.dump()).status == 400);   // over 1 MiB
        std::ofstream(p12, std::ios::binary | std::ios::trunc) << "P12";
        // P2 X1: a symlink to a .p12 is refused (O_NOFOLLOW), even to a valid file.
        const fs::path link_p12 = root_path / "link.p12";
        fs::create_symlink(p12, link_p12);
        const auto linked = import(nlohmann::json{{"file", link_p12.string()}}.dump());
        CHECK(linked.status == 400 && nlohmann::json::parse(linked.body).value("error", "").find("is a link") != std::string::npos);
        // S1 (X1 minor): a running setup answers busy before the file is opened or read.
        wsm::runtime::ProvisionerTestAccess::set_busy(provisioner, true);
        const auto busy_import = import(nlohmann::json{{"file", (root_path / "missing.p12").string()}}.dump());
        wsm::runtime::ProvisionerTestAccess::set_busy(provisioner, false);
        CHECK(busy_import.status == 409);
        // No runtime password on this test root: the job says so and runs nothing.
        bool ran = false;
        ctx.guest_script = [&](const std::string&, uint32_t, const std::function<void(const std::string&)>&) { ran = true; return 0; };
        auto nopw = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(nopw.at("kind") == "keychain" && nopw.at("result").at("ok") == false && !ran);
        const auto guest_dir = wsm::runtime::active_vm(root_path).guest_dir();
        fs::create_directories(guest_dir);
        std::ofstream(guest_dir / "password") << "kc-secret\n";   // P0-era plaintext form, protected on read
        std::string seen;
        ctx.guest_script = [&](const std::string& in, uint32_t, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("KEYCHAIN identity WSMac Test Signing");
            return 0;
        };
        auto ok = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(ok.at("result") == nlohmann::json({{"ok", true}, {"result", "identity WSMac Test Signing"}}));
        CHECK(seen.find("WSMAC_KC_PASSWORD='kc-secret'") != std::string::npos && seen.find("WSMAC_P12_PASSWORD='p12-secret'") != std::string::npos);
        CHECK(ends_with_agent(seen, "wsmac-keychain.sh") && seen.find("UDEy\n") != std::string::npos);   // "P12" in base64
        CHECK(seen.rfind("WSMAC_KC_MODE=identity\n", 0) == 0);
        // No guest: the job ends with the beta.1 message.
        ctx.guest_script = [&](const std::string&, uint32_t, const std::function<void(const std::string&)>&) { return -1; };
        auto noguest = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(noguest.at("result") == nlohmann::json({{"ok", false}, {"error", "Start macOS first."}}));
        ctx.guest_script = [&](const std::string& in, uint32_t, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("KEYCHAIN unlocked");
            return 0;
        };
        auto unlock = wait_for(router.dispatch(req("POST", "/api/keychain/unlock", with(H, json_ct), "{}")));
        CHECK(unlock.at("result").at("result") == "unlocked" && seen.rfind("WSMAC_KC_MODE=unlock\n", 0) == 0);
        ctx.guest_script = nullptr;
    }
    return 0;
}

int main() {
    const char* tmp = std::getenv("TMPDIR");
    const auto base = std::filesystem::path(tmp && *tmp ? tmp : std::filesystem::temp_directory_path().c_str()) /
                      ("wsmac-routes-interop-tests-" + std::to_string(getpid()));
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base);
    const int rc = run(base);
    std::filesystem::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_wsmd_routes_interop_tests passed\n";
    return rc;
}
