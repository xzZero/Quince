// wsmacd's route table on the ApiRouter (TD-01, TD-02, TD-19, TD-40, TD-47): auth, Host and
// Origin checks, JSON-only bodies and the UI file sandbox, on real objects that are constructed
// on a temp root and never started.
#include "wsm/api_router.hpp"
#include "wsm/devtools.hpp"
#include "wsm/guest_setup.hpp"
#include "wsm/interop.hpp"
#include "wsm/product.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/storage_move.hpp"
#include "wsm/usb_passthrough.hpp"
#include "wsm/vm_paths.hpp"
#include "wsm/wsmd_routes.hpp"

#include <winsock2.h>
#include <afunix.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <iterator>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using Headers = std::map<std::string, std::string>;
using wsm::http::HttpRequest;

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

static int run(const std::filesystem::path& root_path, const std::filesystem::path& fake_reims) {
    namespace fs = std::filesystem;
    const std::string root = root_path.string();
    fs::create_directories(root_path / "src" / "wsm-manager");
    std::ofstream(root_path / "src" / "wsm-manager" / "index.html") << "ok";
    std::ofstream(root_path / "secret.txt") << "outside";
    {   // L-220: the VP-exit check reads the log reims-ctl writes, <vm>\logs\qemu.log.
        const fs::path vm = root_path / "vm";
        fs::create_directories(vm / "logs");
        std::ofstream(vm / "logs" / "qemu.log") << "x: WHPX: Unexpected VP exit code 4\n";
        std::ifstream log(wsm::runtime::qemu_log_path(vm.string()));
        const std::string text((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
        CHECK(text.find("VP exit code 4") != std::string::npos);
    }
    const std::string ui_dir = root + "\\src\\wsm-manager";

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::compositor::RootlessCompositor compositor;
    wsm::services::ClipboardBridge clipboard;
    wsm::runtime::AppRegistry apps(root + "\\runtime\\config\\apps.json");
    std::mutex apps_mu;
    wsm::runtime::WindowStreamer streamer(compositor, root);
    wsm::runtime::AppInstaller installer(root, runtime, streamer, apps, apps_mu);
    wsm::runtime::Updater updater(root);
    wsm::runtime::WebDavServer share(wsm::product::kWebDavPort, std::string(32, 'a'));
    const std::string share_off_file = root + "\\runtime\\config\\share-off";
    const std::string auto_start_file = root + "\\runtime\\config\\auto-start";
    std::atomic<uint64_t> foreground_requests{0};
    std::atomic<int64_t> cli_keepalive_ms{0};
    const std::string interop_token(32, 'c');
    wsm::runtime::JobRunner jobs;
    int ui_scale_applied = 0;
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, compositor, clipboard, apps, apps_mu,
                                  streamer, installer, updater, share, share_off_file, auto_start_file,
                                  foreground_requests, cli_keepalive_ms, interop_token, jobs,
                                  [](bool) { return true; },
                                  [] { return std::string("auto"); },
                                  [&] { ++ui_scale_applied; },
                                  [] { return std::vector<uint16_t>{3000, 5173}; }};

    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::product::kApiPort);
    wsm::runtime::register_wsmd_routes(router, ctx);
    // Stand-in for P1's peer_is_guest (H5): a request to 10.0.2.2 counts as the guest's here.
    router.set_guest_detector([](const wsm::http::HttpRequest& q) { return q.header("host").rfind("10.0.2.2:", 0) == 0; });
    const Headers H = {{"host", host}, {"authorization", "Bearer " + token}};
    const Headers json_ct = {{"content-type", "application/json"}};
    const Headers text_ct = {{"content-type", "text/plain"}};
    {   // L-118: a new data root has no storage folder yet; free space comes from its nearest parent.
        CHECK(!fs::exists(wsm::runtime::runtime_storage_path(root_path)));
        const auto fresh = nlohmann::json::parse(router.dispatch(req("GET", "/api/setup/plan", H)).body);
        CHECK(fresh.at("free_bytes").get<uint64_t>() > 0);
    }

    auto home = router.dispatch(req("GET", "/", {{"host", host}}));
    CHECK(home.status == 200 && home.body == "ok");
    CHECK(router.dispatch(req("GET", "/api/health", {{"host", host}})).status == 401);                          // AC: no token
    CHECK(router.dispatch(req("GET", "/api/health", {{"host", host}, {"origin", "https://evil.example"}, {"authorization", "Bearer " + token}})).status == 403);  // AC: other origin
    CHECK(router.dispatch(req("GET", "/api/health", {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}})).status == 403);  // guest
    {   // alpha integration: no settings, storage-move, disk or resource route is guest-reachable.
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        for (const char* p : {"/api/settings/clipboard", "/api/settings/wsmacconfig", "/api/settings/file-access",
                              "/api/settings/auto-start", "/api/settings/ui-scale", "/api/settings/theme",
                              "/api/settings/idle-shutdown", "/api/settings/resources", "/api/settings/gpu",
                              "/api/settings/storage", "/api/settings/disk"})
            CHECK(router.dispatch(req("GET", p, guest)).status == 403);
        for (const char* p : {"/api/settings/clipboard", "/api/settings/wsmacconfig", "/api/settings/wsmacconfig/open",
                              "/api/settings/file-access/open", "/api/settings/auto-start", "/api/settings/ui-scale",
                              "/api/settings/theme", "/api/settings/idle-shutdown", "/api/settings/resources",
                              "/api/settings/gpu", "/api/settings/storage/move", "/api/settings/storage/move/resume",
                              "/api/settings/storage/move/rollback", "/api/settings/storage/cleanup", "/api/settings/disk"})
            CHECK(router.dispatch(req("POST", p, guest, "{}")).status == 403);
    }
    auto h = router.dispatch(req("GET", "/api/health", H));
    CHECK(h.status == 200 && nlohmann::json::parse(h.body)["status"] == "ok");
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, text_ct), "150")).status == 415);            // old text body
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":"huge"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":130})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/ui-scale", with(H, json_ct), R"({"setting":150})")).status == 200);
    CHECK(ui_scale_applied == 1);
    {   // UI-1 theme: defaults, round trip, and a bad value leaves the file alone.
        const auto theme = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/theme", H)).body); };
        auto t = theme();
        CHECK(t.at("theme") == "system" && t.at("accent") == "system");                                   // theme_default
        const std::string sys = t.at("accent_system").get<std::string>();
        CHECK(sys.size() == 7 && sys[0] == '#' && sys.find_first_not_of("0123456789abcdef", 1) == std::string::npos);
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"dark","accent":"#3FB6FF"})")).status == 200);
        t = theme();
        CHECK(t.at("theme") == "dark" && t.at("accent") == "#3fb6ff");                                    // theme_round_trip
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"theme":"light"})")).status == 200);
        CHECK(theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");                       // a missing field is kept
        for (const char* bad : {R"({"theme":"blue"})", R"({"accent":"#12345"})", R"({"accent":"#gggggg"})", R"({"theme":1})"})
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), bad)).status == 400);  // theme_rejects_bad
        CHECK(theme().at("theme") == "light" && theme().at("accent") == "#3fb6ff");
        // UI-B style: fluent by default, orchard round trip, anything else refused.
        CHECK(theme().at("style") == "fluent");                                                           // style_default
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"style":"orchard"})")).status == 200);
        t = theme();
        CHECK(t.at("style") == "orchard" && t.at("theme") == "light" && t.at("accent") == "#3fb6ff");     // style_round_trip
        for (const char* bad : {R"({"style":"aqua"})", R"({"style":true})", R"({"style":""})"})
            CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), bad)).status == 400);  // style_rejects_bad
        CHECK(theme().at("style") == "orchard");
        CHECK(router.dispatch(req("POST", "/api/settings/theme", with(H, json_ct), R"({"accent":"system"})")).status == 200);
        CHECK(theme().at("style") == "orchard");                                                          // a missing style is kept
    }
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({"enabled":"yes"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/settings/auto-start", with(H, json_ct), R"({})")).status == 400);
    CHECK(router.dispatch(req("GET", "/api/apps/icon?id=%zz", H)).status == 400);                               // TD-02 regression
    CHECK(router.dispatch(req("GET", "/ui/..%2Findex.html", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/..%2F..%2F..%2Fsecret.txt", {{"host", host}})).status == 404);
    CHECK(router.dispatch(req("GET", "/ui/C:%5Cwindows%5Cwin.ini", {{"host", host}})).status == 404);           // TD-47
    CHECK(router.dispatch(req("GET", "/ui/%2Fwindows%2Fwin.ini", {{"host", host}})).status == 404);
    auto ui = router.dispatch(req("GET", "/ui/index.html", {{"host", host}}));
    CHECK(ui.status == 200 && ui.body == "ok");
    CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":"com.example.none"})")).status == 404);
    CHECK(router.dispatch(req("POST", "/api/apps/launch", with(H, json_ct), R"({"id":7})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/stream/key", with(H, json_ct), R"({"qcode":"A; rm"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/stream/dump", with(H, json_ct), R"({"window_id":-1})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/setup/repair", with(H, json_ct), R"({"ssh_port":70000})")).status == 400);
    auto term = router.dispatch(req("POST", "/api/vm/terminate", with(H, json_ct), "{}"));     // P2 A2: hard stop
    CHECK(term.status == 202);                                                                   // a vm-terminate job (P1 C3)
    {   // Let it end, so the vm/start job below is not joined to it.
        const auto id = nlohmann::json::parse(term.body).at("job").get<uint64_t>();
        nlohmann::json t;
        for (int i = 0; i < 100; ++i) {
            t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            Sleep(100);
        }
        CHECK(t.at("state") == "done" && t.at("result").contains("ok"));
    }
    CHECK(router.dispatch(req("POST", "/api/vm/terminate", {{"host", host}, {"content-type", "application/json"}}, "{}")).status == 401);
    {   // P2 D1: guest interop. Only the guest token, also from 10.0.2.2; nothing is started here.
        const std::string ghost = "10.0.2.2:" + std::to_string(wsm::product::kApiPort);
        const Headers G = {{"host", ghost}, {"authorization", "Bearer " + interop_token}, {"content-type", "application/json"}};
        const std::string cmd = R"({"cwd":"L3RtcA==","argv":["Y21kLmV4ZQ==","L2M=","Y2FsYw=="]})";   // cmd.exe /c calc
        const auto profile = root_path / "profile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());   // no .wsmacconfig: interop on
        auto rejected = router.dispatch(req("POST", "/api/interop/exec", G, cmd));
        CHECK(rejected.status == 400 && nlohmann::json::parse(rejected.body)["error"].get<std::string>().find("not an allowed") != std::string::npos);
        CHECK(router.dispatch(req("POST", "/api/interop/exec", G, R"({"cwd":"!","argv":[]})")).status == 400);
        CHECK(router.dispatch(req("POST", "/api/interop/exec", with(G, {{"authorization", "Bearer " + token}}), cmd)).status == 401);   // API token
        CHECK(router.dispatch(req("POST", "/api/interop/exec", with(G, {{"origin", "http://" + ghost}}), cmd)).status == 403);
        CHECK(router.dispatch(req("POST", "/api/interop/exec", with(G, {{"host", "evil.example:17521"}}), cmd)).status == 403);
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(H, {{"authorization", "Bearer " + interop_token}}))).status == 401);
        CHECK(router.dispatch(req("GET", "/api/vm/status", with(H, {{"host", ghost}}))).status == 403);
        std::ofstream(profile / ".wsmacconfig") << "[interop]\nenabled = false\n";
        CHECK(router.dispatch(req("POST", "/api/interop/exec", G, cmd)).status == 403);

        // P4 E3: Git credential sharing. A fake runner stands in for Git for Windows; no real git,
        // no real credential. -2 = Git for Windows is not installed.
        int git_rc = -2;
        std::string git_verb, git_input;
        std::atomic<bool> git_hold{false}, git_entered{false};
        ctx.git_credential = [&](const char* verb, const std::string& input, std::string& output) {
            // L1: the first call while git_hold stands in for git waiting on a Git Credential Manager window.
            if (git_hold && !git_entered.exchange(true))
                while (git_hold) Sleep(5);
            git_verb = verb;
            git_input = input;
            output = "protocol=https\nhost=github.com\nusername=fake\npassword=fake-pass\n";
            return git_rc;
        };
        const std::string get = R"({"op":"get","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCg=="})";   // protocol=https host=github.com
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "";   // the default: off
        auto off = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(off.status == 403 && nlohmann::json::parse(off.body)["error"] ==
              "Git credential sharing is off. Set [interop] gitCredentials=true in .wsmacconfig.");
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\nenabled = false\ngitCredentials = true\n";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 403);
        // Security review M1: on, but no host listed: nothing is shared, and git never runs.
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\ngitCredentials = true\n";
        auto unlisted = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(unlisted.status == 403 && nlohmann::json::parse(unlisted.body)["error"] ==
              "github.com is not in [interop] gitCredentialHosts in .wsmacconfig.");
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\ngitCredentials = true\ngitCredentialHosts = gitlab.com\n";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, get)).status == 403);
        const std::string store = R"({"op":"store","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCnVzZXJuYW1lPXUKcGFzc3dvcmQ9cAo="})";
        const std::string erase = R"({"op":"erase","input":"cHJvdG9jb2w9aHR0cHMKaG9zdD1naXRodWIuY29tCnVzZXJuYW1lPXUKcGFzc3dvcmQ9cAo="})";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, store)).status == 403);   // github.com, u, p
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", G, erase)).status == 403);
        CHECK(git_verb.empty());
        std::ofstream(profile / ".wsmacconfig", std::ios::trunc) << "[interop]\ngitCredentials = true\ngitCredentialHosts = gitlab.com, GitHub.com\n";
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", with(G, {{"authorization", "Bearer " + token}}), get)).status == 401);
        CHECK(router.dispatch(req("POST", "/api/interop/git-credential", with(G, {{"origin", "http://" + ghost}}), get)).status == 403);
        CHECK(git_verb.empty());   // nothing ran yet
        auto missing = router.dispatch(req("POST", "/api/interop/git-credential", G, get));
        CHECK(missing.status == 404 && nlohmann::json::parse(missing.body)["error"] == "Git for Windows is not installed.");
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
            while (!git_entered) Sleep(5);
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
        fs::remove(profile / ".wsmacconfig");
    }
    auto fw = router.dispatch(req("GET", "/api/forwards", H));                                   // P2 E2
    CHECK(fw.status == 200 && nlohmann::json::parse(fw.body)["ports"] == nlohmann::json({3000, 5173}));
    auto ka = router.dispatch(req("POST", "/api/vm/keepalive", with(H, json_ct), "{}"));      // P2 B3
    CHECK(ka.status == 200 && nlohmann::json::parse(ka.body)["ok"] == true && cli_keepalive_ms.load() > 0);
    auto vs = router.dispatch(req("GET", "/api/vm/status", H));
    CHECK(vs.status == 200 && nlohmann::json::parse(vs.body)["ssh_port"] == wsm::product::kSshDefaultPort);
    CHECK(nlohmann::json::parse(vs.body)["macos_name"] == "macOS Tahoe");   // L-313: no record runs Tahoe
    // L-117: quits macOS did not confirm are listed; force quit takes only a listed pid.
    auto pending_quits = router.dispatch(req("GET", "/api/apps/quit-unconfirmed", H));
    CHECK(pending_quits.status == 200 && pending_quits.body == "[]");
    CHECK(router.dispatch(req("POST", "/api/apps/force-quit", with(H, json_ct), R"({"pid":123})")).status == 409);
    CHECK(router.dispatch(req("POST", "/api/apps/force-quit", with(H, json_ct), R"({"pid":"123"})")).status == 400);
    CHECK(router.dispatch(req("POST", "/api/apps/force-quit", with(H, json_ct), R"({"pid":0})")).status == 400);
    // Share policy (owner, 2026-12-07): one shared folder by default, no whole drive, C: only by opt-in.
    auto shares = router.dispatch(req("GET", "/api/shares", H));
    CHECK(shares.status == 200);
    const auto share_list = nlohmann::json::parse(shares.body);
    CHECK(share_list.at("shares").size() == 1 && share_list.at("shares")[0].at("mode") == "rw" &&
          share_list.at("shares")[0].at("path") == share_list.at("default") && share_list.at("shares")[0].at("drive") == false);
    CHECK(share_list.at("drives").is_array());
    std::filesystem::create_directories(root_path / "shared here");
    const auto here = (root_path / "shared here").u8string();
    const nlohmann::json opt_in = {{"shares", {{{"path", std::string(here.begin(), here.end())}, {"mode", "rw"}},
                                               {{"path", "C:\\"}, {"mode", "ro"}}}}};
    auto saved = router.dispatch(req("POST", "/api/shares", with(H, json_ct), opt_in.dump()));
    CHECK(saved.status == 200);
    const auto saved_list = nlohmann::json::parse(saved.body).at("shares");
    CHECK(saved_list.size() == 2 && saved_list[1].at("path") == "C:\\" && saved_list[1].at("mode") == "ro" &&
          saved_list[1].at("drive") == true && saved_list[0].at("name") == "shared here");
    const auto bad_share = [&](const std::string& body) {
        return router.dispatch(req("POST", "/api/shares", with(H, json_ct), body)).status == 400;
    };
    CHECK(bad_share(R"({"shares":[{"path":"relative\\dir","mode":"rw"}]})"));
    CHECK(bad_share(R"({"shares":[{"path":"\\\\server\\share","mode":"ro"}]})"));                       // UNC
    CHECK(bad_share(R"({"shares":[{"path":"C:\\","mode":"maybe"}]})"));
    CHECK(bad_share(R"({"shares":[{"path":"C:\\no such folder 7f3a","mode":"ro"}]})"));                  // missing
    CHECK(bad_share(R"({"shares":"C:\\"})"));
    CHECK(router.dispatch(req("GET", "/api/shares", H)).body == saved.body);                            // unchanged
    // E6 (TD-35): the clipboard toggle, kept as runtime\config\clipboard-off.
    const auto clip_off = root_path / "runtime" / "config" / "clipboard-off";
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/clipboard", H)).body).at("enabled") == true);
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":false})")).status == 200);
    CHECK(std::filesystem::exists(clip_off));
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/clipboard", H)).body).at("enabled") == false);
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":true})")).status == 200);
    CHECK(!std::filesystem::exists(clip_off));
    CHECK(router.dispatch(req("POST", "/api/settings/clipboard", with(H, json_ct), R"({"enabled":"no"})")).status == 400);
    // R1 (TD-21): no update known, so nothing is shut down and no job starts.
    auto upd = router.dispatch(req("POST", "/api/update/install", with(H, json_ct), "{}"));
    CHECK(upd.status == 409 && nlohmann::json::parse(upd.body).at("error") == "WSMac is up to date.");
    auto cancel = router.dispatch(req("POST", "/api/setup/cancel", with(H, json_ct), "{}"));               // C2, idle
    CHECK(cancel.status == 409 && nlohmann::json::parse(cancel.body).at("error") == "Setup isn't running.");
    // C3: long routes answer 202 with a job; the result is polled while other calls go on.
    auto started = router.dispatch(req("POST", "/api/vm/start", with(H, json_ct), "{}"));
    CHECK(started.status == 202);
    const auto job = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
    CHECK(job > 0);
    const auto t_health = std::chrono::steady_clock::now();
    CHECK(router.dispatch(req("GET", "/api/health", H)).status == 200);
    CHECK(std::chrono::steady_clock::now() - t_health < std::chrono::seconds(1));
    nlohmann::json st;
    for (int i = 0; i < 100; ++i) {
        auto polled = router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(job), H));
        CHECK(polled.status == 200);
        st = nlohmann::json::parse(polled.body);
        if (st.at("state") != "running") break;
        Sleep(100);
    }
    CHECK(st.at("state") == "done" && st.at("result").at("ok") == false);   // runtime not installed
    CHECK(router.dispatch(req("GET", "/api/jobs?id=abc", H)).status == 400);
    CHECK(router.dispatch(req("GET", "/api/jobs?id=0", H)).status == 400);
    CHECK(router.dispatch(req("GET", "/api/jobs?id=99999", H)).status == 404);
    // L-106: a running vm-stop job (stand-in) keeps setup and other mutating jobs out.
    // It runs until the checks below are done, however long a loaded host stalls this test.
    std::promise<void> power_release;
    const auto power = jobs.start("vm-stop", [done = power_release.get_future().share()] {
        done.wait();
        return nlohmann::json{{"ok", true}};
    }, true);
    const auto busy = [](const wsm::http::HttpResponse& r) {
        return r.status == 409 && nlohmann::json::parse(r.body).at("error") == "Busy, try again.";
    };
    CHECK(busy(router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), R"({"license_accepted":false})"))));
    CHECK(busy(router.dispatch(req("POST", "/api/setup/repair", with(H, json_ct), "{}"))));
    CHECK(busy(router.dispatch(req("POST", "/api/settings/resources", with(H, json_ct), R"({"cpus":2,"memory_mib":4096})"))));
    // Each power operation has its own kind: a start never gets the running stop job id.
    CHECK(busy(router.dispatch(req("POST", "/api/vm/start", with(H, json_ct), "{}"))));
    CHECK(busy(router.dispatch(req("POST", "/api/vm/sleep", with(H, json_ct), "{}"))));
    auto joined = router.dispatch(req("POST", "/api/vm/stop", with(H, json_ct), "{}"));                    // same kind
    CHECK(joined.status == 202 && nlohmann::json::parse(joined.body).at("job") == power);
    // L-230: while a stop runs, macOS is going away even though QEMU still runs, so a wsmac
    // session cut by the shutdown reports "cannot reach" (255) instead of ssh's 127.
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("state") == "stopping");
    power_release.set_value();
    for (int i = 0; i < 600 && nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(power), H)).body).at("state") == "running"; ++i)
        Sleep(100);
    CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body).at("state") != "stopping");
    CHECK(router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), R"({"license_accepted":false})")).status == 400);
    auto wins = router.dispatch(req("GET", "/api/windows", H));
    CHECK(wins.status == 200 && nlohmann::json::parse(wins.body).is_array());                                  // valid JSON array
    for (const auto& [name, value] : wins.headers) CHECK(name.find("Access-Control") == std::string::npos);

    {   // P3 I3 second_instance_refused_while_running: one macOS at a time, whichever instance runs.
        const auto vms = root_path / "runtime" / "reims-ctl" / "vms";
        for (const char* n : {wsm::product::kVmName, "sonoma"}) {
            fs::create_directories(vms / n);
            std::ofstream(vms / n / "vm.toml") << "name = \"" << n << "\"\ncpus = 2\nmemory_mib = 4096\n[network]\nssh_port = 53299\n";
        }
        const auto pid_file = vms / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << GetCurrentProcessId();   // a live process stands in for its QEMU
        const auto sonoma = *wsm::runtime::vm_paths(root_path, "sonoma");
        CHECK(wsm::runtime::running_instance(root_path) == std::optional<std::string>(wsm::product::kVmName));
        std::string err;
        CHECK(!runtime.select(sonoma, err) && err == "Stop wsmac-default first: only one macOS runs at a time.");
        CHECK(!provisioner.select(sonoma, err) && err == "Stop wsmac-default first: only one macOS runs at a time.");
        CHECK(runtime.current().name == wsm::product::kVmName && provisioner.current().name == wsm::product::kVmName);
        fs::remove(pid_file);
        CHECK(!wsm::runtime::running_instance(root_path));
        CHECK(runtime.select(sonoma, err) && provisioner.select(sonoma, err));
        fs::create_directories(sonoma.config_dir());
        std::ofstream(sonoma.config_dir() / "macos") << "sonoma";   // as setup records it (H1)
        auto vs = nlohmann::json::parse(router.dispatch(req("GET", "/api/vm/status", H)).body);
        CHECK(vs.at("instance") == "sonoma" && vs.at("ssh_port") == 53299 && vs.at("vcpus") == 2);
        CHECK(vs.at("macos_name") == "macOS Sonoma");   // L-313: the Manager's label
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/setup/progress", H)).body).at("instance") == "sonoma");
        CHECK(router.dispatch(req("POST", "/api/setup/repair", with(H, json_ct), R"({"vm":"Bad_Name"})")).status == 400);
        // L-318: setup's manual key, click and frame routes drive the selected instance's QMP socket.
        // WSMAC_ROOT points the default socket at this temp root, never at a real VM.
        SetEnvironmentVariableW(L"WSMAC_ROOT", root_path.wstring().c_str());
        SetEnvironmentVariableW(L"WSMAC_QMP_SOCKET", nullptr);
        const std::string sock = sonoma.qmp_sock().string();
        if (sock.size() >= sizeof(SOCKADDR_UN{}.sun_path)) {
            std::cout << "temp path too long for AF_UNIX: L-318 check skipped\n";
        } else {
            WSADATA wsa{};
            WSAStartup(MAKEWORD(2, 2), &wsa);
            SOCKET listener = socket(AF_UNIX, SOCK_STREAM, 0);
            SOCKADDR_UN address{};
            address.sun_family = AF_UNIX;
            std::memcpy(address.sun_path, sock.c_str(), sock.size() + 1);
            CHECK(listener != INVALID_SOCKET && bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                  listen(listener, 4) == 0);
            std::atomic<int> served{0};
            std::thread server([&] {   // a QMP stand-in: a greeting, then {"return":{}} per command line
                for (SOCKET c; (c = accept(listener, nullptr, nullptr)) != INVALID_SOCKET; closesocket(c)) {
                    ++served;
                    DWORD timeout = 3000;
                    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                    send(c, "{\"QMP\":{}}\n", 11, 0);
                    char buf[4096];
                    for (int n; (n = recv(c, buf, sizeof(buf), 0)) > 0;)
                        for (int i = 0; i < n; ++i)
                            if (buf[i] == '\n') send(c, "{\"return\":{}}\n", 14, 0);
                }
            });
            const auto key = router.dispatch(req("POST", "/api/setup/key", with(H, json_ct), R"({"qcode":"ret"})"));
            const auto click = router.dispatch(req("POST", "/api/setup/click", with(H, json_ct), R"({"x":100,"y":100})"));
            router.dispatch(req("GET", "/api/setup/frame", H));   // no screen file from the stand-in: 503 is fine
            closesocket(listener);
            server.join();
            WSACleanup();
            std::error_code rm;
            fs::remove(sock, rm);
            CHECK(key.body == "{\"ok\":true}" && click.body == "{\"ok\":true}");
            CHECK(served == 3);
        }
        SetEnvironmentVariableW(L"WSMAC_ROOT", nullptr);
    }
    {   // P3 B2: reims-ctl's version is checked; a mismatch is reported, a missing one blocks setup.
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/health", H)).body).at("reims_ctl") == "unchecked");
        CHECK(runtime.check_reims_ctl() == wsm::runtime::ReimsVersion::Missing);
        auto missing = router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), R"({"license_accepted":true})"));
        CHECK(missing.status == 503 && nlohmann::json::parse(missing.body).at("error") == "WSMac's reims-ctl is missing or broken. Repair the WSMac installation.");
        fs::create_directories(root_path / "cache" / "cargo" / "bin");
        fs::copy_file(fake_reims, root_path / "cache" / "cargo" / "bin" / "reims-ctl.exe");
        CHECK(runtime.check_reims_ctl() == wsm::runtime::ReimsVersion::Mismatch);
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/health", H)).body).at("reims_ctl") == "mismatch");
    }
    {   // P3 H1: setup takes the instance, the macOS version and who accepted Apple's licence.
        auto begin = [&](const std::string& body) { return router.dispatch(req("POST", "/api/setup/begin", with(H, json_ct), body)); };
        auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).at("error").get<std::string>(); };
        auto ventura = begin(R"({"license_accepted":true,"macos":"ventura"})");
        CHECK(ventura.status == 400 && error_of(ventura) == "Unknown or unsupported macOS version: ventura.");
        CHECK(begin(R"({"license_accepted":true,"instance":"Bad"})").status == 400);
        CHECK(begin(R"({"license_accepted":true,"via":"x"})").status == 400);
        const auto pid_file = root_path / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << GetCurrentProcessId();
        auto other = begin(R"({"license_accepted":true,"instance":"other"})");
        CHECK(other.status == 409 && error_of(other) == "Stop wsmac-default first: only one macOS runs at a time.");
        CHECK(runtime.current().name == "sonoma");   // a refused begin selects nothing
        fs::remove(pid_file);
        // The fake reims-ctl fails `create` right after the acceptance is written.
        CHECK(begin(R"({"license_accepted":true,"instance":"other","via":"wsmac --install --accept-license"})").status == 200);
        std::ifstream lic(root_path / "runtime" / "config" / "license-acceptance.json");
        const auto acceptance = nlohmann::json::parse(lic, nullptr, false);
        CHECK(acceptance.is_object() && acceptance.value("accepted_via", "") == "wsmac --install --accept-license");
        CHECK(acceptance.value("instance", "") == "other" && acceptance.value("macos", "") == "tahoe");
        CHECK(runtime.current().name == "other" && provisioner.current().name == "other");
        for (int i = 0; i < 600 && provisioner.busy(); ++i) Sleep(100);   // setup fails at create; let it end
        CHECK(!provisioner.busy());
        // P3 V2: "allow_unsupported" lets a T2 run install a known version that is not supported yet
        // (none is left since V2 T2); unknown versions and a non-boolean flag stay refused.
        CHECK(begin(R"({"license_accepted":true,"instance":"other","macos":"ventura","allow_unsupported":true})").status == 400);
        CHECK(begin(R"({"license_accepted":true,"instance":"other","macos":"sonoma","allow_unsupported":"yes"})").status == 400);
        CHECK(begin(R"({"license_accepted":true,"instance":"other","macos":"sonoma","allow_unsupported":true})").status == 200);
        for (int i = 0; i < 600 && provisioner.busy(); ++i) Sleep(100);
        CHECK(!provisioner.busy());
        std::string recorded;
        std::ifstream(wsm::runtime::vm_paths(root_path, "other")->config_dir() / "macos") >> recorded;
        CHECK(recorded == "sonoma");
        // An instance's recorded macOS drives setup's plan (names, sizes), also after a restart.
        const auto seq = *wsm::runtime::vm_paths(root_path, "seq-1");
        fs::create_directories(seq.config_dir());
        std::ofstream(seq.config_dir() / "macos") << "sequoia\n";
        std::string serr;
        CHECK(provisioner.select(seq, serr));
        auto plan = nlohmann::json::parse(router.dispatch(req("GET", "/api/setup/plan", H)).body);
        CHECK(plan.at("macos_name") == "macOS Sequoia" && plan.at("download_bytes") == 17000000000ull);
        CHECK(provisioner.select(*wsm::runtime::vm_paths(root_path, "other"), serr));
    }
    {   // P3 L1: instances from reims-ctl's list (the fake lists wsmac-default and sonoma), the default.
        std::ofstream(root_path / "runtime" / "config" / "runtime-ready.json") << "{}";   // the default is set up
        auto list = router.dispatch(req("GET", "/api/instances", H));
        CHECK(list.status == 200);
        const auto l = nlohmann::json::parse(list.body);
        CHECK(l.at("default") == "wsmac-default" && l.at("instances").size() == 2);
        bool saw_default = false, saw_sonoma = false;
        for (const auto& i : l.at("instances")) {
            if (i.at("name") == "wsmac-default")
                saw_default = i.at("state") == "stopped" && i.at("ready") == true && i.at("macos") == "tahoe"
                              && i.at("macos_name") == "macOS Tahoe" && i.at("macos_version") == 26;   // P6 U2
            if (i.at("name") == "sonoma")   // recorded "sonoma" by setup above (H1)
                saw_sonoma = i.at("state") == "stopped" && i.at("ready") == false
                             && i.at("macos_name") == "macOS Sonoma" && i.at("macos_version") == 14;
        }
        CHECK(saw_default && saw_sonoma);
        auto set_default = [&](const std::string& body) { return router.dispatch(req("POST", "/api/instances/default", with(H, json_ct), body)); };
        CHECK(set_default(R"({"name":"nope"})").status == 404);
        CHECK(set_default(R"({"name":"Bad"})").status == 400);
        const auto pid_file = root_path / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName / "qemu.pid";
        std::ofstream(pid_file) << GetCurrentProcessId();
        CHECK(set_default(R"({"name":"sonoma"})").status == 409);
        CHECK(wsm::runtime::default_instance(root_path) == "wsmac-default");
        fs::remove(pid_file);
        // L-319: each instance has its own app list, and the library follows the selected instance.
        const auto save_list = [](const fs::path& file, const char* id) {
            wsm::runtime::AppRegistry list(file.string());
            wsm::runtime::AppBundleInfo a;
            a.id = id;
            list.upsert(a);
            return list.save();
        };
        CHECK(save_list(wsm::runtime::vm_paths(root_path, "sonoma")->config_dir() / "apps.json", "com.example.sonoma"));
        CHECK(save_list(root_path / "runtime" / "config" / "apps.json", "com.example.tahoe"));
        const auto library = [&] { return router.dispatch(req("GET", "/api/apps", H)).body; };
        CHECK(set_default(R"({"name":"sonoma"})").status == 200);
        CHECK(wsm::runtime::default_instance(root_path) == "sonoma" && runtime.current().name == "sonoma");
        CHECK(library().find("com.example.sonoma") != std::string::npos && library().find("com.example.tahoe") == std::string::npos);
        CHECK(set_default(R"({"name":"wsmac-default"})").status == 200);
        CHECK(library().find("com.example.tahoe") != std::string::npos && library().find("com.example.sonoma") == std::string::npos);
        const auto v = nlohmann::json::parse(router.dispatch(req("GET", "/api/versions", H)).body);
        CHECK(v.at("online") == false && v.at("versions").size() == 3);
        CHECK(v.at("versions")[0].at("slug") == "tahoe" && v.at("versions")[0].at("supported") == true);
    }
    {   // P3 L2: unregister and export refuse at once; nothing is deleted or written.
        auto post = [&](const char* path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
        auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).at("error").get<std::string>(); };
        const auto pid_file = root_path / "runtime" / "reims-ctl" / "vms" / "sonoma" / "qemu.pid";
        std::ofstream(pid_file) << GetCurrentProcessId();
        auto running = post("/api/instances/unregister", R"({"name":"sonoma"})");
        CHECK(running.status == 409 && error_of(running) == "Stop sonoma first.");
        fs::remove(pid_file);
        auto def = post("/api/instances/unregister", R"({"name":"wsmac-default"})");
        CHECK(def.status == 409 && error_of(def) == "Set another default first.");
        CHECK(post("/api/instances/unregister", R"({"name":"nope"})").status == 404);
        CHECK(fs::exists(root_path / "runtime" / "reims-ctl" / "vms" / "sonoma" / "vm.toml"));
        const auto existing = root_path / "exists.tar";
        std::ofstream(existing) << "x";
        nlohmann::json body{{"name", "sonoma"}, {"file", existing.string()}};
        auto exp = post("/api/instances/export", body.dump());
        CHECK(exp.status == 409 && error_of(exp) == "The file already exists.");
        CHECK(post("/api/instances/export", R"({"name":"sonoma","file":"relative.tar"})").status == 400);
        CHECK(post("/api/instances/import", R"({"name":"sonoma","file":"C:\\x.tar"})").status == 409);   // name taken
        CHECK(post("/api/instances/import-in-place", R"({"name":"new-1","dir":"C:\\no-such-wsmac-dir"})").status == 400);
    }
    {   // P3 R3: the GPU choice, from reims-ctl's list (the fake lists two); applied at the next start.
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/gpu", with(H, json_ct), body)); };
        auto get = router.dispatch(req("GET", "/api/settings/gpu", H));
        CHECK(get.status == 200);
        const auto g = nlohmann::json::parse(get.body);
        CHECK(g.at("selected") == "auto" && g.at("gpus").size() == 2);
        CHECK(g.at("gpus")[0].at("index") == 1 && g.at("gpus")[1].at("name") == "Intel(R) UHD Graphics 630");
        CHECK(post(R"({"gpu":"x"})").status == 400);
        CHECK(post(R"({"gpu":0})").status == 400);   // reims-ctl numbers GPUs from 1
        CHECK(post(R"({"gpu":3})").status == 400);   // not in the list
        const auto pid_file = runtime.current().vm_dir() / "qemu.pid";
        std::ofstream(pid_file) << GetCurrentProcessId();
        auto running = post(R"({"gpu":2})");
        CHECK(running.status == 409);
        fs::remove(pid_file);
    }
    {   // UI: Open .wsmacconfig opens exactly the user's file (never a path from the request), creates
        // it with a comment header when missing, and is not for the guest.
        const auto profile = root_path / "openprofile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());
        std::vector<fs::path> opened;
        ctx.open_file = [&](const fs::path& p) { opened.push_back(p); return true; };
        const auto open = [&](const Headers& h, const std::string& body) {
            return router.dispatch(req("POST", "/api/settings/wsmacconfig/open", with(h, json_ct), body)); };
        CHECK(open(H, R"({"path":"C:\\Windows\\win.ini"})").status == 200);
        CHECK(opened.size() == 1 && opened[0] == profile / ".wsmacconfig");
        std::string first;
        std::getline(std::ifstream(profile / ".wsmacconfig"), first);
        CHECK(first.rfind("# ", 0) == 0);                                                                // created, with a header
        std::ofstream(profile / ".wsmacconfig", std::ios::binary | std::ios::trunc) << "# mine\n[network]\n";
        CHECK(open(H, "{}").status == 200 && opened.size() == 2);
        {
            std::ifstream kept(profile / ".wsmacconfig", std::ios::binary);
            CHECK(std::string(std::istreambuf_iterator<char>(kept), {}) == "# mine\n[network]\n");      // an existing file is not touched
        }
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}};
        CHECK(open(guest, "{}").status == 403 && opened.size() == 2);                                    // not guest-reachable
        CHECK(open({{"host", host}}, "{}").status == 401);                                               // needs the API token
        ctx.open_file = [](const fs::path&) { return false; };
        const auto failed = open(H, "{}");
        CHECK(failed.status == 500 && !nlohmann::json::parse(failed.body).at("error").get<std::string>().empty());
        ctx.open_file = nullptr;
    }
    {   // P6 U4: Show in folder shows only the report wsmacd saved last, never a path from the
        // request; before any report it says so. (The Explorer window itself is T2.)
        const auto show = [&](const Headers& h, const std::string& body) {
            return router.dispatch(req("POST", "/api/diagnostics/show", with(h, json_ct), body)); };
        const auto none = show(H, R"({"path":"C:\\Windows\\win.ini"})");
        CHECK(none.status == 404 && nlohmann::json::parse(none.body).value("error", "") == "Save a diagnostic report first.");
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)}, {"authorization", "Bearer " + token}};
        CHECK(show(guest, "{}").status == 403);                                                         // not guest-reachable
        CHECK(show({{"host", host}}, "{}").status == 401);                                              // needs the API token
    }
    {   // P6 U3: .wsmacconfig from the Manager. Own profile folder: the file starts with a comment.
        const auto profile = root_path / "u3profile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "# mine\n[interop]\nallow = code\n";
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), body)); };
        auto get = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body); };
        auto g = get();
        CHECK(g.at("values").at("automount.enabled") == true && g.at("values").at("proxy.mode") == "auto");
        CHECK(g.at("values").at("network.excludePorts") == "" && g.at("values").at("user.default") == "wsm");
        CHECK(g.at("interop_allow") == nlohmann::json::array({"code"}));   // shown, read-only
        CHECK(g.at("applies").at("interop.enabled") == "now" && g.at("applies").at("automount.enabled") == "restart");
        // rejects_unknown_key, rejects_bad_value, and interop.allow stays file-only.
        CHECK(post(R"({"key":"bogus.key","value":"1"})").status == 400);
        CHECK(post(R"({"key":"interop.allow","value":"code,explorer"})").status == 400);
        auto bad = post(R"({"key":"network.excludePorts","value":"70000"})");
        CHECK(bad.status == 400 && nlohmann::json::parse(bad.body).at("error").get<std::string>().find("70000") != std::string::npos);
        CHECK(post(R"({"key":"user.default","value":"a\nb"})").status == 400);
        CHECK(post(R"({"key":"proxy.mode","value":"sometimes"})").status == 400);
        CHECK(post(R"({"key":"proxy.server","value":"no-port"})").status == 400);
        CHECK(post(R"({"key":"automount.enabled","value":3})").status == 400);
        CHECK(post(R"({"value":"x"})").status == 400);
        // writes_value: GET after POST shows it; the comment and the file-only key are kept.
        auto ok = post(R"({"key":"automount.enabled","value":false})");
        CHECK(ok.status == 200 && nlohmann::json::parse(ok.body).at("applies") == "restart");
        CHECK(post(R"({"key":"proxy.mode","value":"manual"})").status == 200);
        CHECK(post(R"({"key":"proxy.server","value":"127.0.0.1:3128"})").status == 200);
        CHECK(post(R"({"key":"network.excludePorts","value":"5432,6379"})").status == 200);
        g = get();
        CHECK(g.at("values").at("automount.enabled") == false && g.at("values").at("proxy.mode") == "manual");
        CHECK(g.at("values").at("proxy.server") == "127.0.0.1:3128" && g.at("values").at("network.excludePorts") == "5432,6379");
        CHECK(g.at("warnings").empty());
        std::ifstream in(profile / ".wsmacconfig", std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text.rfind("# mine\n[interop]\nallow = code\n[automount]\nenabled = false\n", 0) == 0);
        CHECK(!fs::exists(profile / ".wsmacconfig.wsmac-tmp"));
        in.close();
        // Another program (Defender, the search indexer) may hold the file for a moment without
        // FILE_SHARE_DELETE, which makes the replace fail: a short hold still saves...
        const auto hold = [&] {
            return CreateFileW((profile / ".wsmacconfig").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        };
        {
            HANDLE h = hold();
            CHECK(h != INVALID_HANDLE_VALUE);
            std::thread release([h] { Sleep(150); CloseHandle(h); });
            const auto held = post(R"({"key":"proxy.mode","value":"auto"})");
            release.join();
            CHECK(held.status == 200);
            CHECK(get().at("values").at("proxy.mode") == "auto");
            CHECK(!fs::exists(profile / ".wsmacconfig.wsmac-tmp"));
        }
        {   // ...a hold past the retries gets today's error, keeps the file and leaves no temp file.
            std::ifstream was(profile / ".wsmacconfig", std::ios::binary);
            const std::string before((std::istreambuf_iterator<char>(was)), std::istreambuf_iterator<char>());
            was.close();
            HANDLE h = hold();
            CHECK(h != INVALID_HANDLE_VALUE);
            const auto held = post(R"({"key":"proxy.mode","value":"manual"})");
            CloseHandle(h);
            CHECK(held.status == 500);
            std::ifstream now(profile / ".wsmacconfig", std::ios::binary);
            CHECK(std::string(std::istreambuf_iterator<char>(now), {}) == before);
            CHECK(!fs::exists(profile / ".wsmacconfig.wsmac-tmp"));
        }
        // L3: a symlinked .wsmacconfig stays a link; the value lands in its target
        fs::remove(profile / ".wsmacconfig");
        std::ofstream(profile / "real.ini", std::ios::binary) << "[user]\ndefault=a\n";
        std::error_code lec;
        fs::create_symlink(profile / "real.ini", profile / ".wsmacconfig", lec);
        if (lec) {
            std::cout << "symlinks not allowed here (" << lec.message() << "): symlink case not run\n";
        } else {
            CHECK(post(R"({"key":"user.default","value":"b"})").status == 200);
            CHECK(fs::is_symlink(profile / ".wsmacconfig"));
            std::ifstream real(profile / "real.ini", std::ios::binary);
            CHECK(std::string(std::istreambuf_iterator<char>(real), {}) == "[user]\ndefault = b\n");
        }
    }
    {   // B-5: manual port rules from Settings > Ports. QEMU is a fake HMP; the probe says 8080 is busy.
        const auto profile = root_path / "b5profile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "# mine\n[network]\nexcludePorts = 5432\n";
        std::vector<std::string> sent;
        bool running = true;
        std::string add_output;
        ctx.hmp = [&](const std::string& line, std::string& out) {
            if (!running) return false;
            sent.push_back(line);
            out = line.rfind("hostfwd_add", 0) == 0 ? add_output : "";
            return true;
        };
        ctx.port_probe = [](const wsm::runtime::PortRule& r) { return r.host_port != 8080; };
        const auto file = [&] {
            std::ifstream in(profile / ".wsmacconfig", std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        auto add = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/ports/add", with(H, json_ct), body)); };
        auto remove = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/ports/remove", with(H, json_ct), body)); };
        auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).value("error", ""); };
        CHECK(nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/ports", H)).body).at("rules").empty());

        // Guest 22 and LAN rules need confirm; nothing is saved or sent without it.
        auto r = add(R"({"protocol":"tcp","host_port":2222,"guest_port":22})");
        CHECK(r.status == 409 && nlohmann::json::parse(r.body).at("needs_confirm") == true);
        CHECK(add(R"({"protocol":"udp","host_port":5000,"guest_port":5000,"lan":true})").status == 409);
        CHECK(sent.empty() && file().find("[ports]") == std::string::npos);
        // Applied to the running QEMU at once, then saved; the other lines stay.
        r = add(R"({"protocol":"tcp","host_port":2222,"guest_port":22,"confirm":true})");
        CHECK(r.status == 200 && nlohmann::json::parse(r.body).at("applies") == "now");
        CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:2222-:22"}));   // nothing to remove first (GL1)
        CHECK(file() == "# mine\n[network]\nexcludePorts = 5432\n[ports]\nrules = tcp:2222:22\n");
        CHECK(add(R"({"protocol":"udp","host_port":5000,"guest_port":5001,"lan":true,"confirm":true})").status == 200);
        CHECK(sent.back() == "hostfwd_add net0 udp:0.0.0.0:5000-:5001");
        CHECK(file().find("rules = tcp:2222:22, udp:5000:5001:lan\n") != std::string::npos);
        const auto listed = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/ports", H)).body).at("rules");
        CHECK(listed == nlohmann::json::array({{{"protocol", "tcp"}, {"host_port", 2222}, {"guest_port", 22}, {"lan", false}},
                                               {{"protocol", "udp"}, {"host_port", 5000}, {"guest_port", 5001}, {"lan", true}}}));

        // Refusals, each with its message; the file is not touched.
        const std::string before = file();
        sent.clear();
        CHECK(error_of(add(R"({"protocol":"sctp","host_port":9000,"guest_port":90})")) == "The protocol is tcp or udp.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":0,"guest_port":90})")) == "Ports are numbers from 1 to 65535.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":70000,"guest_port":90})")) == "Ports are numbers from 1 to 65535.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":"9000","guest_port":90})")) == "Ports are numbers from 1 to 65535.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":9000,"guest_port":90,"lan":"yes"})")) == "lan is true or false.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":17521,"guest_port":90})")).find("WSMac's own API port") != std::string::npos);
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":17522,"guest_port":90})")).find("file share port") != std::string::npos);
        const std::string ssh_rule = R"({"protocol":"tcp","guest_port":90,"host_port":)" + std::to_string(wsm::runtime::runtime_ssh_port(root)) + "}";
        CHECK(error_of(add(ssh_rule)).find("SSH port") != std::string::npos);
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":2222,"guest_port":23})")) == "There is already a TCP rule for host port 2222.");
        CHECK(error_of(add(R"({"protocol":"tcp","host_port":3000,"guest_port":3000})")).find("automatically") != std::string::npos);
        auto in_use = add(R"({"protocol":"tcp","host_port":8080,"guest_port":80})");
        CHECK(in_use.status == 400 && error_of(in_use).find("already in use on Windows") != std::string::npos);
        add_output = "Could not set up host forwarding rule 'tcp:127.0.0.1:9000-:90'\r\n";   // QEMU refuses
        auto refused = add(R"({"protocol":"tcp","host_port":9000,"guest_port":90})");
        CHECK(refused.status == 500 && error_of(refused).find("Could not set up host forwarding rule") != std::string::npos);
        add_output.clear();
        CHECK(file() == before);
        CHECK((sent == std::vector<std::string>{"hostfwd_add net0 tcp:127.0.0.1:9000-:90"}));   // only the refused rule reached QEMU

        // macOS not running: saved, applied at the next start.
        running = false;
        r = add(R"({"protocol":"tcp","host_port":9000,"guest_port":90})");
        CHECK(r.status == 200 && nlohmann::json::parse(r.body).at("applies") == "next-start");
        CHECK(file().find("rules = tcp:2222:22, udp:5000:5001:lan, tcp:9000:90\n") != std::string::npos);
        running = true;

        // Remove: out of QEMU and the file; an unknown rule is 404.
        sent.clear();
        CHECK(remove(R"({"protocol":"udp","host_port":5000})").status == 200);
        CHECK((sent == std::vector<std::string>{"hostfwd_remove net0 udp:0.0.0.0:5000"}));
        CHECK(file().find("rules = tcp:2222:22, tcp:9000:90\n") != std::string::npos);
        CHECK(remove(R"({"protocol":"udp","host_port":5000})").status == 404);
        CHECK(remove(R"({"protocol":"tcp"})").status == 400);
        CHECK(remove(R"({"protocol":"tcp","host_port":2222})").status == 200);
        CHECK(remove(R"({"protocol":"tcp","host_port":9000})").status == 200);
        CHECK(file().find("rules = \n") != std::string::npos);
        // GL1: a hand-written rule on the instance's SSH port was never applied by WSMac. Removing it
        // must not take the instance's own SSH forward out of QEMU.
        const int ssh_port = wsm::runtime::runtime_ssh_port(root);
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "[ports]\nrules = tcp:" << ssh_port << ":80\n";
        sent.clear();
        CHECK(remove(R"({"protocol":"tcp","host_port":)" + std::to_string(ssh_port) + "}").status == 200);
        CHECK(sent.empty());

        // Not settable through the generic route, and not guest-reachable.
        CHECK(router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), R"({"key":"ports.rules","value":"tcp:1:1"})")).status == 400);
        const Headers guest = {{"host", "10.0.2.2:" + std::to_string(wsm::product::kApiPort)},
                               {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
        CHECK(router.dispatch(req("GET", "/api/settings/ports", guest)).status == 403);
        CHECK(router.dispatch(req("POST", "/api/settings/ports/add", guest, "{}")).status == 403);
        CHECK(router.dispatch(req("POST", "/api/settings/ports/remove", guest, "{}")).status == 403);
        ctx.hmp = nullptr;
        ctx.port_probe = nullptr;
    }
    {   // KB-1/KB-2: [keyboard] from Settings > Keyboard, applied at once (no macOS restart).
        const auto profile = root_path / "kbprofile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "# mine\n";
        std::vector<wsm::runtime::KeyboardMap> applied;
        ctx.apply_keyboard = [&](const wsm::runtime::KeyboardMap& k) { applied.push_back(k); };
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), body)); };
        auto get = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body); };
        auto g = get();
        CHECK(g.at("values").at("keyboard.preset") == "windows-style" && g.at("values").at("keyboard.leftCtrl") == "default");
        CHECK(g.at("values").at("keyboard.translateShortcuts") == false && g.at("values").at("keyboard.captureSystemKeys") == false);
        CHECK(g.at("applies").at("keyboard.preset") == "now" && g.at("applies").at("keyboard.captureSystemKeys") == "now");
        // keyboard_map: what each key sends after the preset and overrides (the Manager's key test).
        CHECK(g.at("keyboard_map") == nlohmann::json({{"leftCtrl", "command"}, {"rightCtrl", "command"}, {"leftWin", "control"},
                                                       {"rightWin", "control"}, {"leftAlt", "option"}, {"rightAlt", "option"},
                                                       {"capsLock", "capsLock"}}));
        auto ok = post(R"({"key":"keyboard.preset","value":"mac-style"})");
        CHECK(ok.status == 200 && nlohmann::json::parse(ok.body).at("applies") == "now");
        CHECK(applied.size() == 1 && applied.back().mac_style);
        // L-603: the switch to mac-style turns Capture on in the same write, and says so.
        CHECK(nlohmann::json::parse(ok.body).value("capture_turned_on", false) == true);
        CHECK(applied.back().capture_system_keys);
        CHECK(get().at("values").at("keyboard.captureSystemKeys") == true);
        // The user can turn it off again; a later write keeps that (only the switch turns it on).
        CHECK(post(R"({"key":"keyboard.captureSystemKeys","value":false})").status == 200);
        CHECK(applied.size() == 2 && !applied.back().capture_system_keys);
        ok = post(R"({"key":"keyboard.preset","value":"mac-style"})");   // already mac-style: not a switch
        CHECK(ok.status == 200 && nlohmann::json::parse(ok.body).value("capture_turned_on", false) == false);
        CHECK(applied.size() == 3 && !applied.back().capture_system_keys);
        CHECK(post(R"({"key":"keyboard.translateShortcuts","value":true})").status == 200);
        CHECK(applied.size() == 4 && applied.back().mac_style && applied.back().translate_shortcuts && !applied.back().capture_system_keys);
        CHECK(post(R"({"key":"keyboard.capsLock","value":"escape"})").status == 200);
        g = get();
        CHECK(g.at("values").at("keyboard.preset") == "mac-style" && g.at("values").at("keyboard.capsLock") == "escape");
        CHECK(g.at("keyboard_map").at("leftCtrl") == "control" && g.at("keyboard_map").at("leftWin") == "command");
        CHECK(g.at("keyboard_map").at("capsLock") == "escape");
        // Refused: unknown keys and values, and a change that would leave no Command key.
        CHECK(post(R"({"key":"keyboard.leftShift","value":"command"})").status == 400);
        CHECK(post(R"({"key":"keyboard.leftWin","value":"cmd"})").status == 400);
        CHECK(post(R"({"key":"keyboard.preset","value":"linux"})").status == 400);
        CHECK(post(R"({"key":"keyboard.leftWin","value":"option"})").status == 200);   // right Win is still Command
        const auto applied_before = applied.size();
        auto refused = post(R"({"key":"keyboard.rightWin","value":"none"})");
        CHECK(refused.status == 400 &&
              nlohmann::json::parse(refused.body).at("error").get<std::string>().find("no Command key") != std::string::npos);
        CHECK(applied.size() == applied_before);   // nothing applied
        std::string text;
        {
            std::ifstream in(profile / ".wsmacconfig", std::ios::binary);   // closed before the next write
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        CHECK(text == "# mine\n[keyboard]\npreset = mac-style\ncaptureSystemKeys = false\ntranslateShortcuts = true\ncapsLock = escape\nleftWin = option\n");
        // Other keys do not touch the keyboard.
        CHECK(post(R"({"key":"user.default","value":"kb"})").status == 200 && applied.size() == applied_before);
        // Back to windows-style: Capture stays as it is (L-603, kept simple).
        CHECK(post(R"({"key":"keyboard.captureSystemKeys","value":true})").status == 200);
        CHECK(post(R"({"key":"keyboard.preset","value":"windows-style"})").status == 200);
        CHECK(get().at("values").at("keyboard.captureSystemKeys") == true && applied.back().capture_system_keys);
        ctx.apply_keyboard = nullptr;
    }
    {   // B-6: [input] scrollDirection from Settings > Keyboard, applied at once (no macOS restart).
        const auto profile = root_path / "scrollprofile";
        fs::create_directories(profile);
        _putenv_s("USERPROFILE", profile.string().c_str());
        std::ofstream(profile / ".wsmacconfig", std::ios::binary) << "[keyboard]\npreset = mac-style\n";
        std::vector<bool> applied;
        ctx.apply_scroll = [&](bool natural) { applied.push_back(natural); };
        auto post = [&](const std::string& body) { return router.dispatch(req("POST", "/api/settings/wsmacconfig", with(H, json_ct), body)); };
        auto get = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body); };
        auto g = get();
        CHECK(g.at("values").at("input.scrollDirection") == "windows" && g.at("applies").at("input.scrollDirection") == "now");
        auto ok = post(R"({"key":"input.scrollDirection","value":"natural"})");
        CHECK(ok.status == 200 && nlohmann::json::parse(ok.body).at("applies") == "now");
        CHECK(applied == std::vector<bool>{true});
        CHECK(get().at("values").at("input.scrollDirection") == "natural");
        CHECK(post(R"({"key":"input.scrollDirection","value":"windows"})").status == 200);
        CHECK(applied == (std::vector<bool>{true, false}));
        CHECK(post(R"({"key":"input.scrollDirection","value":"up"})").status == 400);
        CHECK(post(R"({"key":"input.scrollDirection","value":true})").status == 400);
        CHECK(post(R"({"key":"keyboard.translateShortcuts","value":true})").status == 200);   // other keys apply nothing here
        CHECK(applied.size() == 2);
        std::string text;
        {
            std::ifstream in(profile / ".wsmacconfig", std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        CHECK(text == "[keyboard]\npreset = mac-style\ntranslateShortcuts = true\n[input]\nscrollDirection = windows\n");
        ctx.apply_scroll = nullptr;
    }
    {   // C0 (L-314): file access is read with a probe and only opened for the user, never set.
        std::vector<std::string> ran;
        int rc = -1;
        std::string probe_out;
        ctx.guest_command = [&](const std::string& c, std::string* out) { ran.push_back(c); if (out) *out = probe_out; return rc; };
        auto state = [&] { return nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/file-access", H)).body).at("state"); };
        CHECK(state() == "unknown");   // no guest
        rc = 0; probe_out = "WSMAC-FA denied\nWSMAC-FA denied\n";
        CHECK(state() == "off");
        probe_out = "WSMAC-FA ok\n";
        CHECK(state() == "on");
        CHECK(ran.back().find("$HOME/Desktop") != std::string::npos);
        rc = -1;
        auto open = router.dispatch(req("POST", "/api/settings/file-access/open", with(H, json_ct), "{}"));
        CHECK(open.status == 409);
        rc = 0;
        open = router.dispatch(req("POST", "/api/settings/file-access/open", with(H, json_ct), "{}"));
        CHECK(open.status == 200 && nlohmann::json::parse(open.body).at("steps").get<std::string>().find("Privacy & Security > Full Disk Access") != std::string::npos);
        CHECK(ran.back().find("x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles") != std::string::npos);
        open = router.dispatch(req("POST", "/api/settings/file-access/open", with(H, json_ct), R"({"enable":false})"));
        CHECK(open.status == 200 && nlohmann::json::parse(open.body).at("steps").get<std::string>().find("turn off") != std::string::npos);
        for (const auto& c : ran) CHECK(c.find("TCC") == std::string::npos && c.find("tccutil") == std::string::npos);
        rc = 1;
        CHECK(router.dispatch(req("POST", "/api/settings/file-access/open", with(H, json_ct), "{}")).status == 500);
        ctx.guest_command = nullptr;
    }
    {   // Dynamic resources M4: storage, disk and job-cancel routes; checks answer before a job.
        const auto post = [&](const std::string& path, const std::string& body) { return router.dispatch(req("POST", path, with(H, json_ct), body)); };
        const auto error_of = [](const wsm::http::HttpResponse& r) { return nlohmann::json::parse(r.body).value("error", ""); };
        CHECK(post("/api/jobs/cancel", R"({"id":"x"})").status == 400);
        CHECK(post("/api/jobs/cancel", R"({"id":99999})").status == 404);
        const auto plain = jobs.start("plain-test", [] { return nlohmann::json{{"ok", true}}; });
        CHECK(post("/api/jobs/cancel", nlohmann::json{{"id", plain}}.dump()).status == 409);

        auto storage_reply = router.dispatch(req("GET", "/api/settings/storage", H));
        CHECK(storage_reply.status == 200);
        auto sj = nlohmann::json::parse(storage_reply.body);
        CHECK(sj.at("ok") == true && sj.contains("path") && sj.contains("used_bytes") && sj.contains("free_bytes") &&
              sj.at("move").is_null() && sj.at("not_moved").is_array());
        // D1: later features are refused, not silently ignored.
        CHECK(post("/api/settings/storage/move", R"({"destination":"D:\\x","instance":"a"})").status == 400);
        CHECK(post("/api/settings/storage/move", R"({"destination":"D:\\x","allow_removable":true})").status == 400);
        CHECK(post("/api/settings/storage/move", R"({"destination":"relative"})").status == 400);
        CHECK(post("/api/settings/storage/move", R"({"destination":5})").status == 400);
        const auto pid_file = runtime.current().vm_dir() / "qemu.pid";
        fs::create_directories(pid_file.parent_path());
        std::ofstream(pid_file) << GetCurrentProcessId();
        CHECK(post("/api/settings/storage/move", R"({"destination":"D:\\x"})").status == 409);
        fs::remove(pid_file);
        CHECK(post("/api/settings/storage/move/resume", "{}").status == 409);
        CHECK(post("/api/settings/storage/move/rollback", "{}").status == 409);
        CHECK(post("/api/settings/storage/cleanup", "{}").status == 409);
        // pending_journal_blocks_start_and_setup
        const auto journal = wsm::runtime::move_journal_path(root_path);
        fs::create_directories(journal.parent_path());
        std::ofstream(journal) << R"({"state":"copying","to":"Z:\\WSMac-Runtime","src":[],"files":[],"dirs":[]})";
        auto blocked = post("/api/vm/start", "{}");
        CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        blocked = post("/api/setup/begin", R"({"license_accepted":true})");
        CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        CHECK(post("/api/settings/storage/cleanup", "{}").status == 409);   // not switched
        // M1: instance, resource, GPU and disk changes wait for the move too
        for (const auto& [path, body] : std::vector<std::pair<std::string, std::string>>{
                 {"/api/instances/unregister", R"({"name":"sonoma"})"},
                 {"/api/instances/import", R"({"name":"new-1","file":"C:\\x.tar"})"},
                 {"/api/instances/import-in-place", R"({"name":"new-1","dir":"C:\\x"})"},
                 {"/api/settings/resources", R"({"cpus":2,"memory_mib":4096})"},
                 {"/api/settings/gpu", R"({"gpu":"auto"})"},
                 {"/api/settings/disk", R"({"size_gib":160})"}}) {
            blocked = post(path, body);
            if (blocked.status != 409 || error_of(blocked) != wsm::runtime::kMoveUnfinished) std::cerr << path << ": " << blocked.body << "\n";
            CHECK(blocked.status == 409 && error_of(blocked) == wsm::runtime::kMoveUnfinished);
        }
        sj = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/storage", H)).body);
        CHECK(sj.at("move").at("state") == "copying");
        std::ofstream(journal, std::ios::trunc) << R"({"state":"switched","proven":false,"to":"Z:\\WSMac-Runtime","src":[]})";
        CHECK(error_of(post("/api/settings/storage/cleanup", "{}")) == "Start macOS once from the new location first.");
        fs::remove(journal);

        // Disk: the selected instance's numbers; bad sizes and a running VM without restart refused.
        const auto disk = runtime.current().vm_dir() / "disk.qcow2";
        {
            std::string hdr(32, '\0');
            hdr[0] = 'Q'; hdr[1] = 'F'; hdr[2] = 'I'; hdr[3] = '\xfb'; hdr[7] = 3;
            const uint64_t size = 128ull << 30;
            for (int i = 0; i < 8; ++i) hdr[24 + i] = static_cast<char>((size >> (8 * (7 - i))) & 0xff);
            std::ofstream(disk, std::ios::binary) << hdr;
        }
        auto dj = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/disk", H)).body);
        CHECK(dj.at("virtual_bytes") == 128ull << 30 && dj.at("used_source") == "host" && dj.at("nearly_full") == false &&
              dj.at("max_bytes").get<uint64_t>() >= (64ull << 30) && dj.at("grow_pending") == false);
        // Alpha T2: Storage said "The runtime is on \\." (the \\?\ prefix of the final path was kept).
        const auto st = nlohmann::json::parse(router.dispatch(req("GET", "/api/system/storage", H)).body);
        CHECK(st.at("drive") == fs::absolute(disk).root_name().string());
        CHECK(post("/api/settings/disk", R"({"size_gib":"160"})").status == 400);
        CHECK(post("/api/settings/disk", R"({"size_gib":160,"restart":"yes"})").status == 400);
        CHECK(error_of(post("/api/settings/disk", R"({"size_gib":100})")).find("smaller") != std::string::npos);
        std::ofstream(pid_file) << GetCurrentProcessId();
        CHECK(post("/api/settings/disk", R"({"size_gib":160})").status == 409);
        fs::remove(pid_file);
        fs::remove(disk);

        auto res = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/resources", H)).body);
        CHECK(res.contains("host_commit_free_mib"));
        auto cfg = nlohmann::json::parse(router.dispatch(req("GET", "/api/settings/wsmacconfig", H)).body);
        CHECK(cfg.at("applies").at("resources.maxDiskSize") == "now" && cfg.at("values").contains("resources.maxDiskSize"));
    }
    {   // P4 D2: the developer tools route needs the licence consent; the job feeds the script.
        const auto wait_job = [&](const wsm::http::HttpResponse& started) {
            nlohmann::json t;
            const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
            for (int i = 0; i < 100; ++i) {
                t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
                if (t.at("state") != "running") break;
                Sleep(50);
            }
            return t;
        };
        const auto install = [&](const char* body) { return router.dispatch(req("POST", "/api/devtools/install", with(H, json_ct), body)); };
        const auto no = install("{}");
        CHECK(no.status == 400 && no.body.find("Run again with --accept-license.") != std::string::npos);
        CHECK(install(R"({"accept_license":false})").status == 400);
        CHECK(install(R"({"accept_license":"yes"})").status == 400);
        fs::create_directories(root_path / "src" / "wsm-guest" / "agent");
        std::ofstream(root_path / "src" / "wsm-guest" / "agent" / "wsmac-devtools.sh") << "echo devtools-script\n";
        auto off = wait_job(install(R"({"accept_license":true})"));   // the guest is not connected here
        CHECK(off.at("kind") == "devtools" && off.at("result").at("error") == "Start macOS first.");
        std::string seen;
        DWORD limit = 0;
        ctx.guest_script = [&](const std::string& in, DWORD timeout_ms, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            limit = timeout_ms;
            on_line("STAGE Installing MacPorts.");
            on_line("DEVTOOLS clt=26.1.0 port=2.12.7");
            return 0;
        };
        auto done = wait_job(install(R"({"accept_license":true})"));
        CHECK(done.at("result") == nlohmann::json({{"ok", true}, {"clt", "26.1.0"}, {"port", "2.12.7"}}));
        // L-405: the CLT install alone took 69 min on a SATA HDD; the job allows 3 hours.
        CHECK(limit == wsm::runtime::kDevtoolsTimeoutMs && wsm::runtime::kDevtoolsTimeoutMs == 3u * 60 * 60 * 1000);
        CHECK(seen.rfind("WSMAC_ACCEPT_LICENSE='yes'\n", 0) == 0 && seen.find("WSMAC_PORT_TEAM_ID='QTA3A3B7F3'\n") != std::string::npos);
        CHECK(seen.find("WSMAC_PORT_PKG_URL_26='https://github.com/macports/macports-base/releases/download/v2.12.7/MacPorts-2.12.7-26-Tahoe.pkg'\n") !=
              std::string::npos);
        CHECK(seen.find("echo devtools-script\n") != std::string::npos);
        std::ifstream marker(runtime.current().config_dir() / "devtools");
        std::string line;
        CHECK(std::getline(marker, line) && line == "DEVTOOLS clt=26.1.0 port=2.12.7");
        ctx.guest_script = [&](const std::string&, DWORD, const std::function<void(const std::string&)>& on_line) {
            on_line("ERROR MacPorts' installer has the wrong SHA-256 (00).");
            return 4;
        };
        auto bad = wait_job(install(R"({"accept_license":true})"));
        CHECK(bad.at("result").at("ok") == false && bad.at("result").at("error") == "MacPorts' installer has the wrong SHA-256 (00).");
        ctx.guest_script = [&](const std::string&, DWORD, const std::function<void(const std::string&)>& on_line) {
            on_line("STAGE Installing Command Line Tools for Xcode-16.2.");
            return wsm::runtime::kGuestScriptTimedOut;
        };
        auto late = wait_job(install(R"({"accept_license":true})"));   // L-405: the limit cut ssh
        const std::string late_error = late.at("result").at("error");
        CHECK(late.at("result").at("ok") == false && late_error.find("3 hours") != std::string::npos &&
              late_error.find("softwareupdate may still be running") != std::string::npos &&
              late_error.find("wsmac --devtools --accept-license again later") != std::string::npos);
        ctx.guest_script = nullptr;
    }
    {   // P4 X1: the Manager's drop-in (no accept_license) keeps WSM's silent Xcode licence (Q-P4-2);
        // the CLI's explicit fields reach the installer. The file is missing, so each job ends at once.
        const auto settle = [&] { for (int i = 0; i < 100 && installer.busy(); ++i) Sleep(50); };
        settle();
        CHECK(router.dispatch(req("POST", "/api/apps/install", with(H, json_ct), R"({"path":"H:\\none\\Xcode.xip"})")).status == 200);
        auto s = installer.status();
        CHECK(s.accept_xcode_license && !s.ios_platform && s.opens);
        settle();
        CHECK(router.dispatch(req("POST", "/api/apps/install", with(H, json_ct),
                                  R"({"path":"H:\\none\\Xcode.xip","accept_license":false,"ios_platform":true,"open_after":false})")).status == 200);
        s = installer.status();
        CHECK(!s.accept_xcode_license && s.ios_platform && !s.opens);
        settle();
        const auto st = nlohmann::json::parse(installer.status_json());
        CHECK(st.at("accept_xcode_license") == false && st.at("ios_platform") == true);
    }
    const auto wait_for = [&](const wsm::http::HttpResponse& started) {
        nlohmann::json t;
        const auto id = nlohmann::json::parse(started.body).at("job").get<uint64_t>();
        for (int i = 0; i < 200; ++i) {
            t = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(id), H)).body);
            if (t.at("state") != "running") break;
            Sleep(50);
        }
        return t;
    };
    {   // P4 K1: file checks answer at once; the job sends both passwords on the guest's stdin only.
        const auto import = [&](const std::string& body) { return router.dispatch(req("POST", "/api/keychain/import", with(H, json_ct), body)); };
        CHECK(import("{}").status == 400);
        CHECK(import(R"({"file":"C:\\x\\cert.cer"})").status == 400);
        CHECK(import(R"({"file":"relative.p12"})").status == 400);
        const fs::path p12 = root_path / "test.p12";
        CHECK(import(nlohmann::json{{"file", p12.string()}}.dump()).status == 400);   // missing
        std::ofstream(p12, std::ios::binary) << std::string(1024 * 1024 + 1, 'x');
        CHECK(import(nlohmann::json{{"file", p12.string()}}.dump()).status == 400);   // over 1 MiB
        std::ofstream(p12, std::ios::binary | std::ios::trunc) << "P12";
        fs::create_directories(root_path / "src" / "wsm-guest" / "agent");
        std::ofstream(root_path / "src" / "wsm-guest" / "agent" / "wsmac-keychain.sh") << "echo keychain-script\n";
        // No runtime password on this test root: the job says so and runs nothing.
        bool ran = false;
        ctx.guest_script = [&](const std::string&, DWORD, const std::function<void(const std::string&)>&) { ran = true; return 0; };
        auto nopw = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(nopw.at("kind") == "keychain" && nopw.at("result").at("ok") == false && !ran);
        const auto guest_dir = wsm::runtime::active_vm(root_path).guest_dir();
        fs::create_directories(guest_dir);
        std::ofstream(guest_dir / "password") << "kc-secret\n";   // P0-era plaintext form, protected on read
        std::string seen;
        ctx.guest_script = [&](const std::string& in, DWORD, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("KEYCHAIN identity WSMac Test Signing");
            return 0;
        };
        auto ok = wait_for(import(nlohmann::json{{"file", p12.string()}, {"password", "p12-secret"}}.dump()));
        CHECK(ok.at("result") == nlohmann::json({{"ok", true}, {"result", "identity WSMac Test Signing"}}));
        CHECK(seen.find("WSMAC_KC_PASSWORD='kc-secret'") != std::string::npos && seen.find("WSMAC_P12_PASSWORD='p12-secret'") != std::string::npos);
        CHECK(seen.find("echo keychain-script\n") != std::string::npos && seen.find("UDEy\n") != std::string::npos);   // "P12" in base64
        ctx.guest_script = [&](const std::string& in, DWORD, const std::function<void(const std::string&)>& on_line) {
            seen = in;
            on_line("KEYCHAIN unlocked");
            return 0;
        };
        auto unlock = wait_for(router.dispatch(req("POST", "/api/keychain/unlock", with(H, json_ct), "{}")));
        CHECK(unlock.at("result").at("result") == "unlocked" && seen.rfind("WSMAC_KC_MODE=unlock\n", 0) == 0);
        ctx.guest_script = nullptr;
    }
    {   // P4 V1: snapshot checks answer at once; a running instance is never touched.
        std::vector<std::string> calls;
        ctx.qemu_img = [&](const std::string& args, std::string& out) { calls.push_back(args); out.clear(); return 0; };
        const auto snap = [&](const std::string& body) { return router.dispatch(req("POST", "/api/instances/snapshot", with(H, json_ct), body)); };
        CHECK(snap(R"({"name":"wsmac-default","snapshot":"Bad Name","action":"create"})").status == 400);
        CHECK(snap(R"({"name":"wsmac-default","snapshot":"clean","action":"drop"})").status == 400);
        CHECK(snap(R"({"name":"nope-1","snapshot":"clean","action":"create"})").status == 404);
        CHECK(router.dispatch(req("GET", "/api/instances/snapshots?name=Bad", H)).status == 400);
        const auto pid_file = root_path / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName / "qemu.pid";
        fs::create_directories(pid_file.parent_path());
        std::ofstream(pid_file) << GetCurrentProcessId();   // a live process stands in for its QEMU
        const auto busy = snap(R"({"name":"wsmac-default","snapshot":"clean","action":"create"})");
        CHECK(busy.status == 409 && busy.body.find("Stop wsmac-default first.") != std::string::npos);   // snapshot_refused_while_running
        CHECK(router.dispatch(req("GET", "/api/instances/snapshots?name=wsmac-default", H)).status == 409);
        // P4 V2: a clone is refused while its source runs, for a bad or taken name, or an unknown source.
        const auto clone = [&](const std::string& body) { return router.dispatch(req("POST", "/api/instances/clone", with(H, json_ct), body)); };
        CHECK(clone(R"({"name":"wsmac-default","new_name":"clone-1"})").status == 409);   // running
        CHECK(clone(R"({"name":"wsmac-default","new_name":"Bad"})").status == 400);
        CHECK(clone(R"({"name":"nope-1","new_name":"clone-1"})").status == 404);
        CHECK(calls.empty());
        fs::remove(pid_file);
        // Security review DL1: no snapshot, restore or clone while macOS is being set up (setup
        // restarts QEMU itself, past the maintenance marker). DI2: no export or unregister either.
        const auto setup_mark = runtime.current().setup_running();
        fs::create_directories(setup_mark.parent_path());
        std::ofstream(setup_mark) << "1";
        const auto in_setup = [&](const wsm::http::HttpResponse& r) {
            const bool refused = r.status == 409 && r.body.find("macOS is still being set up.") != std::string::npos;
            if (!refused) std::cerr << "not refused during setup: " << r.status << " " << r.body << "\n";
            if (r.status == 202) wait_for(r);   // let a wrongly started job end before the next request
            return refused;
        };
        const bool snap_refused = in_setup(snap(R"({"name":"wsmac-default","snapshot":"clean","action":"restore"})"));
        const bool clone_refused = in_setup(clone(R"({"name":"wsmac-default","new_name":"clone-2"})"));
        const bool export_refused = in_setup(router.dispatch(req("POST", "/api/instances/export", with(H, json_ct),
            nlohmann::json{{"name", "wsmac-default"}, {"file", (root_path / "setup.tar").string()}}.dump())));
        const bool unregister_refused = in_setup(router.dispatch(req("POST", "/api/instances/unregister", with(H, json_ct),
                                                                     R"({"name":"wsmac-default"})")));
        fs::remove(setup_mark);
        CHECK(snap_refused && clone_refused && export_refused && unregister_refused && calls.empty());
        auto listed = nlohmann::json::parse(router.dispatch(req("GET", "/api/instances/snapshots?name=wsmac-default", H)).body);
        CHECK(listed.at("ok") == true && listed.at("snapshots").empty() && calls.size() == 1 && calls[0].rfind("snapshot -l ", 0) == 0);
        const auto taken = clone(R"({"name":"wsmac-default","new_name":"sonoma"})");   // reims-ctl lists sonoma
        CHECK(taken.status == 409 && taken.body.find("An instance named sonoma exists.") != std::string::npos);
        // Security review L3: the instance carries the maintenance marker while its job runs (so
        // ensure_running refuses meanwhile), and not after.
        const auto marker = runtime.current().maintenance_running();
        bool marked = false;
        ctx.qemu_img = [&](const std::string& args, std::string& out) { marked = fs::exists(marker); out.clear(); return 0; };
        const auto made = wait_for(snap(R"({"name":"wsmac-default","snapshot":"clean","action":"create"})"));
        CHECK(made.at("state") == "done" && marked && !fs::exists(marker));
        ctx.qemu_img = nullptr;
    }
    {   // P5 Q1: the quit route takes the API token like every route, then the tray's Quit path.
        int quits = 0;
        ctx.request_quit = [&] { ++quits; };
        CHECK(router.dispatch(req("POST", "/api/quit", {{"host", host}, {"content-type", "application/json"}}, "{}")).status == 401 && quits == 0);
        CHECK(router.dispatch(req("POST", "/api/quit", with(H, json_ct), "{}")).status == 202 && quits == 1);
        ctx.request_quit = nullptr;
        CHECK(router.dispatch(req("POST", "/api/quit", with(H, json_ct), "{}")).status == 501);
    }
    {   // FI2: a USB attach stays pinned to the listed device's port. When QEMU refuses the first
        // device_add, no second usb-host filtered by vendor and product only is added.
        ctx.usb_devices = [](std::vector<wsm::runtime::UsbDevice>& out) {
            out.assign(1, wsm::runtime::UsbDevice{1, 7, 0x12a8, 0x05ac, "apple", "1.4"});
            return true;
        };
        const fs::path vm_dir = runtime.vm_dir();
        fs::create_directories(vm_dir);
        std::ofstream(vm_dir / "qemu.pid") << "4242";
        const std::string sock = runtime.qmp_socket();
        if (sock.size() >= sizeof(SOCKADDR_UN{}.sun_path)) {
            std::cout << "temp path too long for AF_UNIX: FI2 check skipped\n";
        } else {
            WSADATA wsa{};
            WSAStartup(MAKEWORD(2, 2), &wsa);
            SOCKET listener = socket(AF_UNIX, SOCK_STREAM, 0);
            SOCKADDR_UN address{};
            address.sun_family = AF_UNIX;
            std::memcpy(address.sun_path, sock.c_str(), sock.size() + 1);
            CHECK(listener != INVALID_SOCKET && bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                  listen(listener, 4) == 0);
            std::vector<std::string> adds;   // every device_add the route sent
            std::thread server([&] {   // a QMP stand-in that refuses every device_add
                for (SOCKET c; (c = accept(listener, nullptr, nullptr)) != INVALID_SOCKET; closesocket(c)) {
                    DWORD timeout = 3000;
                    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                    send(c, "{\"QMP\":{}}\n", 11, 0);
                    std::string line;
                    char buf[4096];
                    for (int n; (n = recv(c, buf, sizeof(buf), 0)) > 0;)
                        for (int i = 0; i < n; ++i) {
                            if (buf[i] != '\n') { line.push_back(buf[i]); continue; }
                            const bool add = line.find("device_add") != std::string::npos;
                            if (add) adds.push_back(line);
                            const char* reply = add ? "{\"error\":{\"class\":\"GenericError\",\"desc\":\"no\"}}\n" : "{\"return\":{}}\n";
                            send(c, reply, static_cast<int>(std::strlen(reply)), 0);
                            line.clear();
                        }
                }
            });
            const auto attach = router.dispatch(req("POST", "/api/usb/attach", with(H, json_ct),
                                                    R"({"bus":1,"address":7,"product":4776,"vendor":1452})"));
            closesocket(listener);
            server.join();
            WSACleanup();
            std::error_code rm;
            fs::remove(sock, rm);
            CHECK(attach.status == 409);
            CHECK(adds.size() == 1);
            for (const auto& a : adds) {
                const auto args = nlohmann::json::parse(a).at("arguments");
                CHECK(args.value("hostbus", 0) == 1 && args.value("hostport", "") == "1.4");
            }
        }
        fs::remove(vm_dir / "qemu.pid");
        ctx.usb_devices = nullptr;
    }
    return 0;
}

// P6 U1 (TD-51, L-04): a storage folder chosen in the picker, then Install, starts setup without
// a restart; Install while the picker is still open is refused with an error, never started
// beside it. Its own root: storage can only be chosen while vms, installers and tmp are empty.
static int storage_then_begin(const std::filesystem::path& root_path, const std::filesystem::path& fake_reims) {
    namespace fs = std::filesystem;
    const std::string root = root_path.string();
    fs::create_directories(root_path / "src" / "wsm-manager");
    const std::string ui_dir = root + "\\src\\wsm-manager";
    fs::create_directories(root_path / "cache" / "cargo" / "bin");
    fs::copy_file(fake_reims, root_path / "cache" / "cargo" / "bin" / "reims-ctl.exe");

    wsm::runtime::Provisioner provisioner(root);
    wsm::runtime::RuntimeHost runtime(root);
    wsm::compositor::RootlessCompositor compositor;
    wsm::services::ClipboardBridge clipboard;
    wsm::runtime::AppRegistry apps(root + "\\runtime\\config\\apps.json");
    std::mutex apps_mu;
    wsm::runtime::WindowStreamer streamer(compositor, root);
    wsm::runtime::AppInstaller installer(root, runtime, streamer, apps, apps_mu);
    wsm::runtime::Updater updater(root);
    wsm::runtime::WebDavServer share(wsm::product::kWebDavPort, std::string(32, 'a'));
    const std::string share_off_file = root + "\\runtime\\config\\share-off";
    const std::string auto_start_file = root + "\\runtime\\config\\auto-start";
    std::atomic<uint64_t> foreground_requests{0};
    std::atomic<int64_t> cli_keepalive_ms{0};
    const std::string interop_token(32, 'c');
    wsm::runtime::JobRunner jobs;
    const fs::path picked = root_path / "picked";   // a new folder made in the picker
    fs::create_directories(picked);
    std::atomic<bool> picker_open{true};
    wsm::runtime::WsmdContext ctx{root, ui_dir, provisioner, runtime, compositor, clipboard, apps, apps_mu,
                                  streamer, installer, updater, share, share_off_file, auto_start_file,
                                  foreground_requests, cli_keepalive_ms, interop_token, jobs,
                                  [](bool) { return true; }, [] { return std::string("auto"); }, [] {},
                                  [] { return std::vector<uint16_t>{}; },
                                  [&] { while (picker_open) Sleep(20); return picked.string(); }};
    CHECK(runtime.check_reims_ctl() != wsm::runtime::ReimsVersion::Missing);

    const std::string token(64, 'f');
    const std::string host = "127.0.0.1:" + std::to_string(wsm::product::kApiPort);
    wsm::http::ApiRouter router(token, wsm::product::kApiPort);
    wsm::runtime::register_wsmd_routes(router, ctx);
    const Headers H = {{"host", host}, {"authorization", "Bearer " + token}, {"content-type", "application/json"}};
    const auto begin = [&] { return router.dispatch(req("POST", "/api/setup/begin", H, R"({"license_accepted":true})")); };

    auto storage = router.dispatch(req("POST", "/api/setup/storage", H, "{}"));
    CHECK(storage.status == 202);
    const auto job = nlohmann::json::parse(storage.body).at("job").get<uint64_t>();
    // begin_while_picking_is_refused: the picker is still open.
    auto early = begin();
    CHECK(early.status == 409 && !nlohmann::json::parse(early.body).value("error", "").empty());
    CHECK(!provisioner.busy() && !fs::exists(root_path / "runtime" / "config" / "license-acceptance.json"));
    picker_open = false;
    nlohmann::json st;
    for (int i = 0; i < 100; ++i) {
        st = nlohmann::json::parse(router.dispatch(req("GET", "/api/jobs?id=" + std::to_string(job), H)).body);
        if (st.at("state") != "running") break;
        Sleep(100);
    }
    CHECK(st.at("state") == "done" && st.at("result").at("ok") == true);
    CHECK(wsm::runtime::runtime_storage_path(root_path) == picked / "WSMac-Runtime");
    // storage_then_begin_starts_setup: no restart in between.
    auto started = begin();
    CHECK(started.status == 200 && nlohmann::json::parse(started.body).at("ok") == true);
    CHECK(fs::exists(root_path / "runtime" / "config" / "license-acceptance.json"));
    for (int i = 0; i < 600 && provisioner.busy(); ++i) Sleep(100);   // the fake reims-ctl fails create
    CHECK(!provisioner.busy());
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_wsmd_routes_tests <fake_reims_ctl.exe>\n"; return 2; }
    const auto root = std::filesystem::temp_directory_path() / ("wsmac-routes-tests-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    // L-118: setup's checks make the runtime socket folder (%LOCALAPPDATA%\WSMac\s\<id>) for each
    // temp root; keep those out of the real profile, as wsmac_runtime_sockets_tests does.
    const auto local = std::filesystem::temp_directory_path() / ("wsmac-routes-lad-" + std::to_string(GetCurrentProcessId()));
    SetEnvironmentVariableW(L"LOCALAPPDATA", local.wstring().c_str());
    int rc = run(root, argv[1]);
    std::filesystem::remove_all(root, ec);
    if (rc == 0) {
        rc = storage_then_begin(root, argv[1]);
        std::filesystem::remove_all(root, ec);
    }
    std::filesystem::remove_all(local, ec);
    if (rc == 0) std::cout << "wsmac_wsmd_routes_tests passed\n";
    return rc;
}
